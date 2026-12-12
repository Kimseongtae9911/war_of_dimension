#pragma once

#include "CDataBaseThread.h"
#include "CP2PNetwork.h"
#include <ServerCore/DeadlineWait.h>
#include <ServerCore/PeerManager.h>
#include <ServerCore/PeerRewards.h>
#include <condition_variable>
#include <map>

namespace wod_server
{
class TCPSocket;
class Session;
class CMoveObject;
class CGameObject;
class CClient;

struct TIMER_EVENT
{
    std::chrono::steady_clock::time_point m_wakeUpTime;
    std::function<void()> m_dispatch;

    bool operator<(const TIMER_EVENT& _other) const
    {
        return m_wakeUpTime > _other.m_wakeUpTime;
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
    bool AcceptsNewMatches() const { return !m_draining && !m_stopping; }
    bool LegacyMatch() const { return m_legacyMatch; }
    bool RequiresAdmissionTickets() const { return m_requiresAdmissionTickets; }

    bool WorkerFailed() const
    {
        return m_workerFailed.load();
    }

    bool IsStopping() const
    {
        return m_stopping.load();
    }

    bool HighResolutionTimer() const { return m_timerReady.HighResolution(); }
    void TimerFunc();
    void DataBaseFunc();
    void PeerFunc();
    void PeerRewardFunc();

    const HANDLE& GetHandle() const;

    CDataBaseThread *GetDataBaseThread() const
    {
        return m_dataBaseThread;
    }

    CP2PNetwork *GetP2PNetwork() const
    {
        return m_p2pNetwork;
    }

    bool RegisterEvent(TIMER_EVENT _event);

    bool SendPeer(const wod::core::PeerConnection& _peer, std::vector<char> _frame)
    {
        return m_peers->Send(_peer, std::move(_frame));
    }

  private:
    //IOCP Func
    void Accept(int _id, int _bytes, OverlapEx *_over_ex);
    void Recv(int _id, int _bytes, OverlapEx *_over_ex);
    void Send(int _id, int _bytes, OverlapEx *_over_ex);
    void Disconnect(int _id, int _bytes, OverlapEx *_over_ex);

    bool PeerMessage(const wod::core::PeerConnection& _peer, wod::peer::Type _type, std::span<const char> _body);
    void PeerState(const wod::core::PeerConnection& _peer, const std::optional<wod::peer::Status>& _status);
    void PeerPulse();
    void SubmitPeerReward(const wod::core::PeerConnection& _peer, const wod::peer::Reward& _reward);

  private:
    std::atomic_bool m_stopping = false;
    std::atomic_bool m_draining = false;
    bool m_legacyMatch = false;
    bool m_requiresAdmissionTickets = false;
    std::atomic_bool m_workerFailed = false;
    std::shared_ptr<TCPSocket> m_handle = nullptr;
    std::unique_ptr<wod::core::PeerManager> m_peers;
    std::unique_ptr<wod::core::PeerRewardStore> m_localRewards;
    struct IncomingReward
    {
        wod::core::PeerConnection m_peer;
        wod::peer::Reward m_reward;
    };
    std::map<wod::peer::Id, IncomingReward> m_rewardWork;
    std::mutex m_rewardMutex;
    std::condition_variable m_rewardReady;
    std::atomic_bool m_peerPulseQueued = false;
    std::atomic<int> m_clientNum = 0;

    std::priority_queue<TIMER_EVENT> m_timerQueue;
    std::mutex m_timerMutex;
    wod::core::DeadlineWait m_timerReady;
    std::unordered_map<OP_TYPE, std::function<void(int, int, OverlapEx *)>> m_iocpfunc;

    CDataBaseThread *m_dataBaseThread = nullptr;
    CP2PNetwork *m_p2pNetwork = nullptr;
};
}

using network = wod_server::CNetworkMgr;
