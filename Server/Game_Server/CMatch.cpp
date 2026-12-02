#include "pch.h"
#include "CMatch.h"
#include "ClientInfos.h"
#include "Stats.h"
#include "MatchTelemetry.h"
#include <ServerCore/Metrics.h>
#include <ServerCore/TickProfile.h>

namespace wod_server {
	void CMatch::SetReady(const CS_READY_PACKET* _packet)
	{
		m_clientReady[_packet->id] = _packet->ready;

		for (int id : m_clientid) {
			if (id == -1)
				continue;

			PACKET_SENDER(id)->SendReadyPacket(_packet->id, _packet->ready);
		}
	}

	void CMatch::SelectSkill(const CS_SKILL_SELECT_PACKET* _packet, std::shared_ptr<CClient> _client)
	{
		if (_client->GetMatchId() == 3) {
			_client->SetSkillNum(_packet->storage + 1, _packet->skill - (21 - 96 - 1));
		}
		else
			_client->SetSkillNum(_packet->storage + 1, _packet->skill);

		for (int id : m_clientid) {
			if (-1 == id)
				continue;

			if (_packet->id == 3) {
				PACKET_SENDER(id)->SendSelectSkillPacket(_packet->id, _packet->storage, _packet->skill + 1);
			}
			else {
				PACKET_SENDER(id)->SendSelectSkillPacket(_packet->id, _packet->storage, _packet->skill);
			}
		}
	}

	void CMatch::SelectJob(const CS_JOB_SELECT_PACKET* _packet, std::shared_ptr<CClient> _client)
	{
		_client->SetPlayerJob(_packet->job);
		_client->SetSkillNum(0, _packet->job + SKILL_OFFSET);

		for (int id : m_clientid) {
			if (id == -1)
				continue;

			PACKET_SENDER(id)->SendJobSelectPacket(_packet->id, _packet->job);
		}
	}

	void CMatch::SelectStat(const CS_STAT_SELECT_PACKET* _packet, std::shared_ptr<CClient> _client)
	{
		_client->SetInitializeStat(_packet->hp, _packet->mp, _packet->attack, _packet->magic_attack,
			_packet->defense, _packet->magic_defense, _packet->speed, _packet->tenacity, _packet->critical);
	}

