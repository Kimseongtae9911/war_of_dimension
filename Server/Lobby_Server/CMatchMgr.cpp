#include "pch.h"
#include "CMatchMgr.h"
#include "CUserMgr.h"
#include "CNetworkMgr.h"

namespace wod_server
{
using namespace wod::peer;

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
    m_relays.clear();
    m_commands.clear();
    m_pending.clear();
    m_releasedSockets.clear();
    m_bySocket.clear();
    m_matchPeer.reset();
    m_replaying = false;
    for (auto& queue : m_waiting)
        queue.clear();

    m_held.clear();
    m_games.clear();
    m_transfers.clear();
    m_retryAfter.clear();
    m_needsRetry = false;

    return true;
}

void CMatchMgr::Cancel(int _id)
{
    m_commands.erase(_id);
    m_releasedSockets.erase(_id);
    if (const auto it = m_bySocket.find(_id); it != m_bySocket.end())
    {
        auto& relay = m_relays.at(it->second);
        relay.m_socket = -1;
        relay.m_request.join = 0;
        ++relay.m_request.revision;
        if (relay.m_delivered)
        {
            m_pending.erase(it->second);
            m_relays.erase(it->second);
        }
        else
            SendRequest(relay);

        m_bySocket.erase(it);
    }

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
        position.m_entry->m_ticket = ++m_nextTicket;
        position.m_role = _character;
        return;
    }

    try
    {
        position = {_character, queue.emplace(queue.end(), Entry{_id, generation, ++m_nextTicket})};
    }
    catch (...)
    {
        m_waitingBySocket.erase(indexed);
        throw;
    }
}

bool CMatchMgr::SelectCandidates(Queue& _queue, std::span<Entry> _candidates)
{
    auto entry = _queue.begin();
    for (auto& candidate : _candidates)
    {
        while (entry != _queue.end())
        {
            if (m_held.contains(entry->m_id))
            {
                ++entry;
                continue;
            }

            const auto* client = CUserMgr::GetInstance()->GetClient(entry->m_id);
            if (!client->IsDisconnected() && client->GetState() == CL_STATE::ST_MATCHING && client->GetPacketSender()->GetSession()->Generation() == entry->m_generation)
                break;

            const int id = entry->m_id;
            ++entry;
            Cancel(id);
        }

        if (entry == _queue.end())
            return false;

        candidate = *entry;
        ++entry;
    }

    return true;
}

const wod::core::PeerConnection* CMatchMgr::SelectGame() const
{
    const auto now = GetTickCount64();
    for (const auto& [id, peer] : m_games)
    {
        const auto retry = m_retryAfter.find(id);
        if (peer.m_status.state == wod::peer::ServiceState::Ready && peer.m_status.freeSlots &&
            !m_transfers.contains(id) && (retry == m_retryAfter.end() || retry->second <= now))
            return &peer.m_connection;
    }

    return nullptr;
}

void CMatchMgr::TryMakeMatch()
{
    if (!network::GetInstance()->LegacyMatch() || !network::GetInstance()->AcceptsNewMatches())
        return;

    while (m_waiting[0].size() >= 3 && !m_waiting[1].empty())
    {
        const auto* peer = SelectGame();
        if (!peer)
            return;

        std::array<Entry, 4> players{};
        const std::span candidates{players};
        if (!SelectCandidates(m_waiting[0], candidates.first<3>()) || !SelectCandidates(m_waiting[1], candidates.last<1>()) || !StartTransfer(*peer, players, 15))
            return;
    }
}

void CMatchMgr::TestHandoff(CClient* _client, int _slot)
{
    if (!network::GetInstance()->LegacyMatch() || !network::GetInstance()->AcceptsNewMatches() || network::GetInstance()->RequiresAdmissionTickets())
        return;

    const auto* peer = SelectGame();
    const int socket = _client->GetSocketID();
    if (!peer || m_held.contains(socket))
        return;

    std::array<Entry, 4> players{};
    players[_slot] = {socket, _client->GetPacketSender()->GetSession()->Generation(), 0};
    if (StartTransfer(*peer, players, static_cast<uint8_t>(1 << _slot)))
        Cancel(socket);
}

