#include "pch.h"
#include "CObjectMgr.h"
#include "TCPSocket.h"
#include <algorithm>

namespace wod_server {
    namespace
    {
    using namespace wod::peer;
    constexpr uint16_t NoSlot = UINT16_MAX;
    constexpr uint64_t MaxLeaseMs = 60000;
    }
	std::unique_ptr<CObjectMgr> CObjectMgr::m_instance;

	bool CObjectMgr::Initialize()
	{
		try {
			m_idInfo.fill(-1);
			for (int i = 0; i < MAX_CLIENT; ++i) {
				m_clientIDQueue.push(i);
			}

			for (int i = 0; i < MAX_MATCH; ++i)
                ResetNpcs(i);

			return true;
		}
		catch (const std::exception& ex) {
			LogPrinter::PrintMsg("Err(CObjectMgr Initialize), " + std::string(ex.what()));
			return false;
		}
	}

    void CObjectMgr::ResetNpcs(int _match)
    {
        const auto create = [&]<typename Npc>(int _index) {
            auto npc = std::make_shared<Npc>();
            npc->SetMatchNum(_match);
            npc->SetID(NPC_ID + _index);
            m_npcs[_match][_index] = std::move(npc);
        };
        for (int i = 0; i < MAX_MINION; ++i)
            create.operator()<CMinion>(i);

        create.operator()<CUniqueRed>(MAX_MINION);
        create.operator()<CRareGreen>(MAX_MINION + 1);
        create.operator()<CRareGolem>(MAX_MINION + 2);
        create.operator()<CNormalBear>(MAX_MINION + 3);
        create.operator()<CNormalMinotaur>(MAX_MINION + 4);
        create.operator()<CNormalChest>(MAX_MINION + 5);
        create.operator()<CNormalBeholder>(MAX_MINION + 6);
        create.operator()<CNormalChest>(MAX_MINION + 7);
        create.operator()<CNormalBeholder>(MAX_MINION + 8);
    }

	bool CObjectMgr::Release()
	{
        for (auto& client : m_clients)
            client.store(nullptr);

        for(auto& match : m_npcs) for(auto& npc : match) npc.reset();
        m_clientnames.clear(); return true;
	}

	void CObjectMgr::DisconnectClient(int _key)
	{
		std::shared_lock lock(m_infolock[_key]);
		const int client = m_idInfo[_key];
		if (client >= 0)
			GetClient(client)->Disconnect();
	}

	bool CObjectMgr::InitializeClient(const SOCKET& _socket, int _socketID)
	{
		int clientID = -1;
		if (!m_clientIDQueue.try_pop(clientID)) {
			return false;
		}
        const auto client = std::make_shared<CClient>();
        const auto session = client->GetPacketSender()->GetSession();
        session->SetSocket(_socket);
        session->SetSocketID(_socketID);
        client->Initialize();
        client->SetID(clientID);
        m_clients[clientID].store(client);
        {
            std::unique_lock lock(m_infolock[_socketID]);
            m_idInfo[_socketID] = clientID;
        }
        client->GetPacketSender()->SendRTTPacket();
        session->Recv();

		return true;
	}