	void CMatch::LoadingUpdate(int _matchNum)
	{
		if (m_sceneType != ESceneType::LoadingScene)
			return;

		Update();

		if (!IsLoadComplete()) {
            network::GetInstance()->RegisterTimerEvent({ _matchNum, TimeUtil::PassedTimeMSec(50), EVENT_TYPE::EV_LOADING_UPDATE, 0 });
            return;
        }

		// 스킬 쿨타임, 마나 소모량 세팅
		for (int id : m_clientid)
		{
			if (id == -1)
				continue;

			std::shared_ptr<CClient> player = CObjectMgr::GetInstance()->GetClient(id);
			player->SetSkillCoolTime(0, 0);
			player->SetMpConsumption(0, 0);
			for (int i = 1; i < MAX_SKILL + 1; ++i) {
				player->SetSkillCoolTime(i, GameUtil::GetCoolTime(player->GetPlayerJob(), player->GetSkillNum(i)));
				player->SetMpConsumption(i, GameUtil::GetMpConsumption(player->GetPlayerJob(), player->GetSkillNum(i)));
			}
			player->GetPacketSender()->SendCoolTimePacket(player->GetSkillCoolTime(0), player->GetSkillCoolTime(1), player->GetSkillCoolTime(2), player->GetSkillCoolTime(3), player->GetSkillCoolTime(4));
		}

		//Initialize HP, Mp
		for (int i = 0; i < MAX_PLAYER; ++i) {
			if (-1 == m_clientid[i])
				continue;

			if (i == 3) {
				std::shared_ptr<CClient> boss = CObjectMgr::GetInstance()->GetClient(m_clientid[i]);
				boss->GetStatus()->m_healthMana.SetMaxHp(BossStats::INIT_HP);
				boss->GetStatus()->m_healthMana.SetCurHp(BossStats::INIT_HP);
				boss->GetStatus()->m_healthMana.SetMaxMp(BossStats::INIT_MP);
				boss->GetStatus()->m_healthMana.SetCurMp(BossStats::INIT_MP);
				if (boss->GetPlayerJob() == 4) {
					//Ogre
					boss->InitializeBoundingBox(GameUtil::GetBossPlayerInitBB().m_offset, GameUtil::GetBossPlayerInitBB().m_extent, OGRE_SCALE);
				}
				else {
					//Programmer
					boss->InitializeBoundingBox(GameUtil::GetPlayerInitBB().m_offset, GameUtil::GetPlayerInitBB().m_extent, PLAYER_SCALE);
				}
			}
			else {
				std::shared_ptr<CClient> hero = CObjectMgr::GetInstance()->GetClient(m_clientid[i]);
				hero->GetStatus()->m_healthMana.SetMaxHp(HeroStats::INIT_HP);
				hero->GetStatus()->m_healthMana.SetCurHp(HeroStats::INIT_HP);
				hero->GetStatus()->m_healthMana.SetMaxMp(HeroStats::INIT_MP);
				hero->GetStatus()->m_healthMana.SetCurMp(HeroStats::INIT_MP);
				hero->InitializeBoundingBox(GameUtil::GetPlayerInitBB().m_offset, GameUtil::GetPlayerInitBB().m_extent, PLAYER_SCALE);
			}

			for (int id : m_clientid) {
				if (-1 == id)
					continue;

				PACKET_SENDER(id)->SendPlayerHealthManaPacket(i, CObjectMgr::GetInstance()->GetClient(m_clientid[i])->GetStatus()->m_healthMana);
			}

			//Initialize Packet for Tower and Nexus
			for (int j = 0; j < PATH_NUM; ++j) {
				PACKET_SENDER(m_clientid[i])->SendStructureStatChangePacket(j, CGameMgr::GetInstance()->GetTower(_matchNum, j)->GetMaxHp(), CGameMgr::GetInstance()->GetTower(_matchNum, j)->GetCurHp());
			}
			PACKET_SENDER(m_clientid[i])->SendStructureStatChangePacket(PATH_NUM, CGameMgr::GetInstance()->GetNexus(_matchNum)->GetMaxHp(), CGameMgr::GetInstance()->GetNexus(_matchNum)->GetCurHp());
			PACKET_SENDER(m_clientid[i])->SendStructureStatusChangePacket(3);
		}

		//Start Game
		for (int i = 0; i < MAX_PLAYER; ++i) {
			std::shared_ptr<CClient> player = CObjectMgr::GetInstance()->GetClient(m_clientid[i]);
			for (int j = 0; j < MAX_PLAYER; ++j) {
				if (CMatchMgr::GetInstance()->GetMatch(_matchNum).m_clientid[i] == -1)
					return;
				std::shared_ptr<CClient> otherClient = CObjectMgr::GetInstance()->GetClient(m_clientid[j]);
				player->GetPacketSender()->SendModelCustomizePacket(otherClient->GetMatchId(), otherClient->GetModelCustomize());
				player->GetPacketSender()->SendPlayerStatChangePacket(otherClient->GetMatchId(), otherClient->GetStatus()->GetStat());
			}
		}

		CGameMgr::GetInstance()->ActiveTower(true, _matchNum, 3);
		if (wod::core::JobMetrics::m_enabled.load())
		{
			std::array<std::string, 4> members;
			for (size_t slot = 0; slot < m_clientid.size(); ++slot)
				members[slot] = CObjectMgr::GetInstance()->GetClient(m_clientid[slot])->GetName();

			MatchTelemetry::Register(_matchNum, std::move(members));
			m_lastObservation.store(0);
			for (auto& due : m_minionSpawns)
				due.store(0);
		}

		CGameMgr::GetInstance()->SetLastTime(_matchNum);
		network::GetInstance()->InitializeMonster(_matchNum);
		m_sceneType = ESceneType::GameScene;
		network::GetInstance()->RegisterTimerEvent({ _matchNum, TimeUtil::CurTime(), EVENT_TYPE::EV_MATCH_UPDATE, -1 });
	}