bool CMatchMgr::StartTransfer(const wod::core::PeerConnection& _peer, const std::array<Entry, 4>& _players, uint8_t _slots)
{
    const auto now = GetTickCount64();
    const auto utc = wod::core::PeerUtcMilliseconds();
    Transfer transfer{_peer, {wod::core::NewPeerId(), utc + 8000, utc + 30000, _slots, {}}, _players, now + 8000, now + 30000};
    for (size_t i = 0; i < _players.size(); ++i)
    {
        if (!(_slots & (1 << i)))
            continue;

        const auto* client = CUserMgr::GetInstance()->GetClient(_players[i].m_id);
        auto& player = transfer.m_roster.players[i];
        memcpy_s(player.name, NAME_SIZE, client->GetName(), NAME_SIZE);
        if (!ValidRosterName(player.name, _slots))
            return false;

        player.model = client->GetModelCustomize();
        if (network::GetInstance()->RequiresAdmissionTickets())
            player.ticket = wod::core::NewPeerId();
    }

    auto& pending = m_transfers.emplace(_peer.m_instance, std::move(transfer)).first->second;
    for (size_t i = 0; i < _players.size(); ++i)
    {
        if (_slots & (1 << i))
            m_held.insert(_players[i].m_id);
    }

    m_needsRetry = true;
    SendTransfer(pending);

    return true;
}

bool CMatchMgr::IsCurrent(const Transfer& _transfer) const
{
    for (size_t i = 0; i < _transfer.m_players.size(); ++i)
    {
        if (!(_transfer.m_roster.slots & (1 << i)))
            continue;

        const auto& player = _transfer.m_players[i];
        const auto* client = CUserMgr::GetInstance()->GetClient(player.m_id);
        if (client->IsDisconnected() || client->GetState() == CL_STATE::ST_INGAME ||
            client->GetPacketSender()->GetSession()->Generation() != player.m_generation ||
            std::strcmp(client->GetName(), _transfer.m_roster.players[i].name) != 0)
            return false;

        if (player.m_ticket)
        {
            const auto queued = m_waitingBySocket.find(player.m_id);
            if (client->GetState() != CL_STATE::ST_MATCHING ||
                queued == m_waitingBySocket.end() || queued->second.m_entry->m_ticket != player.m_ticket)
                return false;
        }
    }

    return true;
}

void CMatchMgr::SendTransfer(Transfer& _transfer)
{
    const auto now = GetTickCount64();
    const auto& roster = _transfer.m_roster;
    _transfer.m_cancel |= now >= _transfer.m_registerDeadline || !IsCurrent(_transfer);
    const auto game = m_games.find(_transfer.m_peer.m_instance);
    if (game == m_games.end() || now < _transfer.m_nextSend)
        return;

    _transfer.m_peer = game->second.m_connection;
    _transfer.m_nextSend = now + 400;
    auto frame = _transfer.m_cancel ? Encode(wod::peer::Cancel{roster.id, roster.registerUntil}) : Encode(roster);
    network::GetInstance()->SendPeer(_transfer.m_peer, std::move(frame));
}

void CMatchMgr::ReleaseTransfer(uint16_t _instance)
{
    const auto& transfer = m_transfers.at(_instance);
    for (size_t i = 0; i < transfer.m_players.size(); ++i)
    {
        if (transfer.m_roster.slots & (1 << i))
            m_held.erase(transfer.m_players[i].m_id);
    }

    m_transfers.erase(_instance);
}

void CMatchMgr::PeerState(const wod::core::PeerConnection& _peer, const std::optional<wod::peer::Status>& _status)
{
    const auto previous = m_games.find(_peer.m_instance);
    if (!_status)
    {
        if (previous != m_games.end() && previous->second.m_connection == _peer)
        {
            m_games.erase(previous);
            LogPrinter::PrintMsg("Peer down game=" + std::to_string(_peer.m_instance));
        }

        return;
    }

    const auto ready = _status->state == wod::peer::ServiceState::Ready;
    const auto newLink = previous == m_games.end() || previous->second.m_connection != _peer;
    if (ready && (newLink || previous->second.m_status.state != wod::peer::ServiceState::Ready))
        LogPrinter::PrintMsg("Peer ready game=" + std::to_string(_peer.m_instance));

    if (!ready && (newLink || previous->second.m_status.state != _status->state))
        LogPrinter::PrintMsg(std::string(_status->state == wod::peer::ServiceState::Draining ? "Peer draining game=" : "Peer not ready game=") +
            std::to_string(_peer.m_instance));

    m_games.insert_or_assign(_peer.m_instance, GamePeer{_peer, *_status});
    if (newLink)
    {
        m_retryAfter.erase(_peer.m_instance);
        if (auto transfer = m_transfers.find(_peer.m_instance); transfer != m_transfers.end())
        {
            if (transfer->second.m_peer.m_boot != _peer.m_boot)
                ReleaseTransfer(_peer.m_instance);
            else
            {
                transfer->second.m_nextSend = 0;
                SendTransfer(transfer->second);
            }
        }
    }

    TryMakeMatch();
}

