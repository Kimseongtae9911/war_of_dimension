#include "pch.h"
#include "CMatchMgr.h"
#include "CUserMgr.h"

namespace wod_server
{
std::unique_ptr<CMatchMgr> CMatchMgr::m_instance;

bool CMatchMgr::Initialize()
{
    Release();
    m_waitingBySocket.reserve(MAX_CLIENT);

    return true;
}

bool CMatchMgr::Release()
{
    m_waitingBySocket.clear();
    for (auto& queue : m_waiting)
        queue.clear();

    return true;
}

void CMatchMgr::Cancel(int _id)
{
    const auto indexed = m_waitingBySocket.find(_id);
    if (indexed == m_waitingBySocket.end())
        return;

    const auto& position = indexed->second;
    m_waiting[position.m_role].erase(position.m_entry);
    m_waitingBySocket.erase(indexed);
}

void CMatchMgr::RegisterToQueue(int _id, unsigned char _character)
{
    auto* client = CUserMgr::GetInstance()->GetClient(_id);
    const auto generation = client->GetPacketSender()->GetSession()->Generation();
    auto& queue = m_waiting[_character];
    const auto [indexed, inserted] = m_waitingBySocket.try_emplace(_id);
    auto& position = indexed->second;
    if (!inserted)
    {
        if (position.m_role == _character && position.m_entry->m_generation == generation)
            return;

        queue.splice(queue.end(), m_waiting[position.m_role], position.m_entry);
        position.m_entry->m_generation = generation;
        position.m_role = _character;
        return;
    }

    try
    {
        position = {_character, queue.emplace(queue.end(), Entry{_id, generation})};
    }
    catch (...)
    {
        m_waitingBySocket.erase(indexed);
        throw;
    }
}

bool CMatchMgr::SelectCandidates(Queue& _queue, std::span<int> _candidates)
{
    auto entry = _queue.begin();
    for (auto& candidate : _candidates)
    {
        while (entry != _queue.end())
        {
            auto* client = CUserMgr::GetInstance()->GetClient(entry->m_id);
            if (!client->IsDisconnected() && client->GetState() == CL_STATE::ST_MATCHING && client->GetPacketSender()->GetSession()->Generation() == entry->m_generation)
                break;

            const int id = entry->m_id;
            ++entry;
            Cancel(id);
        }

        if (entry == _queue.end())
            return false;

        candidate = entry->m_id;
        ++entry;
    }

    return true;
}

bool CMatchMgr::TryMakeMatch(std::array<int, 4>& _players)
{
    if (m_waiting[0].size() < 3 || m_waiting[1].empty())
        return false;

    std::array<int, 4> players;
    const std::span candidates{players};
    if (!SelectCandidates(m_waiting[0], candidates.first<3>()) || !SelectCandidates(m_waiting[1], candidates.last<1>()))
        return false;

    for (const int id : players)
        Cancel(id);

    _players = players;

    return true;
}
}