	void CMatch::ConnectUpdate(int _matchNum)
	{
		if (m_sceneType != ESceneType::Connecting)
			return;

		Update();

		// 모든 클라인언트 로딩 완료 체크
		if (std::ranges::all_of(m_clientid, [](int _id) {return _id != -1; }))
		{
			for (const int id : m_clientid)
			{
				const auto& matchClient = CObjectMgr::GetInstance()->GetClient(id);
				matchClient->GetPacketSender()->SendModelCustomizePacket(matchClient->GetMatchId(), matchClient->GetModelCustomize());
				for (auto otherId : m_clientid)
				{
					if (id == otherId)
						continue;

					const auto& otherClient = CObjectMgr::GetInstance()->GetClient(otherId);
					matchClient->GetPacketSender()->SendAddPlayerPacket(otherClient->GetMatchId(), otherClient->GetLook(), otherClient->GetRight(), otherClient->GetModelCustomize());
				}
			}

			m_updateTime = TimeUtil::CurTime();
			m_sceneType = ESceneType::ReadyScene;
			network::GetInstance()->RegisterTimerEvent(TIMER_EVENT(_matchNum, TimeUtil::CurTime(), EVENT_TYPE::EV_READY_UPDATE, -1));

			return;
		}

		network::GetInstance()->RegisterTimerEvent({ _matchNum, TimeUtil::PassedTimeMSec(1000), EVENT_TYPE::EV_CONNECT_UPDATE, -1 });
	}

	void CMatch::ClientConnect(const CS_LOGIN_PACKET* _packet, const UserDataFromLobby& _data, std::shared_ptr<CClient> _client)
	{
		_client->SetName(_packet->name);
		_client->SetMatchNum(_data.m_matchNum);
		_client->SetMatchGeneration(_data.m_generation);
		RegisterClient(_data.m_id, _client->GetID());
		_client->SetMatchId(_data.m_id);
		_client->SetModelCustomize(_data.m_model);

		LogPrinter::PrintMsg(std::string(_packet->name) + " Connected");

		_client->GetPacketSender()->SendLoginPacket();
        if (CObjectMgr::GetInstance()->CompleteAdmission(_data.m_matchNum, _data.m_id))
            network::GetInstance()->RegisterTimerEvent({_data.m_matchNum, TimeUtil::PassedTimeMSec(1000), EVENT_TYPE::EV_CONNECT_UPDATE, -1});
	}

	void CMatch::ReadyUpdate(int _matchNum)
	{
		if (m_sceneType != ESceneType::ReadyScene)
			return;

		auto curTime = TimeUtil::CurTime();
		auto elapsedTime = std::chrono::duration_cast<std::chrono::microseconds>(curTime - m_updateTime).count() * 0.000001f;
		m_readyTime -= elapsedTime;
		m_updateTime = curTime;

		Update();

		// 게임시작
		if (IsAllReady() || m_readyTime <= 0.f)
		{
			// 선택 결과를 같은 TCP 연결에서 먼저 전송해야 클라이언트가 필요한 효과만 생성할 수 있다.
			CGameMgr::GetInstance()->SkillAutoSelect(_matchNum);

			for (const auto id : m_clientid)
				CObjectMgr::GetInstance()->GetClient(id)->GetPacketSender()->SendGameStartPacket();

			m_sceneType = ESceneType::LoadingScene;

			//Initialize Client Position
			for (size_t i = 0; i < ClientInfos::HERO_START_POS.size(); ++i)
				CObjectMgr::GetInstance()->GetClient(m_clientid[i])->SetPos(ClientInfos::HERO_START_POS[i]);

			CObjectMgr::GetInstance()->GetClient(m_clientid[3])->SetPos(ClientInfos::BOSS_START_POS);

			for (int i = 0; i < MAX_PLAYER; ++i) {
				const auto& client = CObjectMgr::GetInstance()->GetClient(m_clientid[i]);
				for (int j = 0; j < MAX_PLAYER; ++j) {
					PACKET_SENDER(m_clientid[j])->SendMovePacket(i, client->GetPos(), client->GetDir());
				}
			}

			network::GetInstance()->RegisterTimerEvent({ _matchNum, std::chrono::system_clock::now(), EVENT_TYPE::EV_LOADING_UPDATE, 0 });
			return;
		}

		// 준비시간 업데이트
		for (const auto id : m_clientid)
			PACKET_SENDER(id)->SendGameTimePacket(static_cast<int>(::ceil(m_readyTime)), 0);

		network::GetInstance()->RegisterTimerEvent({ _matchNum, TimeUtil::PassedTimeMSec(50), EVENT_TYPE::EV_READY_UPDATE, 0 });
	}

