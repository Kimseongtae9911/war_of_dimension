#pragma once

#include "GameObject.h"
#include "CClient.h"
#include "CNpc.h"
#include "CMonster.h"
#include "CMinion.h"
#include <Protocol/Peer.h>
#include <map>
#include <set>

namespace wod_server {

	struct UserDataFromLobby
	{
		int m_id = -1;
		int m_matchNum = -1;
		ModelCustomize m_model;
        uint64_t m_generation = 0;
        wod::peer::Id m_ticket;
	};

    struct MatchPresence
    {
        uint8_t m_participants = 0;
        uint8_t m_admitted = 0;
        uint8_t m_disconnected = 0;
        std::array<int, MAX_PLAYER> m_clients{};
        std::array<wod::peer::PublicEndpoint, 4> m_returnTo;
        bool m_complete = false;
        bool m_closing = false;
    };

    struct DisconnectedClient
    {
        int m_match = -1;
        uint64_t m_generation = 0;
    };

	class CObjectMgr : public TSingleton<CObjectMgr>
	{
	public:
		bool Initialize() override;
		bool Release() override;

		void DisconnectClient(int _key);
		bool InitializeClient(const SOCKET& _socket, int _socketID);

        wod::peer::RosterAck RegisterRoster(uint16_t _lobby, const wod::peer::PublicEndpoint& _returnTo, const wod::peer::Roster& _roster, const std::array<wod::peer::Origin, 4>* _origins = nullptr);
        std::vector<wod::peer::GameRoster> ActiveRosters() const;
        std::optional<uint16_t> CommitRoster(const wod::peer::Id& _id);
        void AckClosure(const wod::peer::Id& _id);
        std::vector<wod::peer::Id> PendingClosures() const;
        bool HasRoster(const wod::peer::Id& _id) const;
        wod::peer::RosterAck CancelRoster(uint16_t _lobby, const wod::peer::Cancel& _cancel);
        void ExpireRosters();
        UserDataFromLobby Admit(const std::string& _name, int _client, const UserDataFromLobby& _expected, const wod::peer::Id& _ticket);
        void RequireAdmissionTickets() { m_requireAdmissionTickets = true; }
        bool CompleteAdmission(int _match, int _slot);
        bool CanRunSoloTest(int _match, int _client) const;
        std::optional<wod::peer::Reward> MatchReward(int _match, short _base, bool _heroWon) const;
        MatchPresence Presence(int _match) const;
        uint16_t FreeMatchSlots() const;
        void StopReservations();
        void BeginMatchClose(int _match, uint64_t _forceCloseAt);
        void ReleaseMatch(int _match);
        void ResetNpcs(int _match);
        DisconnectedClient RemoveClientFromServer(int _socketID);

		int GetUserIDFromSocket(int _socketID) { m_infolock[_socketID].lock_shared(); int clid = m_idInfo[_socketID]; m_infolock[_socketID].unlock_shared(); return clid; }
		UserDataFromLobby GetUserData(const std::string& _name) const;

		std::shared_ptr<CClient> GetClient(int _index) const { return m_clients.at(_index).load(); }
		const std::shared_ptr<CNpc> GetNpc(int _matchNum, int _index) const { return m_npcs[_matchNum][_index]; }

	public:
		mutable std::shared_mutex m_namelock;
		std::array<std::shared_mutex, MAX_SOCKET> m_infolock;

	private:
        struct Reservation
        {
            wod::peer::Roster m_roster{};
            uint16_t m_lobby = 0;
            std::array<wod::peer::PublicEndpoint, 4> m_returnTo;
            uint64_t m_admitDeadline = 0;
            uint8_t m_admitted = 0;
            uint8_t m_confirmed = 0;
            uint8_t m_disconnected = 0;
            std::array<int, MAX_PLAYER> m_clients{-1, -1, -1, -1};
            bool m_closing = false;
            bool m_disconnectRequested = false;
            uint64_t m_forceCloseAt = 0;
            std::array<wod::peer::Origin, 4> m_origins{};
            bool m_committed = false;
        };

        struct RosterResult
        {
            uint16_t m_lobby;
            wod::peer::RosterAck m_ack;
            uint64_t m_forgetAt;
        };

        void RemoveRosterNames(const Reservation& _slot);
        void FreeReservation(Reservation& _slot);
        void BeginClose(Reservation& _slot, uint64_t _forceCloseAt);
        void ReleaseClient(int _id);
        std::array<Reservation, MAX_MATCH> m_reservations;
        std::map<wod::peer::Id, RosterResult> m_rosterResults;
        std::set<wod::peer::Id> m_pendingClosures;
        bool m_acceptReservations = true;
        bool m_requireAdmissionTickets = false;

		std::array<std::atomic<std::shared_ptr<CClient>>, MAX_CLIENT> m_clients;
		std::array<std::array<std::shared_ptr<CNpc>, MAX_MINION + MONSTER_NUM>, MAX_MATCH> m_npcs;

		concurrency::concurrent_priority_queue<int> m_clientIDQueue;
		std::array<int, MAX_SOCKET> m_idInfo;
		std::unordered_map<std::string, UserDataFromLobby> m_clientnames;
	};

}