void CMatchMgr::PeerAck(const wod::core::PeerConnection& _peer, const RosterAck& _ack)
{
    const auto found = m_transfers.find(_peer.m_instance);
    if (found == m_transfers.end())
        return;

    auto& transfer = found->second;
    const auto game = m_games.find(_peer.m_instance);
    if (game == m_games.end() || game->second.m_connection != _peer || transfer.m_peer != _peer || transfer.m_roster.id != _ack.id)
        return;

    if (_ack.status == RosterStatus::Admitted)
    {
        transfer.m_admitted = true;
        return;
    }

    if (_ack.status == RosterStatus::Registered)
    {
        if (transfer.m_cancel || GetTickCount64() >= transfer.m_registerDeadline || !IsCurrent(transfer))
        {
            transfer.m_cancel = true;
            transfer.m_nextSend = 0;
            SendTransfer(transfer);
            return;
        }

        for (size_t i = 0; i < transfer.m_players.size(); ++i)
        {
            if (!(transfer.m_roster.slots & (1 << i)))
                continue;

            const int socket = transfer.m_players[i].m_id;
            auto* client = CUserMgr::GetInstance()->GetClient(socket);
            Cancel(socket);
            client->SetState(CL_STATE::ST_INGAME);
            CUserMgr::GetInstance()->QueueVisibilityUpdate(client);
            if (transfer.m_roster.slots == 15)
                client->GetPacketSender()->SendMatchPacket(static_cast<int>(i), game->second.m_status.endpoint, transfer.m_roster.players[i].ticket);
            else
                client->GetPacketSender()->SendServerChangePacket(static_cast<int>(i), game->second.m_status.endpoint);
        }
    }
    else if (_ack.status == RosterStatus::Busy || _ack.status == RosterStatus::Rejected)
        m_retryAfter[_peer.m_instance] = GetTickCount64() + 1000;

    ReleaseTransfer(_peer.m_instance);
    TryMakeMatch();
}

CClient* CMatchMgr::CurrentClient(const Relay& _relay) const
{
    if (_relay.m_socket < 0)
        return nullptr;

    auto* client = CUserMgr::GetInstance()->GetClient(_relay.m_socket);
    if (client->IsDisconnected() || client->GetPacketSender()->GetSession()->Generation() != _relay.m_request.generation || std::strncmp(client->GetName(), _relay.m_request.name, NAME_SIZE) != 0)
        return nullptr;

    return client;
}

void CMatchMgr::SendRequest(Relay& _relay)
{
    m_pending.insert(_relay.m_request.request);
    m_needsRetry = true;
    _relay.m_nextSend = GetTickCount64() + 400;
    if (m_matchPeer)
        network::GetInstance()->SendPeer(*m_matchPeer, Encode(_relay.m_request));
}

void CMatchMgr::RelayRequest(CClient* _client, unsigned char _role, bool _join, bool _reply)
{
    const int socket = _client->GetSocketID();
    auto existing = m_bySocket.find(socket);
    if (existing == m_bySocket.end())
    {
        // An unsolicited release also completes a cancel already in transit from this client.
        if (m_releasedSockets.erase(socket) && !_join)
            return;

        if (!_join || !m_matchPeer || !network::GetInstance()->AcceptsNewMatches() || _role > 1 || _client->GetName()[0] == '\0')
        {
            if (_reply)
                _client->GetPacketSender()->SendMatchQueuePacket(false);

            return;
        }

        existing = m_bySocket.emplace(socket, wod::core::NewPeerId()).first;
        auto& relay = m_relays[existing->second];
        relay.m_socket = socket;
        relay.m_request.request = existing->second;
        relay.m_request.generation = _client->GetPacketSender()->GetSession()->Generation();
        relay.m_request.model = _client->GetModelCustomize();
        std::memcpy(relay.m_request.name, _client->GetName(), NAME_SIZE);
    }

    auto& relay = m_relays.at(existing->second);
    if (relay.m_delivered)
        return;

    if (m_pending.contains(existing->second))
    {
        auto& commands = m_commands[socket];
        if (commands.size() >= 256)
        {
            _client->GetPacketSender()->GetSession()->Disconnect();
            return;
        }

        commands.push_back({_role, _join, _reply});
        return;
    }

    relay.m_reply = _reply;
    relay.m_notifyRelease = _reply;
    ++relay.m_request.revision;
    relay.m_request.join = _join;
    if (_join)
        relay.m_request.role = _role;

    SendRequest(relay);
}

