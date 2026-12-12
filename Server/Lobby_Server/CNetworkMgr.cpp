#include "pch.h"
#include <Protocol/Validation.h>
#include "CNetworkMgr.h"
#include "CMatchMgr.h"
#include "TCPSocket.h"

namespace wod_server
{
std::unique_ptr<CNetworkMgr> CNetworkMgr::m_instance;

bool CNetworkMgr::Initialize()
{
    m_dataBaseThread = new CDataBaseThread();
    auto config = wod::core::PeerConfig::Load(wod::peer::Role::Lobby);
    m_legacyMatch = config.m_legacyMatch;
    m_requiresAdmissionTickets = config.m_certificate.has_value();
    config.m_databaseRewards = m_dataBaseThread->IsEnabled();
    const auto port = config.m_publicEndpoint.port;
    const auto instance = config.m_instance;
    m_peers = std::make_unique<wod::core::PeerManager>(std::move(config),
        [this](const auto& _peer, auto _type, auto _body) { return PeerMessage(_peer, _type, _body); },
        [this](const auto& _peer, const auto& _status) { PeerState(_peer, _status); }, [this] { PeerPulse(); });

    if (!m_dataBaseThread->IsEnabled())
        m_localRewards = std::make_unique<wod::core::PeerRewardStore>(wod::core::PeerStateDirectory(L"lobby-local", instance));
    m_handle = std::make_shared<TCPSocket>();

    m_iocpfunc.insert({OP_TYPE::OP_ACCEPT, [this](int _id, int _bytes, OverlapEx* _over_ex) {
                           CNetworkMgr::Accept(_id, _bytes, _over_ex);
                       }});
    m_iocpfunc.insert({OP_TYPE::OP_RECV, [this](int _id, int _bytes, OverlapEx* _over_ex) {
                           CNetworkMgr::Recv(_id, _bytes, _over_ex);
                       }});
    m_iocpfunc.insert({OP_TYPE::OP_SEND, [this](int _id, int _bytes, OverlapEx* _over_ex) {
                           CNetworkMgr::Send(_id, _bytes, _over_ex);
                       }});
    m_iocpfunc.insert({OP_TYPE::OP_DISCONNECT, [this](int _id, int _bytes, OverlapEx* _over_ex) {
                           CNetworkMgr::Disconnect(_id, _bytes, _over_ex);
                       }});
    ;

    // Make Socket Pool
    for (int i = 0; i < MAX_SOCKET; ++i)
    {
        SOCKET s = NetworkRuntime::Get().CreateSocket();
        Resource::m_socketpool.push(s);

        //Register socket to iocp, Create Client Objects
        int id = static_cast<int>(s);
        NetworkRuntime::Get().Attach(s, id);
        CUserMgr::GetInstance()->MakeClientObject(id);
    }

    for (int i = 0; i < MAX_OVEREX_OBJECT; ++i)
    {
        OverlapEx* overEx = new OverlapEx;
        Resource::m_overExPool.push(overEx);
    }

    m_handle->Bind(SockAddr(port));
    m_handle->Listen();

    SocketResource socketResource;
    Resource::m_socketpool.try_pop(socketResource);
    m_handle->Accept(socketResource.m_socket);

    m_clientNum = 0;

    m_p2pNetwork = new CP2PNetwork;

    return true;
}

bool CNetworkMgr::Release()
{
    PrepareStop();
    NetworkRuntime::Get().RequestStop(1);
    wod::core::Completion completion;
    while (NetworkRuntime::Get().Stats().m_pending && NetworkRuntime::Get().Poll(completion))
    {
        for (auto* sent : completion.AdditionalSends())
            Resource::m_overExPool.push(static_cast<OverlapEx*>(sent));

        auto op = completion.m_context->m_operation;
        if (op == wod::core::IoOperation::Send || op == wod::core::IoOperation::Disconnect || op == wod::core::IoOperation::AppEvent)
            Resource::m_overExPool.push(static_cast<OverlapEx*>(completion.m_context));
    }
    NetworkRuntime::Get().Finish();
    LogPrinter::PrintMsg("ServerCore stop pending=0 sockets=0 leased=" + std::to_string(Resource::m_overExPool.Leased()));
    Resource::m_overExPool.Clear();
    SocketResource socket;
    while (Resource::m_socketpool.try_pop(socket))
    {
    }
    delete m_p2pNetwork;
    m_p2pNetwork = nullptr;
    delete m_dataBaseThread;
    m_dataBaseThread = nullptr;
    m_rewardWork.clear();
    m_localRewards.reset();
    m_peers.reset();
    m_handle.reset();
    return true;
}

void CNetworkMgr::IOCPFunc()
{

    try
    {
        wod::core::Completion completion;
        while (NetworkRuntime::Get().Poll(completion))
        {
            for (auto* sent : completion.AdditionalSends())
                Resource::m_overExPool.push(static_cast<OverlapEx*>(sent));

            auto* over = static_cast<OverlapEx*>(completion.m_context);
            const auto operation = over->m_operation;
            if (m_stopping.load() || NetworkRuntime::Get().IsStopping())
            {
                if (operation == wod::core::IoOperation::Send || operation == wod::core::IoOperation::Disconnect || operation == wod::core::IoOperation::AppEvent)
                    Resource::m_overExPool.push(over);
                continue;
            }
            if (completion.m_error || (operation == wod::core::IoOperation::Receive && completion.m_bytes == 0))
            {
                if (operation == wod::core::IoOperation::Send)
                {
                    Resource::m_overExPool.push(over);
                    continue;
                }
                if (operation == wod::core::IoOperation::Accept)
                {
                    m_workerFailed.store(true);
                    LogPrinter::PrintMsg("Accept failed: " + std::to_string(completion.m_error));
                    wod::core::ProcessStopSignal::Request(GetCurrentProcessId());
                    continue;
                }
                if (operation != wod::core::IoOperation::Disconnect)
                {
                    CUserMgr::GetInstance()->DisconnectClient(static_cast<int>(completion.m_key));
                    continue;
                }
            }

            auto found = m_iocpfunc.find(over->GetOP());
            if (found != m_iocpfunc.end())
                found->second(static_cast<int>(completion.m_key), static_cast<int>(completion.m_bytes), over);
            else
            {
                LogPrinter::PrintMsg("Unknown application completion");
                if (operation == wod::core::IoOperation::AppEvent)
                    Resource::m_overExPool.push(over);
            }
        }
    }
    catch (const std::exception& error)
    {
        m_workerFailed.store(true);
        LogPrinter::PrintMsg(std::string("IOCP worker failed: ") + error.what());
        wod::core::ProcessStopSignal::Request(GetCurrentProcessId());
    }
}

void CNetworkMgr::TimerFunc()
{
    try
    {
        std::unique_lock lock(m_timerMutex);
        while (!m_stopping.load())
        {
            if (m_timerQueue.empty())
            {
                lock.unlock();
                m_timerReady.Wait();
                lock.lock();
                continue;
            }

            const auto deadline = m_timerQueue.top().m_wakeUpTime;
            if (deadline > std::chrono::steady_clock::now())
            {
                lock.unlock();
                m_timerReady.Wait(deadline);
                lock.lock();
                continue;
            }

            auto event = m_timerQueue.top();
            m_timerQueue.pop();
            lock.unlock();
            event.m_dispatch(); // 위치/방향은 읽지 않고 기존 유저 FIFO에 작업만 추가한다.
            lock.lock();
        }

        m_timerQueue = {};
    }
    catch (const std::exception& _error)
    {
        m_workerFailed.store(true);
        LogPrinter::PrintMsg(std::string("Timer worker failed: ") + _error.what());
        wod::core::ProcessStopSignal::Request(GetCurrentProcessId());
    }
}

void CNetworkMgr::PrepareStop()
{
    {
        std::scoped_lock lock(m_timerMutex, m_rewardMutex);
        m_stopping.store(true);
    }

    if (m_peers)
        m_peers->Stop();

    m_timerReady.Notify();
    m_rewardReady.notify_all();
}

void CNetworkMgr::DrainPeers()
{
    if (m_draining.exchange(true) || m_stopping)
        return;

    m_peers->Publish(wod::peer::ServiceState::Draining);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
}

void CNetworkMgr::PeerFunc()
{
    m_peers->Publish(wod::peer::ServiceState::Ready);
    m_peers->Run();
}

bool CNetworkMgr::RegisterEvent(TIMER_EVENT _event)
{
    bool earlier;
    {
        std::lock_guard lock(m_timerMutex);
        if (m_stopping.load())
            return false;

        earlier = m_timerQueue.empty() || _event.m_wakeUpTime < m_timerQueue.top().m_wakeUpTime;
        m_timerQueue.push(std::move(_event));
    }

    if (earlier)
        m_timerReady.Notify();

    return true;
}

void CNetworkMgr::DataBaseFunc()
{
    if (m_dataBaseThread)
        m_dataBaseThread->Stop();
}

const HANDLE& CNetworkMgr::GetHandle() const
{
    return m_handle->GetHandle();
}

void CNetworkMgr::Accept(int _id, int _bytes, OverlapEx* _over_ex)
{

    const auto socket = m_handle->GetClientSocket();
    const int index = static_cast<int>(socket);
    SOCKADDR_IN address{};
    int length = sizeof(address);
    getpeername(socket, reinterpret_cast<SOCKADDR*>(&address), &length);
    char text[INET_ADDRSTRLEN]{};
    inet_ntop(AF_INET, &address.sin_addr, text, INET_ADDRSTRLEN);
    const bool admitted = m_clientNum.fetch_add(1) < MAX_CLIENT;
    GLobbyDispatcher->PostGlobal([index, ip = std::string(text), admitted] {
        if (admitted)
        {
            CUserMgr::GetInstance()->InitializeClient(index, ip);
        }
        else
        {
            auto* client = CUserMgr::GetInstance()->GetClient(index);
            client->Initialize(index);
            client->Disconnect();
        }
    });
    m_handle->GetOverEx().ResetOver();

    SocketResource socketResource;
    if (Resource::m_socketpool.try_pop(socketResource))
    {
        m_handle->Accept(socketResource.m_socket);
    }
    else
    {
        SOCKET s = NetworkRuntime::Get().CreateSocket();
        NetworkRuntime::Get().Attach(s, static_cast<int>(s));
        CUserMgr::GetInstance()->MakeClientObject(static_cast<int>(s));
        m_handle->Accept(s);
    }
}

void CNetworkMgr::Recv(int _id, int _bytes, OverlapEx* _overEx)
{
    auto* client = CUserMgr::GetInstance()->GetClient(_id);
    const auto session = client->GetPacketSender()->GetSession();
    session->WithGeneration(session->Generation(), [&] {
        client->Receive(_bytes, _overEx);
    });
}

void CNetworkMgr::Send(int _id, int _bytes, OverlapEx* _overEx)
{
    Resource::m_overExPool.push(_overEx);
}

void CNetworkMgr::Disconnect(int _id, int _bytes, OverlapEx* _overEx)
{
    CClient* client = CUserMgr::GetInstance()->GetClient(_id);
    client->QueueDisconnect();

    _overEx->Reset();
    Resource::m_overExPool.push(_overEx);

    --m_clientNum;
}

bool CNetworkMgr::PeerMessage(const wod::core::PeerConnection& _peer, wod::peer::Type _type, std::span<const char> _body)
{
    using namespace wod::peer;
    if (_peer.m_role == Role::Match && !m_legacyMatch)
    {
        if (const auto result = Read<QueueResult>(_type, _body))
        {
            if (!result->request || result->waiting > 1)
                return false;

            return GLobbyDispatcher->PostGlobal([_peer, reply = *result] { CMatchMgr::GetInstance()->QueueReply(_peer, reply); });
        }

        if (const auto assignment = Read<Assignment>(_type, _body))
        {
            if (!assignment->request || !assignment->match || !assignment->ticket || assignment->seat >= 4 || !assignment->game.port ||
                !std::memchr(assignment->game.address.data(), 0, assignment->game.address.size()))
                return false;

            return GLobbyDispatcher->PostGlobal([_peer, offer = *assignment] { CMatchMgr::GetInstance()->Assigned(_peer, offer); });
        }

        return false;
    }

    if (_peer.m_role != Role::Game)
        return false;

    if (const auto ack = Read<RosterAck>(_type, _body))
    {
        if (!ack->id || ack->status < RosterStatus::Registered || ack->status > RosterStatus::Admitted)
            return false;

        return GLobbyDispatcher->PostGlobal([_peer, result = *ack] { CMatchMgr::GetInstance()->PeerAck(_peer, result); });
    }

    const auto reward = Read<Reward>(_type, _body);
    if (!reward || reward->lobby != m_peers->Instance() || !wod::core::ValidReward(*reward))
        return false;

    {
        std::lock_guard lock(m_rewardMutex);
        if (m_rewardWork.size() >= 128)
            return true; // The owner retains the result until it receives the ACK.

        if (!m_rewardWork.try_emplace(reward->id, IncomingReward{_peer, *reward}).second)
            return true;
    }

    if (m_dataBaseThread->IsEnabled())
    {
        SubmitPeerReward(_peer, *reward);
    }
    else
    {
        m_rewardReady.notify_one();
    }

    return true;
}

void CNetworkMgr::PeerState(const wod::core::PeerConnection& _peer, const std::optional<wod::peer::Status>& _status)
{
    if (_peer.m_role == wod::peer::Role::Match && !m_legacyMatch)
        GLobbyDispatcher->PostGlobal([_peer, _status] { CMatchMgr::GetInstance()->MatcherState(_peer, _status); });

    if (_peer.m_role == wod::peer::Role::Game)
        GLobbyDispatcher->PostGlobal([_peer, _status] { CMatchMgr::GetInstance()->PeerState(_peer, _status); });
}

void CNetworkMgr::PeerPulse()
{
    if (!CMatchMgr::GetInstance()->NeedsRetry() || m_peerPulseQueued.exchange(true))
        return;

    if (!GLobbyDispatcher->PostGlobal([this] {
            CMatchMgr::GetInstance()->RetryTransfers();
            m_peerPulseQueued = false;
        }))
        m_peerPulseQueued = false;
}

void CNetworkMgr::SubmitPeerReward(const wod::core::PeerConnection& _peer, const wod::peer::Reward& _reward)
{
    // The game owns unacknowledged results. Only the committed receipt permits an ACK.
    const auto release = [this, id = _reward.id] {
        std::lock_guard lock(m_rewardMutex);
        m_rewardWork.erase(id);
    };
    const bool accepted = m_dataBaseThread->Submit(
        [this, peer = _peer, reward = _reward, release](CDataBase& _database) {
            const auto commit = _database.CommitPeerReward(reward);
            if (commit == PeerRewardCommit::Failed)
                throw std::runtime_error("Peer reward not committed");

            std::array<PlayerInfo, 4> balances{};
            for (size_t i = 0; i < balances.size(); ++i)
                balances[i] = _database.ReadBalance(reward.players[i].name);

            _database.ThrowIfFailed();
            GLobbyDispatcher->PostGlobal([this, reward, balances, commit] {
                for (size_t i = 0; i < balances.size(); ++i)
                    CUserMgr::GetInstance()->PublishBalance(reward.players[i].name, balances[i]);

#ifdef WITH_DATABASE
                if (commit != PeerRewardCommit::Applied)
                    return;

                const auto complete = static_cast<std::time_t>(reward.completedAt);
                std::tm utc{};
                if (gmtime_s(&utc, &complete) != 0)
                    return;

                for (const auto& player : reward.players)
                {
                    TransactionData transaction{};
                    memcpy_s(transaction.name, NAME_SIZE, player.name, NAME_SIZE);
                    transaction.token = player.token;
                    std::strftime(transaction.time, sizeof(transaction.time), "%Y-%m-%d %H:%M:%S", &utc);
                    m_p2pNetwork->InsertTransaction(transaction);
                }
#endif
            });
            SendPeer(peer, wod::peer::Encode(wod::peer::RewardAck{reward.id}));
            release();
        },
        [release](CDataBaseThread::Failure) { release(); }, true);
    if (!accepted)
        release();
}

void CNetworkMgr::PeerRewardFunc()
{
    if (!m_localRewards)
        return;

    while (!m_stopping)
    {
        IncomingReward incoming;
        {
            std::unique_lock lock(m_rewardMutex);
            m_rewardReady.wait(lock, [this] { return m_stopping || !m_rewardWork.empty(); });
            if (m_stopping)
                break;

            incoming = m_rewardWork.begin()->second;
        }

        const auto& reward = incoming.m_reward;
        const bool committed = m_localRewards->Record(reward);
        if (committed)
            SendPeer(incoming.m_peer, wod::peer::Encode(wod::peer::RewardAck{incoming.m_reward.id}));

        {
            std::lock_guard lock(m_rewardMutex);
            m_rewardWork.erase(incoming.m_reward.id);
        }
    }
}
}