	void CMatch::TeleportStart(std::shared_ptr<CClient> _client)
	{
		int teleport;
		if (!GameUtil::CheckTeleportCollision(_client->GetPos(), teleport) || _client->GetTeleport() || !_client->CheckTeleportCoolTime())
			return;

		_client->SetTeleport(true);
		_client->SetPos(TELEPORT_POS[teleport]);
		_client->SetTeleportNum(teleport);
		_client->SetTeleportLastUsedTime();
		_client->GetPacketSender()->SendTeleportActivePacket(false);

		for (int id : m_clientid) {
			if (id == -1)
				continue;
			PACKET_SENDER(id)->SendTeleportPacket(_client->GetMatchId(), false);
		}
	}

	void CMatch::UseItem(const CS_USE_ITEM_PACKET* _packet, std::shared_ptr<CClient> _client)
	{
		if (!_client->GetItemInfo(_packet->itemNum)->m_exist)
			return;

		auto it = ItemCsvMgr::m_ITEMKINDToEItemType.find(_client->GetItemInfo(_packet->itemNum)->GetType());
		if (it == ItemCsvMgr::m_ITEMKINDToEItemType.end())
			return;

		if (false == CItemFactory::UseItem(it->second, _client)) {
			LogPrinter::PrintMsg("Failed To Use Item");
			return;
		}

		_client->GetItemInfo(_packet->itemNum)->m_exist = false;
		_client->GetItemInfo(_packet->itemNum)->SetType(ITEMKIND::NONE);
	}