void CMatchMgr::QueueReply(const wod::core::PeerConnection& _peer, const QueueResult& _result)
{
    auto it = m_relays.find(_result.request);
    if (m_matchPeer != _peer || it == m_relays.end() || it->second.m_request.revision != _result.revision)
        return;

    auto& relay = it->second;
    if (relay.m_delivered)
        return;

    const bool pending = m_pending.erase(_result.request) != 0;
    if (_result.waiting && !pending)
        return;

    relay.m_request.order = _result.order;
    auto* client = CurrentClient(relay);
    const bool reply = std::exchange(relay.m_reply, false);
    if (client)
    {
        client->SetState(_result.waiting ? CL_STATE::ST_MATCHING : CL_STATE::ST_LOBBY);
        const bool released = !_result.waiting && !reply && relay.m_notifyRelease;
        if (released)
            m_releasedSockets.insert(relay.m_socket);

        if (reply || released)
            client->GetPacketSender()->SendMatchQueuePacket(_result.waiting != 0);
    }

    if (!_result.waiting)
    {
        if (relay.m_socket >= 0)
            m_bySocket.erase(relay.m_socket);

        m_relays.erase(it);
    }

    if (client)
        DrainRequests(client);
}

void CMatchMgr::DrainRequests(CClient* _client)
{
    const int socket = _client->GetSocketID();
    const auto it = m_commands.find(socket);
    if (it == m_commands.end())
        return;

    auto& commands = it->second;
    while (!commands.empty())
    {
        const auto relay = m_bySocket.find(socket);
        if (relay != m_bySocket.end() && m_pending.contains(relay->second))
            break;

        const auto command = commands.front();
        commands.pop_front();
        RelayRequest(_client, command.m_role, command.m_join, command.m_reply);
    }

    if (commands.empty())
        m_commands.erase(it);
}

void CMatchMgr::Assigned(const wod::core::PeerConnection& _peer, const Assignment& _assignment)
{
    auto it = m_relays.find(_assignment.request);
    if (m_matchPeer != _peer || it == m_relays.end())
        return;

    auto& relay = it->second;
    auto* client = CurrentClient(relay);
    if (!client || (relay.m_delivered && relay.m_delivered != _assignment.match))
        return;

    if (!relay.m_delivered)
    {
        relay.m_delivered = _assignment.match;
        m_commands.erase(relay.m_socket);
        m_pending.erase(_assignment.request);
        client->SetState(CL_STATE::ST_INGAME);
        CUserMgr::GetInstance()->QueueVisibilityUpdate(client);
        client->GetPacketSender()->SendMatchPacket(_assignment.seat, _assignment.game, _assignment.ticket);
    }

    network::GetInstance()->SendPeer(_peer, Encode(AssignmentAck{_assignment.request, _assignment.match}));
}

void CMatchMgr::MatcherState(const wod::core::PeerConnection& _peer, const std::optional<Status>& _status)
{
    if (!_status || _status->state != ServiceState::Ready)
    {
        if (m_matchPeer == _peer)
            m_matchPeer.reset();

        return;
    }

    if (m_matchPeer)
        return;

    m_replaying = true;
    m_matchPeer = _peer;
    LogPrinter::PrintMsg("Peer ready match=" + std::to_string(_peer.m_instance));
    for (auto& [id, relay] : m_relays)
    {
        if (!relay.m_delivered)
            SendRequest(relay);
    }

    FinishReplay();
    if (m_replaying)
        m_needsRetry = true;
}

void CMatchMgr::FinishReplay()
{
    if (m_matchPeer && m_replaying && m_pending.empty())
    {
        if (network::GetInstance()->SendPeer(*m_matchPeer, Encode(LobbySynced{})))
            m_replaying = false;
    }
}

void CMatchMgr::RetryTransfers()
{
    const auto now = GetTickCount64();
    for (auto entry = m_transfers.begin(); entry != m_transfers.end();)
    {
        auto current = entry++;
        auto& transfer = current->second;
        if (!transfer.m_admitted && now >= transfer.m_admitDeadline)
            ReleaseTransfer(current->first);
        else
            SendTransfer(transfer);
    }

    std::erase_if(m_retryAfter, [now](const auto& _entry) { return _entry.second <= now; });
    TryMakeMatch();
    for (const auto& id : m_pending)
    {
        auto& relay = m_relays.at(id);
        if (relay.m_nextSend <= now && m_matchPeer)
            SendRequest(relay);
    }

    FinishReplay();
    m_needsRetry = !m_transfers.empty() || !m_retryAfter.empty() || (m_matchPeer && (!m_pending.empty() || m_replaying));
}
}
