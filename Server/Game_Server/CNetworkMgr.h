#pragma once
#include <DirectXCollision.h>
#include <DirectXMath.h>
#include "TCPSocket.h"
#include "CSkillTimer.h"
#include <ServerCore/PeerManager.h>
#include <ServerCore/PeerRewards.h>
#include <map>

namespace wod_server {
	class Session;
	class CClient;
	struct SKILL_EVENT;

	enum class EVENT_TYPE { EV_CONNECT_UPDATE, EV_READY_UPDATE, EV_LOADING_UPDATE, EV_MATCH_UPDATE, EV_SKILL_END, EV_STAT_CHANGE, EV_MATCH_FINISH, EV_HEALTHMANA_CHANGE, EV_NPC_ACTIVE};
	struct TIMER_EVENT {
		int m_objID;
		std::chrono::system_clock::time_point m_wakeUpTime;
		EVENT_TYPE m_eventID;
		int m_targetID;
		CStat m_changeStat;
		int m_changeMaxHp;
		int m_changeMaxMp;
        uint64_t m_sessionGeneration = 0;
        bool m_checkSessionGeneration = false;
        int m_match = -1;
        uint64_t m_matchGeneration = 0;
		constexpr bool operator < (const TIMER_EVENT& _l) const
		{
			return (m_wakeUpTime > _l.m_wakeUpTime);
		}
	};

	class CNetworkMgr : public TSingleton<CNetworkMgr>
	{
	public:
		bool Initialize() override;
		bool Release() override;

		void IOCPFunc();
        void PrepareStop();
        void DrainPeers();
        void AbortClientConnection(CClient& _client);
        bool WorkerFailed() const { return m_workerFailed.load(); }
        bool IsStopping() const { return m_stopping.load(); }
		void TimerFunc();
        void PeerFunc();

		const HANDLE& GetHandle() const { return m_handle->GetHandle(); }

		void RegisterTimerEvent(const TIMER_EVENT& _ev);
		void RegisterSkillEvent(int _match, const SKILL_EVENT& _event);

		void InitializeMonster(int _matchNum);

        void QueueReward(const wod::peer::Reward& _reward);

	private:
		void ProcessTimerEvent(const TIMER_EVENT& _ev);
        void StartAcceptLocked();
        void RecycleAcceptSocket(int _id, bool _replace);
		//IOCP Func
		void Accept(int _id, int _bytes, OverlapEx* _over_ex);
		void Recv(int _id, int _bytes, OverlapEx* _over_ex);
		void Send(int _id, int _bytes, OverlapEx* _over_ex);
		void Disconnect(int _id, int _bytes, OverlapEx* _over_ex);
		void ConnectUpdate(int _id, int _bytes, OverlapEx* _over_ex);
		void ReadyUpdate(int _id, int _bytes, OverlapEx* _over_ex);
		void LoadingUpdate(int _id, int _bytes, OverlapEx* _over_ex);
		void MatchUpdate(int _id, int _bytes, OverlapEx* _overEx);
		void MonsterHeal(int _id, int _bytes, OverlapEx* _overEx);
		void NpcActive(int _id, int _bytes, OverlapEx* _overEx);
		void MatchFinish(int _id, int _bytes, OverlapEx* _overEx);
        void MatchMemberLeft(int _id, int _bytes, OverlapEx* _overEx);
        void FinishMatch(int _match, std::optional<bool> _heroWon);
        void ReleaseClosedMatch(int _match);
		void HealthManaChange(int _id, int _bytes, OverlapEx* _overEx);

        bool PeerMessage(const wod::core::PeerConnection& _peer, wod::peer::Type _type, std::span<const char> _body);
        void PeerState(const wod::core::PeerConnection& _peer, const std::optional<wod::peer::Status>& _status);
        void PeerPulse();

	private:
		std::atomic_bool m_stopping = false;
        std::atomic_bool m_workerFailed = false;
        std::shared_ptr<TCPSocket> m_handle = nullptr;
        std::unique_ptr<wod::core::PeerManager> m_peers;
        struct LobbyPeer
        {
            wod::core::PeerConnection m_connection;
            wod::peer::Status m_status;
        };
        std::map<uint16_t, LobbyPeer> m_lobbies;
        std::optional<wod::core::PeerConnection> m_matchPeer;
        bool m_legacyMatch = false;
        std::optional<std::vector<wod::peer::GameRoster>> m_snapshot;
        size_t m_snapshotOffset = 0;
        wod::core::PeerRewardQueue m_rewards;
        uint64_t m_nextRewardCheck = 0;
        std::atomic_bool m_draining = false;

        std::mutex m_acceptMutex;
        std::array<std::shared_ptr<Session>, MAX_SOCKET> m_acceptSockets;
        std::queue<int> m_freeAccept;
        std::queue<int> m_replaceAccept;
        std::array<bool, MAX_SOCKET> m_abortingAccept{};
        size_t m_abortingCount = 0;
        int m_pendingAccept = -1;

		std::unordered_map<OP_TYPE, std::function<void(int, int, OverlapEx*)>> m_iocpfunc;

        std::array<std::unique_ptr<CSkillTimer>, MAX_MATCH> m_skillTimers;
		concurrency::concurrent_priority_queue<TIMER_EVENT> m_timerQueue;
	};
}
using network = wod_server::CNetworkMgr;

