#pragma once

#include <Protocol/Peer.h>
#include <algorithm>
#include <list>
#include <string>
#include <unordered_map>

namespace wod::matchmaking
{
inline std::string Account(const char* _name)
{
    std::string key(_name);
    for (char& ch : key)
    {
        if (ch >= 'A' && ch <= 'Z')
            ch += 'a' - 'A';
    }

    return key;
}

struct Entry
{
    peer::QueueRequest m_request{};
    peer::Origin m_origin{};
    uint64_t m_seen = 0;
    peer::Id m_match{};
    std::optional<std::list<Entry*>::iterator> m_position;
    uint64_t m_forget = 0;
    bool m_releasePending = false;
};

// Entries live in the service's request index through the retry window. Rehashing preserves their addresses.
class MatchQueue
{
  public:
    Entry* Owner(const std::string& _key) const
    {
        const auto owner = m_accounts.find(_key);

        return owner == m_accounts.end() ? nullptr : owner->second;
    }

    void Claim(Entry& _entry)
    {
        m_accounts[Account(_entry.m_request.name)] = &_entry;
    }

    void Unlink(Entry& _entry)
    {
        if (_entry.m_position)
        {
            m_waiting[_entry.m_request.role].erase(*_entry.m_position);
            _entry.m_position.reset();
        }
    }

    void Retire(Entry& _entry, uint64_t _now)
    {
        Unlink(_entry);
        const auto owner = m_accounts.find(Account(_entry.m_request.name));
        if (owner != m_accounts.end() && owner->second == &_entry)
            m_accounts.erase(owner);

        _entry.m_match = {};
        _entry.m_forget = _now + 60000;
    }

    void Enqueue(Entry& _entry, uint64_t _previousOrder)
    {
        auto& queue = m_waiting[_entry.m_request.role];
        auto position = queue.end();
        if (_previousOrder)
        {
            _entry.m_request.order = _previousOrder;
            m_order = (std::max)(m_order, _previousOrder);
            position = std::find_if(queue.begin(), queue.end(), [&](const auto* _other) { return _other->m_request.order > _previousOrder; });
        }
        else
        {
            _entry.m_request.order = ++m_order;
        }

        _entry.m_position = queue.insert(position, &_entry);
    }

    bool HasCandidates() const { return m_waiting[0].size() >= 3 && !m_waiting[1].empty(); }

    template<class Predicate>
    std::array<Entry*, 4> Select(Predicate _eligible) const
    {
        std::array<Entry*, 4> members{};
        for (size_t role = 0; role < 2; ++role)
        {
            size_t seat = role ? 3 : 0;
            for (auto* entry : m_waiting[role])
            {
                if (_eligible(*entry))
                {
                    members[seat++] = entry;
                    if (seat == (role ? 4 : 3))
                        break;
                }
            }
        }

        return members;
    }

  private:
    std::unordered_map<std::string, Entry*> m_accounts;
    std::array<std::list<Entry*>, 2> m_waiting;
    uint64_t m_order = 0;
};
}
