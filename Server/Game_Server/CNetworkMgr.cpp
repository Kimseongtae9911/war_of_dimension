#include "pch.h"
#include <ServerCore/TickProfile.h>
#include <Protocol/Validation.h>
#include "ClientInfos.h"
#include "NpcInfos.h"
#include "CMatch.h"

namespace wod_server {
	constexpr float MONSTER_HP_HEAL_PERCENTAGE = 0.05f;

	std::unique_ptr<CNetworkMgr> CNetworkMgr::m_instance;

	bool CNetworkMgr::Initialize()
	{
		try {
			m_handle = std::make_shared<TCPSocket>();

			m_iocpfunc.insert({ OP_TYPE::OP_ACCEPT, [this](int _id, int _bytes, OverlapEx* _over_ex) {Accept(_id, _bytes, _over_ex); } });
			m_iocpfunc.insert({ OP_TYPE::OP_RECV, [this](int _id, int _bytes, OverlapEx* _over_ex) {Recv(_id, _bytes, _over_ex); } });
			m_iocpfunc.insert({ OP_TYPE::OP_SEND, [this](int _id, int _bytes, OverlapEx* _over_ex) {Send(_id, _bytes, _over_ex); } });
			m_iocpfunc.insert({ OP_TYPE::OP_DISCONNECT, [this](int _id, int _bytes, OverlapEx* _over_ex) {Disconnect(_id, _bytes, _over_ex); } });

			m_iocpfunc.insert({ OP_TYPE::OP_CONNECT_UPDATE, [this](int _id, int _bytes, OverlapEx* _over_ex) {ConnectUpdate(_id, _bytes, _over_ex); } });
			m_iocpfunc.insert({ OP_TYPE::OP_READY_UPDATE, [this](int _id, int _bytes, OverlapEx* _over_ex) {ReadyUpdate(_id, _bytes, _over_ex); } });
			m_iocpfunc.insert({ OP_TYPE::OP_LOADING_UPDATE,[this](int _id, int _bytes, OverlapEx* _over_ex) {LoadingUpdate(_id, _bytes, _over_ex); } });
			m_iocpfunc.insert({ OP_TYPE::OP_MATCH_UPDATE,[this](int _id, int _bytes, OverlapEx* _over_ex) {MatchUpdate(_id, _bytes, _over_ex); } });

			m_iocpfunc.insert({ OP_TYPE::OP_NPC_ACTIVE,[this](int _id, int _bytes, OverlapEx* _over_ex) {NpcActive(_id, _bytes, _over_ex); } });
			m_iocpfunc.insert({ OP_TYPE::OP_MATCH_FINISH, [this](int _id, int _bytes, OverlapEx* _over_ex) {MatchFinish(_id, _bytes, _over_ex); } });
            m_iocpfunc.insert({ OP_TYPE::OP_MATCH_MEMBER_LEFT, [this](int _id, int _bytes, OverlapEx* _over_ex) { MatchMemberLeft(_id, _bytes, _over_ex); } });

			// 완료 키는 accept 슬롯에 고정하고, 연결이 닫힌 뒤 후보를 반환한다.
			for (int i = 0; i < MAX_SOCKET; ++i) {
				std::shared_ptr<Session> s = std::make_shared<Session>(true);
				s->SetSocketID(i);
				NetworkRuntime::Get().Attach(s->GetSocket(), i);
                m_acceptSockets[i] = std::move(s);
                m_freeAccept.push(i);
			}

			for (int i = 0; i < MAX_OVEREX_OBJECT; ++i) {
				OverlapEx* overEx = new OverlapEx;
				Resource::m_overExPool.push(overEx);
			}

            auto config = wod::core::PeerConfig::Load(wod::peer::Role::Game);
            m_legacyMatch = config.m_legacyMatch;
            if (config.m_certificate)
                CObjectMgr::GetInstance()->RequireAdmissionTickets();

#ifdef WITH_DATABASE
            config.m_databaseRewards = true;
#endif
            const auto port = config.m_publicEndpoint.port;
            const auto instance = config.m_instance;
            m_peers = std::make_unique<wod::core::PeerManager>(std::move(config),
                [this](const auto& _peer, auto _type, auto _body) { return PeerMessage(_peer, _type, _body); },
                [this](const auto& _peer, const auto& _status) { PeerState(_peer, _status); }, [this] { PeerPulse(); });
#ifdef WITH_DATABASE
            constexpr auto rewardDirectory = L"game-db";
#else
            constexpr auto rewardDirectory = L"game-local";
#endif
            m_rewards.LoadLegacy(wod::core::PeerStateDirectory(rewardDirectory, instance));

			m_handle->Bind(SockAddr(port));
			m_handle->Listen();

            StartAcceptLocked();

			return true;
		}
		catch (const std::exception& ex) {
			LogPrinter::PrintMsg(ex.what());
			return false;
		}
	}

