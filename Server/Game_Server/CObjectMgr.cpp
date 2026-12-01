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

			for (int i = 0; i < m_npcs.size(); ++i) {
				for (int j = 0; j < MAX_MINION; ++j) {
					m_npcs[i][j] = std::make_shared<CMinion>();
					m_npcs[i][j]->SetMatchNum(i);
					m_npcs[i][j]->SetID(NPC_ID + j);
				}
			}

			for (int i = 0; i < m_npcs.size(); ++i) {
				//Unique
				m_npcs[i][MAX_MINION] = std::make_shared<CUniqueRed>();
				m_npcs[i][MAX_MINION]->SetMatchNum(i);
				m_npcs[i][MAX_MINION]->SetID(NPC_ID + MAX_MINION);

				//Rare
				m_npcs[i][MAX_MINION + 1] = std::make_shared<CRareGreen>();
				m_npcs[i][MAX_MINION + 1]->SetMatchNum(i);
				m_npcs[i][MAX_MINION + 1]->SetID(NPC_ID + MAX_MINION + 1);

				m_npcs[i][MAX_MINION + 2] = std::make_shared<CRareGolem>();
				m_npcs[i][MAX_MINION + 2]->SetMatchNum(i);
				m_npcs[i][MAX_MINION + 2]->SetID(NPC_ID + MAX_MINION + 2);

				//Normal
				m_npcs[i][MAX_MINION + 3] = std::make_shared<CNormalBear>();
				m_npcs[i][MAX_MINION + 3]->SetMatchNum(i);
				m_npcs[i][MAX_MINION + 3]->SetID(NPC_ID + MAX_MINION + 3);

				m_npcs[i][MAX_MINION + 4] = std::make_shared<CNormalMinotaur>();
				m_npcs[i][MAX_MINION + 4]->SetMatchNum(i);
				m_npcs[i][MAX_MINION + 4]->SetID(NPC_ID + MAX_MINION + 4);

				m_npcs[i][MAX_MINION + 5] = std::make_shared<CNormalChest>();
				m_npcs[i][MAX_MINION + 5]->SetMatchNum(i);
				m_npcs[i][MAX_MINION + 5]->SetID(NPC_ID + MAX_MINION + 5);

				m_npcs[i][MAX_MINION + 6] = std::make_shared<CNormalBeholder>();
				m_npcs[i][MAX_MINION + 6]->SetMatchNum(i);
				m_npcs[i][MAX_MINION + 6]->SetID(NPC_ID + MAX_MINION + 6);

				m_npcs[i][MAX_MINION + 7] = std::make_shared<CNormalChest>();
				m_npcs[i][MAX_MINION + 7]->SetMatchNum(i);
				m_npcs[i][MAX_MINION + 7]->SetID(NPC_ID + MAX_MINION + 7);

				m_npcs[i][MAX_MINION + 8] = std::make_shared<CNormalBeholder>();
				m_npcs[i][MAX_MINION + 8]->SetMatchNum(i);
				m_npcs[i][MAX_MINION + 8]->SetID(NPC_ID + MAX_MINION + 8);
			}
			return true;
		}
		catch (const std::exception& ex) {
			LogPrinter::PrintMsg("Err(CObjectMgr Initialize), " + std::string(ex.what()));
			return false;
		}
	}

	bool CObjectMgr::Release()
	{
        m_clients.clear();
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
		m_clients[clientID]->GetPacketSender()->GetSession()->SetSocket(_socket);
		m_clients[clientID]->Initialize();
		m_clients[clientID]->SetID(clientID);

		m_infolock[_socketID].lock();
		m_idInfo[_socketID] = clientID;
		m_infolock[_socketID].unlock();
		m_clients[clientID]->GetPacketSender()->GetSession()->Recv();
		m_clients[clientID]->GetPacketSender()->SendRTTPacket();

		return true;
	}

    RosterAck CObjectMgr::RegisterRoster(uint16_t _lobby, const Roster& _roster)
    {
        std::unique_lock lock(m_namelock);
        const auto now = GetTickCount64();
        const RosterAck rejected{_roster.id, RosterStatus::Rejected, NoSlot};
        if (!_roster.id || _roster.admitUntil <= _roster.registerUntil ||
            (_roster.admitUntil > now && _roster.admitUntil - now > MaxLeaseMs) ||
            (_roster.slots != 15 && _roster.slots != 1 && _roster.slots != 8))
            return rejected;

        const auto previous = m_rosterResults.find(_roster.id);
        if (previous != m_rosterResults.end())
        {
            if (previous->second.m_lobby != _lobby)
                return rejected;

            const auto& ack = previous->second.m_ack;
            if (ack.status == RosterStatus::Registered &&
                std::memcmp(&m_reservations[ack.slot].m_roster, &_roster, sizeof(Roster)) != 0)
                return rejected;

            return ack;
        }

        if (_roster.registerUntil <= now)
            return rejected;

        for (size_t i = 0; i < _roster.players.size(); ++i)
        {
            if (!(_roster.slots & (1 << i)))
                continue;

            const auto& name = _roster.players[i].name;
            if (!ValidRosterName(name, _roster.slots) || m_clientnames.contains(name))
            {
                m_rosterResults.emplace(_roster.id, RosterResult{_lobby, rejected, _roster.registerUntil});
                return rejected;
            }

            for (size_t j = 0; j < i; ++j)
            {
                if ((_roster.slots & (1 << j)) && std::strcmp(name, _roster.players[j].name) == 0)
                {
                    m_rosterResults.emplace(_roster.id, RosterResult{_lobby, rejected, _roster.registerUntil});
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
            m_rosterResults.emplace(_roster.id, RosterResult{_lobby, busy, _roster.registerUntil});

            return busy;
        }

        const auto index = static_cast<uint16_t>(slot - m_reservations.begin());
        const RosterAck ack{_roster.id, RosterStatus::Registered, index};
        try
        {
            for (size_t i = 0; i < _roster.players.size(); ++i)
            {
                if (_roster.slots & (1 << i))
                {
                    const auto& player = _roster.players[i];
                    m_clientnames.emplace(player.name, UserDataFromLobby{static_cast<int>(i), index, player.model});
                }
            }

            m_rosterResults.emplace(_roster.id, RosterResult{_lobby, ack, _roster.admitUntil});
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

        *slot = Reservation{_roster, _lobby};

        return ack;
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
        const RosterAck rejected{_cancel.id, RosterStatus::Rejected, NoSlot};
        if (!_cancel.id || (_cancel.registerUntil > now && _cancel.registerUntil - now > MaxLeaseMs))
            return rejected;

        std::unique_lock lock(m_namelock);
        const RosterAck cancelled{_cancel.id, RosterStatus::Cancelled, NoSlot};
        const auto found = m_rosterResults.find(_cancel.id);
        if (found == m_rosterResults.end())
        {
            if (_cancel.registerUntil > now)
                m_rosterResults.emplace(_cancel.id, RosterResult{_lobby, cancelled, _cancel.registerUntil});

            return cancelled;
        }

        auto& result = found->second;
        if (result.m_lobby != _lobby)
            return rejected;

        if (result.m_ack.status == RosterStatus::Registered)
        {
            auto& slot = m_reservations[result.m_ack.slot];
            if (slot.m_admitted)
                return {_cancel.id, RosterStatus::Admitted, result.m_ack.slot};

            RemoveRosterNames(slot);
            slot = {};
        }

        result.m_ack = cancelled;

        return cancelled;
    }

    UserDataFromLobby CObjectMgr::Admit(const std::string& _name, int _client)
    {
        std::unique_lock lock(m_namelock);
        const auto found = m_clientnames.find(_name);
        if (found == m_clientnames.end())
            return {};

        const auto data = found->second;
        auto& slot = m_reservations[data.m_matchNum];
        const auto bit = static_cast<uint8_t>(1 << data.m_id);
        if (!slot.m_roster.id || slot.m_closingAdmission || GetTickCount64() >= slot.m_roster.admitUntil || (slot.m_admitted & bit))
            return {};

        slot.m_admitted |= bit;
        slot.m_clients[data.m_id] = _client;

        return data;
    }

    bool CObjectMgr::CompleteAdmission(int _match, int _slot)
    {
        std::unique_lock lock(m_namelock);
        auto& reservation = m_reservations[_match];
        if (!reservation.m_roster.id || reservation.m_closingAdmission || GetTickCount64() >= reservation.m_roster.admitUntil)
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

        return slot.m_roster.id && !slot.m_closingAdmission && (slot.m_roster.slots == 1 || slot.m_roster.slots == 8) &&
            slot.m_confirmed == slot.m_roster.slots && std::ranges::find(slot.m_clients, _client) != slot.m_clients.end();
    }

    void CObjectMgr::BeginAdmissionClose(Reservation& _slot)
    {
        _slot.m_closingAdmission = true;
        RemoveRosterNames(_slot);
        const auto result = m_rosterResults.find(_slot.m_roster.id);
        if (result != m_rosterResults.end())
            result->second.m_ack = {_slot.m_roster.id, RosterStatus::Cancelled, NoSlot};
    }

    void CObjectMgr::ReleaseClosedAdmission(Reservation& _slot)
    {
        if (_slot.m_disconnected != _slot.m_admitted)
            return;

        const auto index = static_cast<int>(&_slot - m_reservations.data());
        if (_slot.m_admitted)
            CMatchMgr::GetInstance()->GetMatch(index).ResetAdmission();

        _slot = {};
    }

    void CObjectMgr::ExpireRosters()
    {
        std::vector<std::pair<std::shared_ptr<CClient>, uint64_t>> disconnect;
        {
            std::unique_lock lock(m_namelock);
            const auto now = GetTickCount64();
            for (auto& slot : m_reservations)
            {
                if (!slot.m_roster.id || slot.m_confirmed == slot.m_roster.slots)
                    continue;

                if (!slot.m_closingAdmission && now >= slot.m_roster.admitUntil)
                {
                    BeginAdmissionClose(slot);
                    ReleaseClosedAdmission(slot);
                }

                if (!slot.m_closingAdmission || slot.m_disconnectRequested)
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
                client->Disconnect();
                // 종료된 입장 예약은 TCP 상대의 종료 응답을 기다리지 않는다.
                // ServerCore는 기존 I/O를 회수한 뒤 Disconnect 완료를 전달한다.
                NetworkRuntime::Get().Close(session->GetSocket());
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

    uint16_t CObjectMgr::ReturnLobbyPort(int _match) const
    {
        std::shared_lock lock(m_namelock);

        return m_reservations[_match].m_lobby ? m_reservations[_match].m_lobby : LOBBY_PORT;
    }

    bool CObjectMgr::RemoveClientFromServer(int _socketID)
    {
        int id;
        {
            std::unique_lock lock(m_infolock[_socketID]);
            id = std::exchange(m_idInfo[_socketID], -1);
        }
        if (id < 0)
            return false;

        const auto client = GetClient(id);
        Resource::m_sessionPool.push(client->GetPacketSender()->GetSession());
        std::unique_lock lock(m_namelock);
        const int match = client->GetMatchNum();
        const auto entry = m_clientnames.find(client->GetName());
        if (entry != m_clientnames.end() && entry->second.m_matchNum == match)
            m_clientnames.erase(entry);

        const int position = client->GetMatchId();
        if (match >= 0 && match < MAX_MATCH && position >= 0 && position < MAX_PLAYER)
        {
            auto& slot = m_reservations[match];
            if (slot.m_roster.id && slot.m_confirmed != slot.m_roster.slots && slot.m_clients[position] == id)
            {
                slot.m_disconnected |= static_cast<uint8_t>(1 << position);
                if (!slot.m_closingAdmission)
                    BeginAdmissionClose(slot);

                ReleaseClosedAdmission(slot);
            }
        }

        return true;
    }

	const UserDataFromLobby CObjectMgr::GetUserData(const std::string& _name)
	{
		UserDataFromLobby data;
		m_namelock.lock_shared();
		if (m_clientnames.contains(_name)) {
			data = m_clientnames.find(_name)->second;
		}
		m_namelock.unlock_shared();
		return data;
	}

}
