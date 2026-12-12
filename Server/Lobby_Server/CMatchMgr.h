#pragma once

#include <list>
#include <set>
#include <map>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <ServerCore/PeerManager.h>

namespace wod_server
{
// 전역 조정 큐의 배타 구간에서만 접근한다.
class CMatchMgr : public TSingleton<CMatchMgr>
{
  public:
    bool Initialize() override;
    bool Release() override;
    void RegisterToQueue(int _id, unsigned char _character);
    void Cancel(int _id);
    void TryMakeMatch();
    void TestHandoff(CClient* _client, int _slot);
    void PeerState(const wod::core::PeerConnection& _peer, const std::optional<wod::peer::Status>& _status);
    void PeerAck(const wod::core::PeerConnection& _peer, const wod::peer::RosterAck& _ack);
    void RetryTransfers();
    void RelayRequest(CClient* _client, unsigned char _role, bool _join, bool _reply);
    void QueueReply(const wod::core::PeerConnection& _peer, const wod::peer::QueueResult& _result);
    void Assigned(const wod::core::PeerConnection& _peer, const wod::peer::Assignment& _assignment);
    void MatcherState(const wod::core::PeerConnection& _peer, const std::optional<wod::peer::Status>& _status);
    bool NeedsRetry() const { return m_needsRetry.load(); }

  private:
    struct Relay
    {
        wod::peer::QueueRequest m_request{};
        int m_socket = -1;
        bool m_reply = false;
        bool m_notifyRelease = false;
        wod::peer::Id m_delivered{};
        uint64_t m_nextSend = 0;
    };

    struct Command
    {
        unsigned char m_role;
        bool m_join;
        bool m_reply;
    };

    std::unordered_map<int, std::deque<Command>> m_commands;
    void DrainRequests(CClient* _client);
    void SendRequest(Relay& _relay);
    void FinishReplay();
    bool m_replaying = false;
    CClient* CurrentClient(const Relay& _relay) const;
    std::map<wod::peer::Id, Relay> m_relays;
    std::unordered_map<int, wod::peer::Id> m_bySocket;
    std::optional<wod::core::PeerConnection> m_matchPeer;
    std::set<wod::peer::Id> m_pending;
    std::unordered_set<int> m_releasedSockets;

    struct Entry
    {
        int m_id;
        uint64_t m_generation;
        uint64_t m_ticket;
    };

    using Queue = std::list<Entry>;

    struct QueuePosition
    {
        unsigned char m_role;
        Queue::iterator m_entry;
    };

    struct Transfer
    {
        wod::core::PeerConnection m_peer;
        wod::peer::Roster m_roster;
        std::array<Entry, 4> m_players;
        uint64_t m_registerDeadline;
        uint64_t m_admitDeadline;
        uint64_t m_nextSend = 0;
        bool m_cancel = false;
        bool m_admitted = false;
    };

    struct GamePeer
    {
        wod::core::PeerConnection m_connection;
        wod::peer::Status m_status;
    };

    bool SelectCandidates(Queue& _queue, std::span<Entry> _candidates);
    bool IsCurrent(const Transfer& _transfer) const;
    bool StartTransfer(const wod::core::PeerConnection& _peer, const std::array<Entry, 4>& _players, uint8_t _slots);
    void SendTransfer(Transfer& _transfer);
    void ReleaseTransfer(uint16_t _instance);
    const wod::core::PeerConnection* SelectGame() const;

    std::array<Queue, 2> m_waiting;
    std::unordered_map<int, QueuePosition> m_waitingBySocket;
    std::unordered_set<int> m_held;
    std::map<uint16_t, GamePeer> m_games;
    std::map<uint16_t, Transfer> m_transfers;
    std::map<uint16_t, uint64_t> m_retryAfter;
    uint64_t m_nextTicket = 0;
    std::atomic_bool m_needsRetry = false;
};
}

using match = wod_server::CMatchMgr;
