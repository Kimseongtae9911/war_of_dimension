#pragma once

#include "GameObject.h"
#include "CClient.h"
#include "CNpc.h"
#include "CMonster.h"
#include "CMinion.h"
#include <Protocol/Peer.h>
#include <map>

namespace wod_server {

	struct UserDataFromLobby
	{
		int m_id = -1;
		int m_matchNum = -1;
		ModelCustomize m_model;
	};

	class CObjectMgr : public TSingleton<CObjectMgr>
	{
	public:
		bool Initialize() override;
		bool Release() override;

		void MakeClientObject(int _key) { m_clients.insert({ _key, std::make_shared<CClient>() }); }
		void DisconnectClient(int _key);
		bool InitializeClient(const SOCKET& _socket, int _socketID);

        wod::peer::RosterAck RegisterRoster(uint16_t _lobby, const wod::peer::Roster& _roster);
        wod::peer::RosterAck CancelRoster(uint16_t _lobby, const wod::peer::Cancel& _cancel);
        void ExpireRosters();
        UserDataFromLobby Admit(const std::string& _name, int _client);
        bool CompleteAdmission(int _match, int _slot);
        bool CanRunSoloTest(int _match, int _client) const;
        std::optional<wod::peer::Reward> MatchReward(int _match, short _base, bool _heroWon) const;
        uint16_t ReturnLobbyPort(int _match) const;
		bool RemoveClientFromServer(int _socketID);

		int GetUserIDFromSocket(int _socketID) { m_infolock[_socketID].lock_shared(); int clid = m_idInfo[_socketID]; m_infolock[_socketID].unlock_shared(); return clid; }
		const UserDataFromLobby GetUserData(const std::string& _name);

		const std::shared_ptr<CClient> GetClient(int _index) const { return m_clients.at(_index); }
		const std::shared_ptr<CNpc> GetNpc(int _matchNum, int _index) const { return m_npcs[_matchNum][_index]; }

	public:
		mutable std::shared_mutex m_namelock;
		std::array<std::shared_mutex, MAX_SOCKET> m_infolock;

	private:
        struct Reservation
        {
            wod::peer::Roster m_roster{};
            uint16_t m_lobby = 0;
            uint8_t m_admitted = 0;
            uint8_t m_confirmed = 0;
            uint8_t m_disconnected = 0;
            std::array<int, MAX_PLAYER> m_clients{-1, -1, -1, -1};
            bool m_closingAdmission = false;
            bool m_disconnectRequested = false;
        };

        struct RosterResult
        {
            uint16_t m_lobby;
            wod::peer::RosterAck m_ack;
            uint64_t m_forgetAt;
        };

        void RemoveRosterNames(const Reservation& _slot);
        void BeginAdmissionClose(Reservation& _slot);
        void ReleaseClosedAdmission(Reservation& _slot);
        std::array<Reservation, MAX_MATCH> m_reservations;
        std::map<wod::peer::Id, RosterResult> m_rosterResults;

		concurrency::concurrent_unordered_map<int, std::shared_ptr<CClient>> m_clients;
		std::array<std::array<std::shared_ptr<CNpc>, MAX_MINION + MONSTER_NUM>, MAX_MATCH> m_npcs;

		concurrency::concurrent_priority_queue<int> m_clientIDQueue;
		std::array<int, MAX_SOCKET> m_idInfo;
		std::unordered_map<std::string, UserDataFromLobby> m_clientnames;
	};

}