    RosterAck CObjectMgr::RegisterRoster(uint16_t _lobby, const PublicEndpoint& _returnTo, const Roster& _roster, const std::array<Origin, 4>* _origins)
    {
        std::unique_lock lock(m_namelock);
        const auto now = GetTickCount64();
        const auto utc = wod::core::PeerUtcMilliseconds();
        const RosterAck rejected{_roster.id, RosterStatus::Rejected, NoSlot};
        const bool validSlots = _roster.slots == 15 || (!m_requireAdmissionTickets && (_roster.slots == 1 || _roster.slots == 8));
        if (!_roster.id || _roster.admitUntil <= _roster.registerUntil ||
            _roster.admitUntil - _roster.registerUntil > MaxLeaseMs || !validSlots)
            return rejected;

        const auto previous = m_rosterResults.find(_roster.id);
        if (previous != m_rosterResults.end())
        {
            if (previous->second.m_lobby != _lobby)
                return rejected;

            const auto& ack = previous->second.m_ack;
            if (ack.status == RosterStatus::Registered &&
                (std::memcmp(&m_reservations[ack.slot].m_roster, &_roster, sizeof(Roster)) != 0 || (_origins && m_reservations[ack.slot].m_origins != *_origins)))
                return rejected;

            return ack;
        }

        if (_roster.registerUntil <= utc || _roster.admitUntil - utc > MaxLeaseMs)
            return rejected;

        const auto registerDeadline = now + (_roster.registerUntil - utc);
        const auto admitDeadline = now + (_roster.admitUntil - utc);
        if (!m_acceptReservations)
            return {_roster.id, RosterStatus::Busy, NoSlot};

        for (size_t i = 0; i < _roster.players.size(); ++i)
        {
            if (!(_roster.slots & (1 << i)))
                continue;

            const auto& name = _roster.players[i].name;
            if (!ValidRosterName(name, _roster.slots) || m_clientnames.contains(name) || (m_requireAdmissionTickets && !_roster.players[i].ticket))
            {
                m_rosterResults.emplace(_roster.id, RosterResult{_lobby, rejected, registerDeadline});
                return rejected;
            }

            for (size_t j = 0; j < i; ++j)
            {
                if ((_roster.slots & (1 << j)) && std::strcmp(name, _roster.players[j].name) == 0)
                {
                    m_rosterResults.emplace(_roster.id, RosterResult{_lobby, rejected, registerDeadline});
                    return rejected;
                }
            }
        }

        const auto slot = std::ranges::find_if(m_reservations, [](const Reservation& _slot) {
            return !_slot.m_roster.id;
        });
        if (slot == m_reservations.end())
        {
            const RosterAck busy{_roster.id, RosterStatus::Busy, NoSlot};
            m_rosterResults.emplace(_roster.id, RosterResult{_lobby, busy, registerDeadline});

            return busy;
        }

        const auto index = static_cast<uint16_t>(slot - m_reservations.begin());
        const RosterAck ack{_roster.id, RosterStatus::Registered, index};
        const auto generation = CMatchMgr::GetInstance()->GetMatch(index).BeginGeneration();
        try
        {
            for (size_t i = 0; i < _roster.players.size(); ++i)
            {
                if (_roster.slots & (1 << i))
                {
                    const auto& player = _roster.players[i];
                    m_clientnames.emplace(player.name, UserDataFromLobby{static_cast<int>(i), index, player.model, generation, player.ticket});
                }
            }

            m_rosterResults.emplace(_roster.id, RosterResult{_lobby, ack, admitDeadline});
        }
        catch (...)
        {
            for (size_t i = 0; i < _roster.players.size(); ++i)
            {
                if (_roster.slots & (1 << i))
                    m_clientnames.erase(_roster.players[i].name);
            }

            throw;
        }

        slot->m_roster = _roster;
        slot->m_admitDeadline = admitDeadline;
        slot->m_lobby = _origins ? _origins->front().lobby : _lobby;
        slot->m_returnTo.fill(_returnTo);
        if (_origins)
        {
            slot->m_origins = *_origins;
            for (size_t i = 0; i < slot->m_origins.size(); ++i)
                slot->m_returnTo[i] = slot->m_origins[i].endpoint;
        }


        return ack;
    }

    std::vector<GameRoster> CObjectMgr::ActiveRosters() const
    {
        std::shared_lock lock(m_namelock);
        std::vector<GameRoster> active;
        for (size_t i = 0; i < m_reservations.size(); ++i)
        {
            const auto& slot = m_reservations[i];
            if (slot.m_roster.id && slot.m_origins.front().request)
                active.push_back({{slot.m_roster, slot.m_origins}, static_cast<uint16_t>(i), static_cast<uint8_t>(slot.m_committed)});
        }

        return active;
    }