	bool CNetworkMgr::Release()
	{
        PrepareStop();
        NetworkRuntime::Get().RequestStop(1);
        wod::core::Completion completion;
        while (NetworkRuntime::Get().Stats().m_pending && NetworkRuntime::Get().Poll(completion)) {
            for (auto* sent : completion.AdditionalSends())
                Resource::m_overExPool.push(static_cast<OverlapEx*>(sent));

            auto op = completion.m_context->m_operation;
            if (op == wod::core::IoOperation::Send || op == wod::core::IoOperation::Disconnect || op == wod::core::IoOperation::AppEvent)
                Resource::m_overExPool.push(static_cast<OverlapEx*>(completion.m_context));
        }
        NetworkRuntime::Get().Finish();
        LogPrinter::PrintMsg("ServerCore stop pending=0 sockets=0 leased=" + std::to_string(Resource::m_overExPool.Leased()));
        Resource::m_overExPool.Clear();
        for (auto& timer : m_skillTimers)
            timer.reset();

        m_acceptSockets.fill(nullptr);
        if (const auto pending = m_rewards.Clear())
            LogPrinter::PrintMsg("Peer rewards awaiting ACK at shutdown=" + std::to_string(pending));

        m_peers.reset();
        m_lobbies.clear();
        m_handle.reset();

        return true;
	}

	void CNetworkMgr::IOCPFunc()
	{

        try {
        wod::core::Completion completion;
        while (NetworkRuntime::Get().Poll(completion)) {
            for (auto* sent : completion.AdditionalSends())
                Resource::m_overExPool.push(static_cast<OverlapEx*>(sent));

            auto* over = static_cast<OverlapEx*>(completion.m_context);
            const auto operation = over->m_operation;
            if (m_stopping.load() || NetworkRuntime::Get().IsStopping()) {
                if (operation == wod::core::IoOperation::Send || operation == wod::core::IoOperation::Disconnect || operation == wod::core::IoOperation::AppEvent)
                    Resource::m_overExPool.push(over);
                continue;
            }
            if (completion.m_error || (operation == wod::core::IoOperation::Receive && completion.m_bytes == 0)) {
                if (operation == wod::core::IoOperation::Send) { Resource::m_overExPool.push(over); continue; }
                if (operation != wod::core::IoOperation::Accept && operation != wod::core::IoOperation::Disconnect) {
                    CObjectMgr::GetInstance()->DisconnectClient(static_cast<int>(completion.m_key));
                    continue;
                }
            }

            auto found = m_iocpfunc.find(over->GetOP());
            if (found != m_iocpfunc.end()) {
                const auto result = operation == wod::core::IoOperation::Accept || operation == wod::core::IoOperation::Disconnect ? completion.m_error : completion.m_bytes;
                const auto invoke = [&] { found->second(static_cast<int>(completion.m_key), static_cast<int>(result), over); };
                if (operation == wod::core::IoOperation::AppEvent) {
                    bool handled = false;
                    if (over->m_match >= 0) {
                        auto& match = CMatchMgr::GetInstance()->GetMatch(over->m_match);
                        match.WithGeneration(over->m_matchGeneration, [&] {
                            if (!match.AllowsGameplay() && over->GetOP() != OP_TYPE::OP_MATCH_FINISH && over->GetOP() != OP_TYPE::OP_MATCH_MEMBER_LEFT)
                                return;

                            const auto dispatch = [&] {
                                handled = true;
                                invoke();
                            };
                            if (over->HasSessionGeneration()) {
                                const auto client = CObjectMgr::GetInstance()->GetClient(static_cast<int>(completion.m_key));
                                if (client)
                                    client->GetPacketSender()->GetSession()->WithGeneration(over->GetSessionGeneration(), dispatch);
                            } else {
                                dispatch();
                            }
                        });
                    }

                    if (!handled)
                        Resource::m_overExPool.push(over);
                } else {
                    invoke();
                }
            }
            else {
                LogPrinter::PrintMsg("Unknown application completion");
                if (operation == wod::core::IoOperation::AppEvent) Resource::m_overExPool.push(over);
            }
        }

        } catch (const std::exception& error) {
            m_workerFailed.store(true);
            LogPrinter::PrintMsg(std::string("IOCP worker failed: ") + error.what());
            wod::core::ProcessStopSignal::Request(GetCurrentProcessId());
        }
	}