	void CMatch::InGameUpdate(int _matchNum)
	{
		if (m_sceneType != ESceneType::GameScene)
			return;

#if defined(WOD_MATCH_OUTCOME_FIXTURE) && defined(LOCAL_TEST) && !defined(WITH_DATABASE)
        // 테스트 전용 빌드는 실제 피해 판정에서 시작해 통합 경로의 결과를 결정한다.
        auto* game = CGameMgr::GetInstance();
        if (game->IsGameOver(_matchNum) < 0 && game->GetGameTime(_matchNum) >= 2.f &&
            std::ranges::all_of(m_clientid, [](int _id) { return _id >= 0; }))
        {
            wchar_t outcome[2]{};
            if (GetEnvironmentVariableW(L"WOD_MATCH_OUTCOME_FIXTURE", outcome, 2) == 1)
            {
                if (outcome[0] == L'H')
                    CObjectMgr::GetInstance()->GetClient(m_clientid[3])->Damage(10000, 0, DAMAGE_TYPE::MAGIC, m_clientid[0]);
                else if (outcome[0] == L'B')
                {
                    game->SetNexusAttackPossible(_matchNum, true);
                    game->GetNexus(_matchNum)->Damage(10000);
                }
            }
        }
#endif

		// id == match number
		if (-1 == CGameMgr::GetInstance()->IsGameOver(_matchNum)) {
			CNetworkMgr::GetInstance()->RegisterTimerEvent({ _matchNum, TimeUtil::NextFrameTime(), EVENT_TYPE::EV_MATCH_UPDATE, -1 });
		}
		else {
			m_sceneType = ESceneType::ResultScene;
			CNetworkMgr::GetInstance()->RegisterTimerEvent({ _matchNum, std::chrono::system_clock::now() + std::chrono::seconds(10), EVENT_TYPE::EV_MATCH_FINISH, -1 });
			PublishTelemetry(_matchNum, TimeUtil::CurTime(), true);

            const auto heroWon = static_cast<bool>(CGameMgr::GetInstance()->IsGameOver(_matchNum));
            const auto earnToken = static_cast<short>(10 + CGameMgr::GetInstance()->GetGameTime(_matchNum) / 30.0f);
            if (const auto reward = CObjectMgr::GetInstance()->MatchReward(_matchNum, earnToken, heroWon))
                network::GetInstance()->QueueReward(*reward);

			return;
		}

        using Profile = wod::core::TickProfile;
        float elapsedTime;
        {
            Profile::Scope scope(Profile::Stage::Clock);
            elapsedTime = CGameMgr::GetInstance()->UpdateGameData(_matchNum);
        }
        auto now = CGameMgr::GetInstance()->GetLastTime(_matchNum);

        {
            Profile::Scope scope(Profile::Stage::Jobs);
            Update();
        }

        //Match Update -> move, rotate
		for (auto id : m_clientid)
		{
			if (-1 == id)
				continue;

			std::shared_ptr<CClient> myClient = CObjectMgr::GetInstance()->GetClient(id);
            {
                Profile::Scope scope(Profile::Stage::PlayerUpdate);
                myClient->Update(elapsedTime);
            }
            Profile::Scope broadcast(Profile::Stage::PlayerSend);
            for (auto sendId : m_clientid) {
				if (sendId == -1)
					continue;

				// Send Move Packet to other client (i info to j)
				PACKET_SENDER(sendId)->SendMovePacket(myClient->GetMatchId(), myClient->GetPos(), myClient->GetDir());
				PACKET_SENDER(sendId)->SendMovePacket(myClient->GetMatchId(), myClient->GetPos(), myClient->GetDir());
			}
		}

		//Npc Update
		for (int i = 0; i < MAX_MINION + MONSTER_NUM; ++i) {
            const auto npc = CObjectMgr::GetInstance()->GetNpc(_matchNum,i);
            if (npc->m_active.load())
            {
                Profile::Scope scope(i < MAX_MINION ? Profile::Stage::MinionUpdate : Profile::Stage::MonsterUpdate);
                npc->Update(elapsedTime);
            }
        }

        {
            Profile::Scope periodic(Profile::Stage::Periodic);
            //골드 지급
            if (now - m_lastGoldUpdateTime >= std::chrono::milliseconds(300))
            {
                for (int clientID : m_clientid)
                {
                    if (clientID == -1)
                        continue;

                    const auto client = CObjectMgr::GetInstance()->GetClient(clientID);
                    client->SetGold(client->GetGold() + 1);
                    client->GetPacketSender()->SendGoldPacket(client->GetMatchId(), client->GetGold());
                }

                m_lastGoldUpdateTime = now;
            }

            // 플레이어 힐
            if (now - m_lastPlayerHeal >= std::chrono::milliseconds(ClientInfos::HEAL_COOLTIME))
            {
                constexpr float HP_HEAL_PERCENTAGE = 0.1f;  // 데이터로 빼자
                constexpr float MP_HEAL_PERCENTAGE = 0.15f; // 데이터로 빼자
                for (int clientID : m_clientid)
                {
                    if (clientID == -1)
                        continue;

                    const auto& healedClient = CObjectMgr::GetInstance()->GetClient(clientID);
                    healedClient->GetStatus()->m_healthMana.HealHp(static_cast<int>(healedClient->GetStatus()->m_healthMana.GetMaxHp() * HP_HEAL_PERCENTAGE));
                    healedClient->GetStatus()->m_healthMana.HealMp(static_cast<int>(healedClient->GetStatus()->m_healthMana.GetMaxMp() * MP_HEAL_PERCENTAGE));

                    for (int clID : m_clientid)
                    {
                        if (clID == -1)
                            continue;
                        PACKET_SENDER(clID)->SendPlayerHealthManaPacket(healedClient->GetMatchId(), healedClient->GetStatus()->m_healthMana);
                    }
                }

                m_lastPlayerHeal = now;
            }

            //미니언 리스폰
            // 한 웨이브에 4마리, 맵에 최대 12마리 존재가능
            if (now - m_lastMinionRespawn >= std::chrono::milliseconds(NpcCsvMgr::GetInstance()->GetNpcCsv(ENpcType::Minion)->RespawnTime))
            {
                int cnt = 0;
                for (int i = 0;; ++i)
                {
                    if (cnt == MINION_WAVE || i == MAX_MINION)
                        break;

                    auto npc = CObjectMgr::GetInstance()->GetNpc(_matchNum, i);
                    if (!npc || npc->m_active)
                        continue;

                    const auto due = std::chrono::system_clock::now() + std::chrono::seconds(2 * (cnt + 1));
                    network::GetInstance()->RegisterTimerEvent({NPC_ID + i, due, EVENT_TYPE::EV_NPC_ACTIVE, _matchNum});
                    m_minionSpawns[i].store(std::chrono::duration_cast<std::chrono::milliseconds>(due.time_since_epoch()).count());
                    cnt++;
                }

                m_lastMinionRespawn = now;
            }
        }
        {
            Profile::Scope scope(Profile::Stage::Observation);
            PublishTelemetry(_matchNum, now);
        }
    }