    std::optional<uint16_t> CObjectMgr::CommitRoster(const Id& _id)
    {
        std::unique_lock lock(m_namelock);
        const auto found = m_rosterResults.find(_id);
        if (found == m_rosterResults.end() || found->second.m_lobby != 0 || found->second.m_ack.status != RosterStatus::Registered)
            return {};

        const auto index = found->second.m_ack.slot;
        auto& slot = m_reservations[index];
        if (slot.m_closing || slot.m_roster.id != _id || (!slot.m_committed && GetTickCount64() >= slot.m_admitDeadline))
            return {};

        slot.m_committed = true;

        return index;
    }

    void CObjectMgr::FreeReservation(Reservation& _slot)
    {
        if (_slot.m_origins.front().request)
            m_pendingClosures.insert(_slot.m_roster.id);

        _slot = {};
    }

    std::vector<Id> CObjectMgr::PendingClosures() const
    {
        std::shared_lock lock(m_namelock);

        return {m_pendingClosures.begin(), m_pendingClosures.end()};
    }

    void CObjectMgr::AckClosure(const Id& _id)
    {
        std::unique_lock lock(m_namelock);
        m_pendingClosures.erase(_id);
    }

    bool CObjectMgr::HasRoster(const Id& _id) const
    {
        std::shared_lock lock(m_namelock);

        return std::ranges::any_of(m_reservations, [&](const auto& _slot) { return _slot.m_roster.id == _id && _slot.m_origins.front().request; });
    }

    void CObjectMgr::RemoveRosterNames(const Reservation& _slot)
    {
        for (size_t i = 0; i < _slot.m_roster.players.size(); ++i)
        {
            if (_slot.m_roster.slots & (1 << i))
            {
                const auto entry = m_clientnames.find(_slot.m_roster.players[i].name);
                if (entry != m_clientnames.end() && &m_reservations[entry->second.m_matchNum] == &_slot)
                    m_clientnames.erase(entry);
            }
        }
    }

    RosterAck CObjectMgr::CancelRoster(uint16_t _lobby, const Cancel& _cancel)
    {
        const auto now = GetTickCount64();
        const auto utc = wod::core::PeerUtcMilliseconds();
        const RosterAck rejected{_cancel.id, RosterStatus::Rejected, NoSlot};
        if (!_cancel.id || (_cancel.registerUntil > utc && _cancel.registerUntil - utc > MaxLeaseMs))
            return rejected;

        std::unique_lock lock(m_namelock);
        const RosterAck cancelled{_cancel.id, RosterStatus::Cancelled, NoSlot};
        const auto found = m_rosterResults.find(_cancel.id);
        if (found == m_rosterResults.end())
        {
            if (_cancel.registerUntil > utc)
                m_rosterResults.emplace(_cancel.id, RosterResult{_lobby, cancelled, now + (_cancel.registerUntil - utc)});

            return cancelled;
        }

        auto& result = found->second;
        if (result.m_lobby != _lobby)
            return rejected;

        if (result.m_ack.status == RosterStatus::Registered)
        {
            auto& slot = m_reservations[result.m_ack.slot];
            if (slot.m_admitted || slot.m_committed)
                return {_cancel.id, RosterStatus::Admitted, result.m_ack.slot};

            RemoveRosterNames(slot);
            FreeReservation(slot);
        }

        result.m_ack = cancelled;

        return cancelled;
    }

