#pragma once

#include <list>
#include <span>
#include <unordered_map>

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
    bool TryMakeMatch(std::array<int, 4>& _players);

  private:
    struct Entry
    {
        int m_id;
        uint64_t m_generation;
    };

    using Queue = std::list<Entry>;

    struct QueuePosition
    {
        unsigned char m_role;
        Queue::iterator m_entry;
    };

    bool SelectCandidates(Queue& _queue, std::span<int> _candidates);

    std::array<Queue, 2> m_waiting;
    std::unordered_map<int, QueuePosition> m_waitingBySocket;
};
}

using match = wod_server::CMatchMgr;