	void CNetworkMgr::TimerFunc()
	{
		while (!m_stopping.load()) {
			TIMER_EVENT ev;
			auto current_time = TimeUtil::CurTime();
			if (m_timerQueue.try_pop(ev)) {
				if (ev.m_wakeUpTime > current_time) {
					m_timerQueue.push(ev);
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
					continue;
				}
                ProcessTimerEvent(ev);
				continue;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	}


    void CNetworkMgr::RegisterTimerEvent(const TIMER_EVENT& _event)
    {
        if (m_stopping.load())
            return;

        auto event = _event;
        if ((event.m_eventID == EVENT_TYPE::EV_STAT_CHANGE && event.m_objID >= NPC_ID) ||
            event.m_eventID == EVENT_TYPE::EV_NPC_ACTIVE)
        {
            event.m_match = event.m_targetID;
        }
        else if (event.m_eventID == EVENT_TYPE::EV_STAT_CHANGE || event.m_eventID == EVENT_TYPE::EV_SKILL_END ||
            event.m_eventID == EVENT_TYPE::EV_HEALTHMANA_CHANGE)
        {
            if (event.m_objID < 0 || event.m_objID >= MAX_CLIENT)
                return;

            const auto client = CObjectMgr::GetInstance()->GetClient(event.m_objID);
            if (!client)
                return;

            event.m_match = client->GetMatchNum();
            event.m_matchGeneration = client->GetMatchGeneration();
            event.m_sessionGeneration = client->GetPacketSender()->GetSession()->Generation();
            event.m_checkSessionGeneration = true;
        }
        else
        {
            event.m_match = event.m_objID;
        }

        if (event.m_match < 0 || event.m_match >= MAX_MATCH)
            return;

        if (!event.m_checkSessionGeneration)
            event.m_matchGeneration = CMatchMgr::GetInstance()->GetMatch(event.m_match).Generation();

        if (event.m_matchGeneration)
            m_timerQueue.push(event);
    }

    void CNetworkMgr::ProcessTimerEvent(const TIMER_EVENT& _event)
    {
        auto& match = CMatchMgr::GetInstance()->GetMatch(_event.m_match);
        if (match.Generation() != _event.m_matchGeneration)
            return;

        const auto makeContext = [&](OP_TYPE _operation) {
            auto* context = Resource::GetOverObjectFromPool();
            context->SetOP(_operation);
            context->m_match = _event.m_match;
            context->m_matchGeneration = _event.m_matchGeneration;

            return context;
        };
        const auto post = [&](OverlapEx* _context) {
            if (!NetworkRuntime::Get().Post(_event.m_objID, *_context))
                Resource::m_overExPool.push(_context);
        };

        switch (_event.m_eventID)
        {
        case EVENT_TYPE::EV_CONNECT_UPDATE:
            post(makeContext(OP_TYPE::OP_CONNECT_UPDATE));
            break;
        case EVENT_TYPE::EV_READY_UPDATE:
            post(makeContext(OP_TYPE::OP_READY_UPDATE));
            break;
        case EVENT_TYPE::EV_LOADING_UPDATE:
            post(makeContext(OP_TYPE::OP_LOADING_UPDATE));
            break;
        case EVENT_TYPE::EV_MATCH_UPDATE:
        {
            auto* context = makeContext(OP_TYPE::OP_MATCH_UPDATE);
            context->m_dueEpochUs = std::chrono::duration_cast<std::chrono::microseconds>(_event.m_wakeUpTime.time_since_epoch()).count();
            if (wod::core::JobMetrics::Enabled())
            {
                const auto now = std::chrono::duration_cast<std::chrono::microseconds>(TimeUtil::CurTime().time_since_epoch()).count();
                context->m_timerLatenessUs = static_cast<uint64_t>((std::max)(int64_t{0}, now - context->m_dueEpochUs));
                context->m_postedSteadyUs = wod::core::JobMetrics::NowUs();
            }

            post(context);
            break;
        }
        case EVENT_TYPE::EV_STAT_CHANGE:
        case EVENT_TYPE::EV_SKILL_END:
            match.WithGeneration(_event.m_matchGeneration, [&] {
                if (!match.AllowsGameplay())
                    return;

                const auto objects = CObjectMgr::GetInstance();
                if (_event.m_objID >= NPC_ID)
                {
                    const auto npc = objects->GetNpc(_event.m_match, _event.m_objID - NPC_ID);
                    npc->SetSpeed(npc->GetSpeed() - _event.m_changeStat.m_speed);

                    return;
                }

                const auto client = objects->GetClient(_event.m_objID);
                if (!client)
                    return;

                const auto session = client->GetPacketSender()->GetSession();
                session->WithGeneration(_event.m_sessionGeneration, [&] {
                    if (_event.m_eventID == EVENT_TYPE::EV_SKILL_END)
                        client->SetUsingSkill(false);
                    else
                        client->GetStatus()->SetStat(client->GetStatus()->GetStat() - _event.m_changeStat);
                });
            });
            break;
        case EVENT_TYPE::EV_MATCH_FINISH:
            post(makeContext(OP_TYPE::OP_MATCH_FINISH));
            break;
        case EVENT_TYPE::EV_HEALTHMANA_CHANGE:
        {
            auto* context = makeContext(OP_TYPE::OP_HEALTHMANA_CHANGE);
            context->SetSessionGeneration(_event.m_sessionGeneration);
            context->SetSocketID(_event.m_changeMaxHp);
            context->SetInfo(_event.m_changeMaxMp);
            post(context);
            break;
        }
        case EVENT_TYPE::EV_NPC_ACTIVE:
        {
            auto* context = makeContext(OP_TYPE::OP_NPC_ACTIVE);
            context->SetSocketID(_event.m_match);
            post(context);
            break;
        }
        }
    }

    void CNetworkMgr::StartAcceptLocked()
    {
        if (m_stopping || m_pendingAccept >= 0 || m_freeAccept.empty())
            return;

        m_pendingAccept = m_freeAccept.front();
        m_freeAccept.pop();
        m_handle->Accept(m_acceptSockets[m_pendingAccept]);
    }

    void CNetworkMgr::RecycleAcceptSocket(int _id, bool _replace)
    {
        std::lock_guard lock(m_acceptMutex);
        if (m_stopping || NetworkRuntime::Get().IsStopping())
            return;

        const bool aborted = std::exchange(m_abortingAccept[_id], false);
        if (aborted)
            --m_abortingCount;

        auto& runtime = NetworkRuntime::Get();
        if (_replace || aborted)
        {
            runtime.CloseDrained(m_acceptSockets[_id]->GetSocket());
            m_replaceAccept.push(_id);
        }
        else
        {
            m_freeAccept.push(_id);
        }

        // 강제로 닫은 핸들은 해당 IOCP 완료를 회수할 때까지 새 소켓에 배정하지 않는다.
        while (!m_abortingCount && !m_replaceAccept.empty())
        {
            const int id = m_replaceAccept.front();
            auto& session = m_acceptSockets[id];
            session->SetSocket(runtime.CreateSocket());
            runtime.Attach(session->GetSocket(), id);
            m_replaceAccept.pop();
            m_freeAccept.push(id);
        }

        StartAcceptLocked();
    }

    void CNetworkMgr::AbortClientConnection(CClient& _client)
    {
        // 호출자는 이 세션의 세대 잠금을 잡고 있다.
        const auto session = _client.GetPacketSender()->GetSession();
        const auto id = session->GetSocketID();
        const auto socket = session->GetSocket();
        if (socket == INVALID_SOCKET)
            return;

        std::lock_guard lock(m_acceptMutex);
        if (m_stopping || m_abortingAccept[id])
            return;

        m_abortingAccept[id] = true;
        ++m_abortingCount;
        _client.Disconnect();
        NetworkRuntime::Get().Close(socket);
    }

    void CNetworkMgr::Accept(int _id, int _error, OverlapEx* _overEx)
    {
        int socketID;
        SOCKET socket;
        {
            std::lock_guard lock(m_acceptMutex);
            socketID = std::exchange(m_pendingAccept, -1);
            socket = m_acceptSockets[socketID]->GetSocket();
        }

        if (_error)
        {
            if (_error != ERROR_NETNAME_DELETED && _error != WSAECONNRESET && _error != WSAECONNABORTED)
                throw std::runtime_error("Accept failed: " + std::to_string(_error));

            RecycleAcceptSocket(socketID, true);

            return;
        }

        if (CObjectMgr::GetInstance()->InitializeClient(socket, socketID))
        {
            LogPrinter::PrintMsg("Accept");
        }
        else
        {
            LogPrinter::PrintMsg("Max user exceeded");
            auto* context = Resource::GetOverObjectFromPool();
            context->SetTransportOperation(wod::core::IoOperation::Disconnect);
            if (!NetworkRuntime::Get().Disconnect(socket, *context))
                Resource::m_overExPool.push(context);
        }

        std::lock_guard lock(m_acceptMutex);
        StartAcceptLocked();
    }

	void CNetworkMgr::Recv(int _id, int _bytes, OverlapEx* _overEx)
	{

        const int client = CObjectMgr::GetInstance()->GetUserIDFromSocket(_id);
        if (client >= 0)
            CObjectMgr::GetInstance()->GetClient(client)->Receive(_bytes, _overEx);

	}

	void CNetworkMgr::Send(int _id, int _bytes, OverlapEx* _overEx)
	{
        Resource::m_overExPool.push(_overEx);
	}

	void CNetworkMgr::Disconnect(int _id, int _error, OverlapEx* _overEx)
	{
		LogPrinter::PrintMsg("Disconnect");
        const auto removed = CObjectMgr::GetInstance()->RemoveClientFromServer(_id);
		Resource::m_overExPool.push(_overEx);
        if (removed.m_match >= 0)
        {
            auto* context = Resource::GetOverObjectFromPool();
            context->SetOP(OP_TYPE::OP_MATCH_MEMBER_LEFT);
            context->m_match = removed.m_match;
            context->m_matchGeneration = removed.m_generation;
            if (!NetworkRuntime::Get().Post(removed.m_match, *context))
                Resource::m_overExPool.push(context);
        }

        RecycleAcceptSocket(_id, _error != 0);
	}

	void CNetworkMgr::ConnectUpdate(int _id, int _bytes, OverlapEx* _overEx)
	{
		auto& match = CMatchMgr::GetInstance()->GetMatch(_id);
		match.ConnectUpdate(_id);

		Resource::m_overExPool.push(_overEx);
	}

	void CNetworkMgr::ReadyUpdate(int _id, int _bytes, OverlapEx* _overEx)
	{
		auto& match = CMatchMgr::GetInstance()->GetMatch(_id);
		match.ReadyUpdate(_id);

		Resource::m_overExPool.push(_overEx);
	}

	void CNetworkMgr::LoadingUpdate(int _id, int _bytes, OverlapEx* _overEx)
	{
		auto& match = CMatchMgr::GetInstance()->GetMatch(_id);
		match.LoadingUpdate(_id);

		Resource::m_overExPool.push(_overEx);
	}

	void CNetworkMgr::MatchUpdate(int _id, int _bytes, OverlapEx* _overEx)
	{
        if (wod::core::JobMetrics::Enabled())
        {
            const auto nowUs = std::chrono::duration_cast<std::chrono::microseconds>(TimeUtil::CurTime().time_since_epoch()).count();
            wod::core::JobMetrics::m_tickDelay.Record(static_cast<uint64_t>((std::max)(int64_t{0}, nowUs - _overEx->m_dueEpochUs)));
            if (_overEx->m_postedSteadyUs)
            {
                wod::core::JobMetrics::m_tickTimerLateness.Record(_overEx->m_timerLatenessUs);
                wod::core::JobMetrics::m_tickDispatchWait.Record(wod::core::JobMetrics::NowUs() - _overEx->m_postedSteadyUs);
            }

        }

        wod::core::JobMetrics::Tick observation;
        wod::core::TickProfile::Frame profile;
        auto& match = CMatchMgr::GetInstance()->GetMatch(_id);
		match.InGameUpdate(_id);

		Resource::m_overExPool.push(_overEx);
	}

	void CNetworkMgr::MonsterHeal(int _id, int _bytes, OverlapEx* _overEx)
	{
		int matchNum = _overEx->GetSocketID();
		int npcID = _id - NPC_ID;

		CMonster* monster = reinterpret_cast<CMonster*>(CObjectMgr::GetInstance()->GetNpc(matchNum, npcID).get());

		monster->Heal();

		Resource::m_overExPool.push(_overEx);
	}

	void CNetworkMgr::NpcActive(int _id, int _bytes, OverlapEx* _overEx)
	{
		int match = _overEx->GetSocketID(); //NPC matchNum
		auto npc = CObjectMgr::GetInstance()->GetNpc(match, _id - NPC_ID);
		int time = static_cast<int>(CGameMgr::GetInstance()->GetGameTime(match) / 60);

		npc->Respawn(time);
		CMatchMgr::GetInstance()->GetMatch(match).ObserveNpcActivation(_id - NPC_ID);

		Resource::m_overExPool.push(_overEx);
	}

	void CNetworkMgr::MatchFinish(int _id, int _bytes, OverlapEx* _overEx)
	{
        FinishMatch(_id, static_cast<bool>(CGameMgr::GetInstance()->IsGameOver(_id)));
		Resource::m_overExPool.push(_overEx);
	}

    void CNetworkMgr::MatchMemberLeft(int _id, int _bytes, OverlapEx* _overEx)
    {
        auto& match = CMatchMgr::GetInstance()->GetMatch(_id);
        const auto presence = CObjectMgr::GetInstance()->Presence(_id);
        if (!presence.m_closing && match.RequiresAbort(presence.m_participants, presence.m_disconnected))
        {
            FinishMatch(_id, std::nullopt);
        }
        else if (presence.m_closing)
        {
            ReleaseClosedMatch(_id);
        }

        Resource::m_overExPool.push(_overEx);
    }

    void CNetworkMgr::FinishMatch(int _match, std::optional<bool> _heroWon)
    {
        auto& match = CMatchMgr::GetInstance()->GetMatch(_match);
        if (!match.StartClosing())
            return;

        constexpr uint64_t CloseGraceMs = 3000;
        const auto objects = CObjectMgr::GetInstance();
        objects->BeginMatchClose(_match, GetTickCount64() + CloseGraceMs);
        const auto presence = objects->Presence(_match);
        for (int i = 0; i < MAX_PLAYER; ++i)
        {
            if (presence.m_clients[i] < 0 || (presence.m_disconnected & (1 << i)))
                continue;

            const bool won = _heroWon && (i == MAX_PLAYER - 1 ? !*_heroWon : *_heroWon);
            objects->GetClient(presence.m_clients[i])->GetPacketSender()->SendMatchEndPacket(won, presence.m_returnTo[i]);
        }

        ReleaseClosedMatch(_match);
    }

    void CNetworkMgr::ReleaseClosedMatch(int _match)
    {
        const auto objects = CObjectMgr::GetInstance();
        const auto presence = objects->Presence(_match);
        if (!presence.m_closing || presence.m_admitted != presence.m_disconnected)
            return;

        if (presence.m_complete)
        {
            CGameMgr::GetInstance()->Reset(_match);
            objects->ResetNpcs(_match);
        }

        m_skillTimers[_match].reset();
        CMatchMgr::GetInstance()->GetMatch(_match).ResetAdmission();
        objects->ReleaseMatch(_match);
    }

	void CNetworkMgr::HealthManaChange(int _id, int _bytes, OverlapEx* _overEx)
	{
		const auto& changedClient = CObjectMgr::GetInstance()->GetClient(_id);
		//socketId == changeMaxHp, info == changeMaxMp
		changedClient->GetStatus()->m_healthMana.SetMaxHp(changedClient->GetStatus()->m_healthMana.GetMaxHp() - _overEx->GetSocketID());
		changedClient->GetStatus()->m_healthMana.HealHp(0);
		changedClient->GetStatus()->m_healthMana.SetMaxMp(changedClient->GetStatus()->m_healthMana.GetMaxMp() - _overEx->GetInfo());
		changedClient->GetStatus()->m_healthMana.HealMp(0);

		for (int playerID : CMatchMgr::GetInstance()->GetMatchPlayers(changedClient->GetMatchNum())) {
			if (-1 == playerID)
				continue;
			CObjectMgr::GetInstance()->GetClient(playerID)->GetPacketSender()->SendPlayerHealthManaPacket(changedClient->GetMatchId(), changedClient->GetStatus()->m_healthMana);
		}

		Resource::m_overExPool.push(_overEx);
	}

    void CNetworkMgr::PrepareStop()
    {
        {
            std::lock_guard lock(m_acceptMutex);
            m_stopping = true;
        }
        if (m_peers)
            m_peers->Stop();
    }

    void CNetworkMgr::DrainPeers()
    {
        if (m_draining.exchange(true) || m_stopping)
            return;

        const auto objects = CObjectMgr::GetInstance();
        objects->StopReservations();
        m_peers->Publish(wod::peer::ServiceState::Draining);
        const auto now = std::chrono::steady_clock::now();
        const auto announced = now + std::chrono::milliseconds(150);
        const auto deadline = now + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline && !m_workerFailed &&
            (std::chrono::steady_clock::now() < announced || objects->FreeMatchSlots() != MAX_MATCH))
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }

    void CNetworkMgr::PeerFunc()
    {
        if (!m_draining)
            m_peers->Publish(wod::peer::ServiceState::Ready, CObjectMgr::GetInstance()->FreeMatchSlots());

        m_peers->Run();
    }

    bool CNetworkMgr::PeerMessage(const wod::core::PeerConnection& _peer, wod::peer::Type _type, std::span<const char> _body)
    {
        using namespace wod::peer;
        if (_peer.m_role == Role::Match && m_matchPeer == _peer)
        {
            auto* objects = CObjectMgr::GetInstance();
            if (const auto req = Read<RoutedRoster>(_type, _body))
            {
                if (req->roster.slots != 15)
                    return false;

                // A lost ACK must replay the existing decision even if a lobby has since gone offline.
                if (objects->HasRoster(req->roster.id))
                    return m_peers->Send(_peer, Encode(objects->RegisterRoster(0, {}, req->roster, &req->origins)));

                for (size_t i = 0; i < req->origins.size(); ++i)
                {
                    const auto& origin = req->origins[i];
                    const auto it = m_lobbies.find(origin.lobby);
                    if (!origin.request || !origin.boot || !req->roster.players[i].ticket)
                        return false;

                    if (it == m_lobbies.end() || it->second.m_status.state != ServiceState::Ready || it->second.m_connection.m_boot != origin.boot || it->second.m_status.endpoint != origin.endpoint)
                        return m_peers->Send(_peer, Encode(RosterAck{req->roster.id, RosterStatus::Busy, 0xffff}));
                }

                return m_peers->Send(_peer, Encode(objects->RegisterRoster(0, {}, req->roster, &req->origins)));
            }

            if (const auto commit = Read<wod::peer::CommitRoster>(_type, _body))
            {
                const auto slot = objects->CommitRoster(commit->match);

                return slot ? m_peers->Send(_peer, Encode(Committed{commit->match, *slot})) :
                    m_peers->Send(_peer, Encode(RosterAck{commit->match, RosterStatus::Rejected, 0xffff}));
            }

            if (const auto closed = Read<ClosedAck>(_type, _body))
            {
                objects->AckClosure(closed->match);
                return true;
            }

            if (const auto cancel = Read<Cancel>(_type, _body))
                return m_peers->Send(_peer, Encode(objects->CancelRoster(0, *cancel)));

            if (Read<QueryActive>(_type, _body))
            {
                if (!m_snapshot)
                {
                    m_snapshot = objects->ActiveRosters();
                    m_snapshotOffset = 0;
                }

                return true;
            }

            if (const auto query = Read<QueryRoster>(_type, _body))
                return m_peers->Send(_peer, Encode(RosterAck{query->match, objects->HasRoster(query->match) ? RosterStatus::Admitted : RosterStatus::Cancelled, 0xffff}));

            return false;
        }

        const auto lobby = m_lobbies.find(_peer.m_instance);
        if (_peer.m_role != Role::Lobby || lobby == m_lobbies.end() || lobby->second.m_connection != _peer)
            return false;

        if (const auto roster = Read<Roster>(_type, _body))
        {
            if (!m_legacyMatch)
                return false;

            const auto ack = CObjectMgr::GetInstance()->RegisterRoster(_peer.m_instance, lobby->second.m_status.endpoint, *roster);
            m_peers->Send(_peer, Encode(ack));

            return true;
        }

        if (const auto cancel = Read<Cancel>(_type, _body))
        {
            const auto ack = CObjectMgr::GetInstance()->CancelRoster(_peer.m_instance, *cancel);
            m_peers->Send(_peer, Encode(ack));

            return true;
        }

        if (const auto ack = Read<RewardAck>(_type, _body))
        {
            m_rewards.Acknowledge(ack->id, _peer.m_instance);

            return true;
        }

        return false;
    }

    void CNetworkMgr::PeerState(const wod::core::PeerConnection& _peer, const std::optional<wod::peer::Status>& _status)
    {
        using namespace wod::peer;
        if (_peer.m_role == Role::Match && !m_legacyMatch)
        {
            if (_status && (!m_matchPeer || *m_matchPeer == _peer) && _status->state == ServiceState::Ready)
                m_matchPeer = _peer;
            else if (!_status && m_matchPeer == _peer)
            {
                m_matchPeer.reset();
                m_snapshot.reset();
            }

            return;
        }

        if (_peer.m_role != Role::Lobby)
            return;

        const auto found = m_lobbies.find(_peer.m_instance);
        if (_status)
        {
            const bool becameReady = _status->state == ServiceState::Ready &&
                (found == m_lobbies.end() || found->second.m_connection != _peer || found->second.m_status.state != ServiceState::Ready);
            m_lobbies.insert_or_assign(_peer.m_instance, LobbyPeer{_peer, *_status});
            if (becameReady)
                LogPrinter::PrintMsg("Peer ready lobby=" + std::to_string(_peer.m_instance));
        }
        else if (found != m_lobbies.end() && found->second.m_connection == _peer)
        {
            m_lobbies.erase(found);
            LogPrinter::PrintMsg("Peer down lobby=" + std::to_string(_peer.m_instance));
        }
    }

    void CNetworkMgr::PeerPulse()
    {
        CObjectMgr::GetInstance()->ExpireRosters();
        if (!m_draining)
            m_peers->Publish(wod::peer::ServiceState::Ready, CObjectMgr::GetInstance()->FreeMatchSlots());

        if (m_snapshot && m_matchPeer)
        {
            const size_t end = (std::min)(m_snapshot->size(), m_snapshotOffset + 32);
            while (m_snapshotOffset < end && m_peers->Send(*m_matchPeer, wod::peer::Encode((*m_snapshot)[m_snapshotOffset])))
                ++m_snapshotOffset;

            if (m_snapshotOffset == m_snapshot->size() && m_peers->Send(*m_matchPeer, wod::peer::Encode(wod::peer::SnapshotEnd{})))
                m_snapshot.reset();
        }

        const auto now = GetTickCount64();
        if (now < m_nextRewardCheck)
            return;

        m_nextRewardCheck = now + 1000;
        if (m_matchPeer && !m_snapshot)
        {
            for (const auto& id : CObjectMgr::GetInstance()->PendingClosures())
            {
                if (!m_peers->Send(*m_matchPeer, wod::peer::Encode(wod::peer::MatchClosed{id})))
                    break;
            }
        }

        m_rewards.SendAvailable([this](const auto& _reward) {
            const auto ready = m_lobbies.find(_reward.lobby);

            return ready != m_lobbies.end() && ready->second.m_status.state != wod::peer::ServiceState::NotReady &&
                m_peers->Send(ready->second.m_connection, wod::peer::Encode(_reward));
        });
    }

    void CNetworkMgr::QueueReward(const wod::peer::Reward& _reward)
    {
        if (!m_rewards.Enqueue(_reward))
            LogPrinter::PrintMsg("Peer reward has invalid or conflicting data");
    }

	void CNetworkMgr::InitializeMonster(int _matchNum)
	{
        // CSV가 제공하는 공통 위치 수 안에서만 그룹별 중복 없는 index를 고른다.
        const auto spawnGroup = [_matchNum](int _begin, int _count) {
            size_t positions = SIZE_MAX;
            for (int i=_begin; i<_begin+_count; ++i) {
                const auto npc = CObjectMgr::GetInstance()->GetNpc(_matchNum,i);
                const auto csv = NpcCsvMgr::GetInstance()->GetNpcCsv(npc->GetNpcType());
                if (!csv) throw std::runtime_error("missing NPC CSV for spawn");
                positions = (std::min)(positions,(std::min)(csv->m_respawnPos.size(),csv->m_respawnLook.size()));
            }
            if (positions < static_cast<size_t>(_count)) throw std::runtime_error("insufficient NPC spawn positions");
            auto indices = RandomUtil::GenerateUniqueRandomNumbers(0,static_cast<int>(positions)-1,_count);
            auto position = indices.begin();
            for (int i=_begin; i<_begin+_count; ++i,++position)
                CObjectMgr::GetInstance()->GetNpc(_matchNum,i)->Initialize(*position);
        };
        spawnGroup(MAX_MINION,1);
        spawnGroup(MAX_MINION+1,2);
        spawnGroup(MAX_MINION+3,6);
	}

    void CNetworkMgr::RegisterSkillEvent(int _match, const SKILL_EVENT& _event)
    {
        // 현재 스킬 타이머의 실행 여부는 유지한다. 큐의 수명은 경기 슬롯이 소유한다.
        auto& timer = m_skillTimers[_match];
        if (!timer)
            timer = std::make_unique<CSkillTimer>();

        timer->PushEvent(_event);
    }
}