    UserDataFromLobby CObjectMgr::Admit(const std::string& _name, int _client, const UserDataFromLobby& _expected, const wod::peer::Id& _ticket)
    {
        std::unique_lock lock(m_namelock);
        const auto found = m_clientnames.find(_name);
        if (found == m_clientnames.end())
            return {};

        const auto data = found->second;
        if (data.m_matchNum != _expected.m_matchNum || data.m_generation != _expected.m_generation)
            return {};

        if ((m_requireAdmissionTickets || data.m_ticket || _ticket) && (!_ticket || _ticket != data.m_ticket))
            return {};

        auto& slot = m_reservations[data.m_matchNum];
        const auto bit = static_cast<uint8_t>(1 << data.m_id);
        if (!slot.m_roster.id || slot.m_closing || (slot.m_origins.front().request && !slot.m_committed) || GetTickCount64() >= slot.m_admitDeadline || (slot.m_admitted & bit))
            return {};

        slot.m_admitted |= bit;
        if (slot.m_origins[data.m_id].request)
            LogPrinter::PrintMsg("Match admission id=" + wod::core::PeerIdText(slot.m_roster.id) + " slot=" + std::to_string(data.m_matchNum) + " seat=" + std::to_string(data.m_id) + " name=" + _name);

        slot.m_clients[data.m_id] = _client;

        return data;
    }

    bool CObjectMgr::CompleteAdmission(int _match, int _slot)
    {
        std::unique_lock lock(m_namelock);
        auto& reservation = m_reservations[_match];
        if (!reservation.m_roster.id || reservation.m_closing || GetTickCount64() >= reservation.m_admitDeadline)
            return false;

        reservation.m_confirmed |= static_cast<uint8_t>(1 << _slot);

        return reservation.m_confirmed == 15;
    }

    bool CObjectMgr::CanRunSoloTest(int _match, int _client) const
    {
        if (_match < 0 || _match >= MAX_MATCH)
            return false;

        std::shared_lock lock(m_namelock);
        const auto& slot = m_reservations[_match];

        return slot.m_roster.id && !slot.m_closing && (slot.m_roster.slots == 1 || slot.m_roster.slots == 8) &&
            slot.m_confirmed == slot.m_roster.slots && std::ranges::find(slot.m_clients, _client) != slot.m_clients.end();
    }

    void CObjectMgr::BeginClose(Reservation& _slot, uint64_t _forceCloseAt)
    {
        _slot.m_closing = true;
        _slot.m_forceCloseAt = _forceCloseAt;
        RemoveRosterNames(_slot);
        const auto result = m_rosterResults.find(_slot.m_roster.id);
        if (result != m_rosterResults.end())
            result->second.m_ack = {_slot.m_roster.id, RosterStatus::Cancelled, NoSlot};
    }

    MatchPresence CObjectMgr::Presence(int _match) const
    {
        std::shared_lock lock(m_namelock);
        const auto& slot = m_reservations[_match];

        return {slot.m_roster.slots, slot.m_admitted, slot.m_disconnected, slot.m_clients, slot.m_returnTo,
            slot.m_confirmed == slot.m_roster.slots, slot.m_closing};
    }

    uint16_t CObjectMgr::FreeMatchSlots() const
    {
        std::shared_lock lock(m_namelock);

        return static_cast<uint16_t>(std::ranges::count_if(m_reservations, [](const Reservation& _slot) { return !_slot.m_roster.id; }));
    }

    void CObjectMgr::StopReservations()
    {
        std::unique_lock lock(m_namelock);
        m_acceptReservations = false;
    }

    void CObjectMgr::BeginMatchClose(int _match, uint64_t _forceCloseAt)
    {
        std::unique_lock lock(m_namelock);
        auto& slot = m_reservations[_match];
        if (slot.m_roster.id && !slot.m_closing)
            BeginClose(slot, _forceCloseAt);
    }

    void CObjectMgr::ReleaseMatch(int _match)
    {
        std::unique_lock lock(m_namelock);
        auto& slot = m_reservations[_match];
        if (!slot.m_closing || slot.m_disconnected != slot.m_admitted)
            return;

        for (const auto client : slot.m_clients)
        {
            if (client >= 0)
                ReleaseClient(client);
        }

        FreeReservation(slot);
    }

    void CObjectMgr::ReleaseClient(int _id)
    {
        m_clients[_id].store(nullptr);
        m_clientIDQueue.push(_id);
    }