    void CMatch::PublishTelemetry(int _matchNum, TimePoint _now, bool _finished)
    {
        if (!wod::core::JobMetrics::m_enabled.load())
            return;

        MatchTelemetry::Sample sample;
        const auto epoch = [](TimePoint _time) {
            return std::chrono::duration_cast<std::chrono::milliseconds>(_time.time_since_epoch()).count();
        };
        sample.m_timestampMs = epoch(_now);
        auto previous = m_lastObservation.load();
        if (!_finished && (sample.m_timestampMs - previous < 1000 || !m_lastObservation.compare_exchange_strong(previous, sample.m_timestampMs)))
            return;

        sample.m_gameMs = static_cast<int64_t>(CGameMgr::GetInstance()->GetGameTime(_matchNum) * 1000);
        sample.m_nextWaveMs = epoch(m_lastMinionRespawn + std::chrono::milliseconds(NpcCsvMgr::GetInstance()->GetNpcCsv(ENpcType::Minion)->RespawnTime));
        sample.m_fence = CGameMgr::GetInstance()->GetFence(_matchNum);
        sample.m_fenceAtGameMs = CGameMgr::m_fenceReleaseSeconds * 1000LL;
        sample.m_finished = _finished;
        for (int id = 0; id < MAX_MINION; ++id)
        {
            if (CObjectMgr::GetInstance()->GetNpc(_matchNum, id)->m_active.load())
                ++sample.m_activeMinions;

            const auto due = m_minionSpawns[id].load();
            if (due)
                sample.m_spawns.emplace_back(id, due);
        }

        MatchTelemetry::Publish(_matchNum, std::move(sample));
    }

    void CMatch::Update()
	{
		m_jobQueue.ProcessJob();
	}

    void CMatch::ResetAdmission()
    {
        ++m_generation;
        m_clientid.fill(-1);
        m_clientReady.fill(false);
        m_clientLoading.fill(false);
        m_sceneType = ESceneType::Connecting;
        m_readyTime = 120.f;
        m_updateTime = {};
        m_lastGoldUpdateTime = {};
        m_lastPlayerHeal = {};
        m_lastMinionRespawn = {};
        m_lastObservation = 0;
        for (auto& spawn : m_minionSpawns)
            spawn = 0;

        m_jobQueue.Clear();
    }

    bool CMatch::RequiresAbort(uint8_t _participants, uint8_t _disconnected) const
    {
        if (!AllowsGameplay() || !_disconnected)
            return false;

        constexpr uint8_t Heroes = 7;
        constexpr uint8_t Boss = 8;

        return m_sceneType != ESceneType::GameScene || _participants != (Heroes | Boss) ||
            (_disconnected & Boss) || (_disconnected & Heroes) == Heroes;
    }

    bool CMatch::StartSolo()
    {
        if (m_sceneType != ESceneType::Connecting)
            return false;

        m_sceneType = ESceneType::GameScene;

        return true;
    }

    bool CMatch::StartClosing()
    {
        if (m_sceneType == ESceneType::Closing)
            return false;

        m_sceneType = ESceneType::Closing;

        return true;
    }

}