    void CObjectMgr::ExpireRosters()
    {
        std::vector<std::pair<std::shared_ptr<CClient>, uint64_t>> disconnect;
        {
            std::unique_lock lock(m_namelock);
            const auto now = GetTickCount64();
            for (auto& slot : m_reservations)
            {
                if (!slot.m_roster.id)
                    continue;

                if (!slot.m_closing && slot.m_confirmed != slot.m_roster.slots && now >= slot.m_admitDeadline)
                {
                    BeginClose(slot, now);
                    if (!slot.m_admitted)
                        FreeReservation(slot);
                }

                if (!slot.m_closing || slot.m_disconnectRequested || now < slot.m_forceCloseAt)
                    continue;

                slot.m_disconnectRequested = true;
                for (size_t i = 0; i < slot.m_clients.size(); ++i)
                {
                    const auto clientId = slot.m_clients[i];
                    if (clientId >= 0 && !(slot.m_disconnected & (1 << i)))
                    {
                        const auto client = GetClient(clientId);
                        disconnect.emplace_back(client, client->GetPacketSender()->GetSession()->Generation());
                    }
                }
            }

            std::erase_if(m_rosterResults, [now](const auto& _entry) {
                // Keep active results so a late cancel cannot report a false success.
                return _entry.second.m_ack.status != RosterStatus::Registered && _entry.second.m_forgetAt <= now;
            });
        }
        for (const auto& [client, generation] : disconnect)
        {
            const auto session = client->GetPacketSender()->GetSession();
            session->WithGeneration(generation, [&] {
                network::GetInstance()->AbortClientConnection(*client);
            });
        }
    }

    std::optional<Reward> CObjectMgr::MatchReward(int _match, short _base, bool _heroWon) const
    {
        std::shared_lock lock(m_namelock);
        const auto& slot = m_reservations[_match];
        if (!slot.m_roster.id || slot.m_roster.slots != 15)
            return std::nullopt;

        Reward reward{slot.m_roster.id, slot.m_lobby, std::time(nullptr), slot.m_roster.slots, {}};
        for (size_t i = 0; i < reward.players.size(); ++i)
        {
            auto& player = reward.players[i];
            std::memcpy(player.name, slot.m_roster.players[i].name, NAME_SIZE);
            const bool won = i == 3 ? !_heroWon : _heroWon;
            player.token = static_cast<int16_t>(_base + (won ? 10 : 0));
        }

        return reward;
    }

    DisconnectedClient CObjectMgr::RemoveClientFromServer(int _socketID)
    {
        int id;
        {
            std::unique_lock lock(m_infolock[_socketID]);
            id = std::exchange(m_idInfo[_socketID], -1);
        }
        if (id < 0)
            return {};

        const auto client = GetClient(id);
        client->GetPacketSender()->GetSession()->SetSocket(INVALID_SOCKET);
        std::unique_lock lock(m_namelock);
        const int match = client->GetMatchNum();
        const auto entry = m_clientnames.find(client->GetName());
        if (entry != m_clientnames.end() && entry->second.m_matchNum == match)
            m_clientnames.erase(entry);

        const int position = client->GetMatchId();
        if (match >= 0 && match < MAX_MATCH && position >= 0 && position < MAX_PLAYER)
        {
            auto& slot = m_reservations[match];
            if (slot.m_roster.id && slot.m_clients[position] == id)
            {
                slot.m_disconnected |= static_cast<uint8_t>(1 << position);
                if (!slot.m_closing && slot.m_confirmed != slot.m_roster.slots)
                    BeginClose(slot, GetTickCount64());

                return {match, client->GetMatchGeneration()};
            }
        }

        ReleaseClient(id);

        return {};
    }

	UserDataFromLobby CObjectMgr::GetUserData(const std::string& _name) const
	{
        std::shared_lock lock(m_namelock);
        const auto entry = m_clientnames.find(_name);

		return entry == m_clientnames.end() ? UserDataFromLobby{} : entry->second;
	}

}
