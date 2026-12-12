#include <ServerCore/Net.h>
#include "MatchQueue.h"
#include "RedisMatchStore.h"
#include <ServerCore/PeerManager.h>
#include <algorithm>
#include <iostream>
#include <list>
#include <set>
#include <thread>
#include <unordered_map>

using namespace wod::peer;
using namespace wod::core;
using namespace wod::matchmaking;

namespace
{
struct IdHash
{
    size_t operator()(const Id& _id) const noexcept
    {
        return std::hash<std::string_view>{}({reinterpret_cast<const char*>(_id.bytes.data()), _id.bytes.size()});
    }
};

struct Link
{
    PeerConnection m_peer;
    Status m_status;
    bool m_synced = false;
    uint64_t m_retry = 0;
};

struct MatchAllocation
{
    RoutedRoster m_packet{};
    uint16_t m_game = 0;
    uint16_t m_slot = 0xffff;
    bool m_cancel = false;
    bool m_decided = false;
    bool m_confirmed = false;
    std::array<bool, 4> m_delivered{};
    uint64_t m_next = 0;
    bool m_reconcile = false;
    Id m_gameBoot{};
    RedisStage m_stage = RedisStage::None;
    bool m_storagePending = false;
    bool m_gameCommitted = false;
    bool m_restoreSnapshot = false;
    bool m_close = false;
};

// PeerManager invokes message, state and pulse on the same network thread.
class MatchService
{
  public:
    explicit MatchService(const PeerConfig& _config) : m_peers(_config,
        [this](const auto& _peer, auto _type, auto _body) { return Message(_peer, _type, _body); },
        [this](const auto& _peer, const auto& _status) { State(_peer, _status); }, [this] { Pulse(); })
    {
        if (m_store && _config.m_legacyMatch)
            throw std::invalid_argument("Redis requires the independent matchmaking profile");

        for (const auto& [key, pins] : _config.m_allowed)
        {
            if (key.m_role == Role::Game)
                m_initialGames.insert(key.m_instance);
        }
    }

    void Run()
    {
        if (!m_store)
            m_peers.Publish(ServiceState::Ready);
        m_peers.Run();
    }

    void Stop() { m_peers.Stop(); }

  private:
    PeerManager m_peers;
    std::map<PeerKey, Link> m_links;
    std::set<uint16_t> m_initialGames;
    std::unordered_map<Id, Entry, IdHash> m_entries;
    MatchQueue m_queue;
    std::map<Id, MatchAllocation> m_matches;
    bool m_seenGameSnapshot = false;
    uint64_t m_nextCleanup = 0;
    std::unique_ptr<RedisMatchStore> m_store = RedisMatchStore::FromEnvironment();
    bool m_storeLoaded = false;
    bool m_loadingStore = false;
    bool m_storeInvalid = false;

    bool StorageReady() const
    {
        return !m_store || (m_storeLoaded && !m_storeInvalid && m_store->Ready());
    }

    bool LoadMatch(const RedisMatchRecord& _record)
    {
        const auto& packet = _record.m_roster;
        std::set<Id> requests;
        std::set<std::string> accounts;
        if (m_matches.contains(packet.roster.id))
            return false;

        for (size_t i = 0; i < 4; ++i)
        {
            const auto& request = packet.origins[i].request;
            const auto key = Account(packet.roster.players[i].name);
            if (!requests.insert(request).second || m_entries.contains(request) || !accounts.insert(key).second || m_queue.Owner(key))
                return false;
        }

        auto& alloc = m_matches[packet.roster.id];
        alloc.m_packet = packet;
        alloc.m_game = _record.m_game;
        alloc.m_gameBoot = _record.m_gameBoot;
        alloc.m_slot = _record.m_slot;
        alloc.m_stage = _record.m_stage;
        alloc.m_decided = _record.m_stage >= RedisStage::Committing;
        alloc.m_cancel = !alloc.m_decided;
        alloc.m_restoreSnapshot = true;
        for (size_t i = 0; i < 4; ++i)
        {
            const auto& origin = packet.origins[i];
            auto& entry = m_entries[origin.request];
            entry.m_origin = origin;
            entry.m_match = packet.roster.id;
            entry.m_request.request = origin.request;
            std::memcpy(entry.m_request.name, packet.roster.players[i].name, NAME_SIZE);
            m_queue.Claim(entry);
        }

        return true;
    }

    void InvalidStore()
    {
        if (!m_storeInvalid)
            std::cerr << "Redis match ledger requires reconciliation\n";

        m_storeInvalid = true;
        m_store->Stop();
        m_peers.Publish(ServiceState::NotReady);
    }

    void Submit(RedisOperation _operation, MatchAllocation& _alloc)
    {
        _alloc.m_storagePending = m_store->Submit(_operation, {_alloc.m_packet, _alloc.m_gameBoot, _alloc.m_game, _alloc.m_slot, _alloc.m_stage});
    }

    void PollStore()
    {
        for (const auto& result : m_store->TakeResults())
        {
            if (result.m_operation == RedisOperation::Load)
            {
                m_loadingStore = false;
                if (result.m_status == RedisStatus::Applied)
                {
                    if (!std::ranges::all_of(result.m_active, [this](const auto& _record) { return LoadMatch(_record); }))
                    {
                        InvalidStore();
                        continue;
                    }

                    m_storeLoaded = true;
                    m_peers.Publish(ServiceState::Ready);
                    std::cerr << "Redis match ledger loaded active=" << result.m_active.size() << '\n';
                }
                else if (result.m_status == RedisStatus::Invalid)
                {
                    InvalidStore();
                }

                continue;
            }

            const auto it = m_matches.find(result.m_id);
            if (it == m_matches.end())
                continue;

            auto& alloc = it->second;
            alloc.m_storagePending = false;
            alloc.m_next = 0;
            if (result.m_status == RedisStatus::Unavailable)
                continue;

            if (result.m_status == RedisStatus::Invalid)
            {
                InvalidStore();
                continue;
            }

            if (result.m_status != RedisStatus::Applied)
            {
                if (result.m_operation == RedisOperation::Create)
                {
                    const auto game = m_links.find({Role::Game, alloc.m_game});
                    if (game != m_links.end())
                        game->second.m_retry = GetTickCount64() + 400;

                    Release(result.m_id);
                }
                else
                {
                    InvalidStore();
                }

                continue;
            }

            switch (result.m_operation)
            {
            case RedisOperation::Create: alloc.m_stage = RedisStage::Preparing; break;
            case RedisOperation::Commit: alloc.m_stage = RedisStage::Committing; break;
            case RedisOperation::Admit:
                alloc.m_stage = RedisStage::Admittable;
                if (!alloc.m_close)
                    Confirm(alloc, alloc.m_slot);
                break;
            case RedisOperation::Close:
            {
                const auto game = m_links.find({Role::Game, alloc.m_game});
                if (game != m_links.end() && game->second.m_peer.m_boot == alloc.m_gameBoot)
                    m_peers.Send(game->second.m_peer, Encode(ClosedAck{result.m_id}));

                Release(result.m_id);
                std::cerr << "Match closed id=" << PeerIdText(result.m_id) << '\n';
                break;
            }
            default: break;
            }
        }

        if (!m_storeLoaded && !m_loadingStore && !m_storeInvalid)
            m_loadingStore = m_store->Submit(RedisOperation::Load);
    }

    void State(const PeerConnection& _peer, const std::optional<Status>& _status)
    {
        const PeerKey key{_peer.m_role, _peer.m_instance};
        auto it = m_links.find(key);
        if (_peer.m_role == Role::Lobby && it != m_links.end() && it->second.m_peer == _peer &&
            it->second.m_status.state == ServiceState::Ready && (!_status || _status->state != ServiceState::Ready))
        {
            for (auto& [id, allocation] : m_matches)
            {
                if (!allocation.m_decided && std::ranges::any_of(allocation.m_packet.origins, [&](const auto& _origin) { return _origin.lobby == _peer.m_instance && _origin.boot == _peer.m_boot; }))
                {
                    allocation.m_cancel = true;
                    allocation.m_next = 0;
                }
            }
        }

        if (!_status)
        {
            if (it != m_links.end() && it->second.m_peer == _peer)
                m_links.erase(it);

            return;
        }

        if (it == m_links.end() || it->second.m_peer != _peer)
        {
            it = m_links.insert_or_assign(key, Link{_peer, *_status}).first;
            if (_peer.m_role == Role::Game)
            {
                for (auto& [id, allocation] : m_matches)
                {
                    if (allocation.m_game == _peer.m_instance && allocation.m_confirmed)
                        allocation.m_reconcile = true;
                }
            }

            if (_peer.m_role == Role::Lobby)
            {
                for (auto& [id, entry] : m_entries)
                {
                    if (entry.m_origin.lobby == _peer.m_instance && entry.m_origin.boot != _peer.m_boot && !entry.m_match && !entry.m_forget)
                        m_queue.Retire(entry, GetTickCount64());
                }
            }
        }

        it->second.m_status = *_status;
    }

    bool Result(const PeerConnection& _peer, const QueueRequest& _req, bool _waiting, uint64_t _order)
    {
        return m_peers.Send(_peer, Encode(QueueResult{_req.request, _req.revision, static_cast<uint8_t>(_waiting), _order}));
    }

    bool Request(const Link& _link, const QueueRequest& _req)
    {
        if (!_req.request || !_req.revision || _req.role > 1 || _req.join > 1 || !ValidName(_req.name))
            return false;

        // The lobby retains the request until ACK. Replay after active account claims are known.
        if (m_storeInvalid || !m_initialGames.empty() || !m_seenGameSnapshot)
            return true;

        const auto& peer = _link.m_peer;
        auto [it, inserted] = m_entries.try_emplace(_req.request);
        auto& entry = it->second;
        const auto key = Account(_req.name);
        if (inserted)
        {
            entry.m_origin = {peer.m_instance, peer.m_boot, _req.request, _link.m_status.endpoint};
            entry.m_request = _req;
            const auto* owner = m_queue.Owner(key);
            if (!_req.join || (owner && owner != &entry))
            {
                m_queue.Retire(entry, GetTickCount64());
            }
            else
            {
                m_queue.Claim(entry);
            }
        }

        if (entry.m_origin.boot != peer.m_boot || entry.m_origin.lobby != peer.m_instance || Account(entry.m_request.name) != key ||
            (_req.generation != entry.m_request.generation && entry.m_request.generation != 0))
            return false;

        if (_req.revision < entry.m_request.revision)
            return true;

        entry.m_seen = peer.m_generation;
        const auto previousRole = entry.m_request.role;
        const bool roleChanged = _req.join && previousRole != _req.role;
        if (roleChanged)
        {
            m_queue.Unlink(entry);
            if (entry.m_match && !m_matches.at(entry.m_match).m_decided)
                m_matches.at(entry.m_match).m_cancel = true;
        }

        const bool restoreOrder = inserted || !entry.m_request.revision;
        const uint64_t order = entry.m_request.order;
        entry.m_request = _req;
        entry.m_request.order = order;
        if (!_req.join)
            entry.m_request.role = previousRole;

        if (entry.m_match)
        {
            auto& allocation = m_matches.at(entry.m_match);
            if (allocation.m_confirmed)
            {
                allocation.m_next = 0;
                return true;
            }

            if (!_req.join)
            {
                if (allocation.m_decided)
                    return true;

                allocation.m_cancel = true;
                allocation.m_next = 0;
                return true;
            }
        }

        if (!_req.join && !entry.m_forget)
            m_queue.Retire(entry, GetTickCount64());

        if (!entry.m_forget && !entry.m_position)
            m_queue.Enqueue(entry, restoreOrder ? _req.order : 0);

        if (Result(peer, _req, !entry.m_forget, entry.m_request.order))
            entry.m_releasePending = false;

        Allocate();

        return true;
    }

    bool Eligible(const Entry& _entry) const
    {
        const auto it = m_links.find({Role::Lobby, _entry.m_origin.lobby});

        return !_entry.m_match && it != m_links.end() && it->second.m_status.state == ServiceState::Ready &&
            it->second.m_peer.m_boot == _entry.m_origin.boot && it->second.m_peer.m_generation == _entry.m_seen;
    }

    void Allocate()
    {
        if (!StorageReady() || !m_initialGames.empty() || !m_queue.HasCandidates() ||
            std::ranges::any_of(m_links, [](const auto& _link) { return _link.first.m_role == Role::Lobby && _link.second.m_status.state == ServiceState::Ready && !_link.second.m_synced; }))
            return;

        for (auto& [key, game] : m_links)
        {
            if (key.m_role != Role::Game || !game.m_synced || game.m_status.state != ServiceState::Ready || !game.m_status.freeSlots || game.m_retry > GetTickCount64())
                continue;

            if (std::ranges::any_of(m_matches, [&](const auto& _pair) { return _pair.second.m_game == key.m_instance && (!m_store || _pair.second.m_gameBoot == game.m_peer.m_boot) && !_pair.second.m_confirmed; }))
                continue;

            const auto members = m_queue.Select([this](const Entry& _entry) { return Eligible(_entry); });
            if (!members[2] || !members[3])
                return;

            Id id = NewPeerId();
            while (m_matches.contains(id))
                id = NewPeerId();

            auto& alloc = m_matches[id];
            alloc.m_game = key.m_instance;
            alloc.m_gameBoot = game.m_peer.m_boot;
            auto& roster = alloc.m_packet.roster;
            const auto utc = PeerUtcMilliseconds();
            roster = {id, utc + 8000, utc + 30000, 15, {}};
            for (size_t i = 0; i < members.size(); ++i)
            {
                auto& entry = *members[i];
                entry.m_match = id;
                alloc.m_packet.origins[i] = entry.m_origin;
                auto& player = roster.players[i];
                std::memcpy(player.name, entry.m_request.name, NAME_SIZE);
                player.model = entry.m_request.model;
                player.ticket = NewPeerId();
            }
        }
    }

    void Release(const Id& _id)
    {
        const auto it = m_matches.find(_id);
        const auto& allocation = it->second;
        for (size_t i = 0; i < allocation.m_packet.origins.size(); ++i)
        {
            const auto& origin = allocation.m_packet.origins[i];
            auto& entry = m_entries.at(origin.request);
            entry.m_match = {};
            if (!allocation.m_confirmed && !entry.m_request.revision)
            {
                m_queue.Retire(entry, GetTickCount64());
                m_entries.erase(origin.request);
                continue;
            }

            const auto source = m_links.find({Role::Lobby, origin.lobby});
            const bool rebooted = source != m_links.end() && source->second.m_peer.m_boot != origin.boot;
            if (allocation.m_confirmed || !entry.m_request.join || !entry.m_position || rebooted)
            {
                m_queue.Retire(entry, GetTickCount64());
                const bool missed = allocation.m_confirmed && !allocation.m_delivered[i];
                if ((!entry.m_request.join || missed) && source != m_links.end() && !rebooted)
                    entry.m_releasePending = !Result(source->second.m_peer, entry.m_request, false, 0);
            }
        }

        m_matches.erase(it);
    }

    void Confirm(MatchAllocation& _alloc, uint16_t _slot)
    {
        _alloc.m_decided = true;
        _alloc.m_confirmed = true;
        _alloc.m_slot = _slot;
        _alloc.m_next = 0;
        for (const auto& origin : _alloc.m_packet.origins)
            m_queue.Unlink(m_entries.at(origin.request));

        std::cerr << "Match registered id=" << PeerIdText(_alloc.m_packet.roster.id) << " game=" << _alloc.m_game << " slot=" << _slot << '\n';
    }

    bool Message(const PeerConnection& _peer, Type _type, std::span<const char> _body)
    {
        auto link = m_links.find({_peer.m_role, _peer.m_instance});
        if (link == m_links.end() || link->second.m_peer != _peer)
            return false;

        if (_peer.m_role == Role::Lobby)
        {
            if (Read<LobbySynced>(_type, _body))
            {
                link->second.m_synced = true;
                Allocate();
                return true;
            }

            if (const auto req = Read<QueueRequest>(_type, _body))
                return Request(link->second, *req);

            if (const auto ack = Read<AssignmentAck>(_type, _body))
            {
                const auto it = m_matches.find(ack->match);
                if (it != m_matches.end() && it->second.m_confirmed)
                {
                    for (size_t i = 0; i < 4; ++i)
                    {
                        const auto& origin = it->second.m_packet.origins[i];
                        if (origin.lobby == _peer.m_instance && origin.boot == _peer.m_boot && ack->request == origin.request)
                            it->second.m_delivered[i] = true;
                    }
                }

                return true;
            }

            return false;
        }

        if (_peer.m_role != Role::Game)
            return false;

        if (const auto closed = Read<MatchClosed>(_type, _body))
        {
            const auto it = m_matches.find(closed->match);
            if (m_store)
            {
                if (it == m_matches.end())
                    return !StorageReady() || m_peers.Send(_peer, Encode(ClosedAck{closed->match}));

                auto& alloc = it->second;
                if (alloc.m_game == _peer.m_instance && alloc.m_gameBoot == _peer.m_boot)
                {
                    alloc.m_close = true;
                    alloc.m_next = 0;
                }

                return true;
            }

            if (it != m_matches.end() && it->second.m_game == _peer.m_instance)
            {
                Release(closed->match);
                std::cerr << "Match closed id=" << PeerIdText(closed->match) << '\n';
            }

            return m_peers.Send(_peer, Encode(ClosedAck{closed->match}));
        }

        if (const auto committed = Read<Committed>(_type, _body))
        {
            const auto it = m_matches.find(committed->match);
            if (it != m_matches.end() && it->second.m_game == _peer.m_instance && it->second.m_decided && !it->second.m_confirmed && it->second.m_slot == committed->slot)
            {
                auto& alloc = it->second;
                if (!m_store)
                {
                    Confirm(alloc, committed->slot);
                }
                else if (alloc.m_gameBoot == _peer.m_boot && alloc.m_stage == RedisStage::Committing)
                {
                    alloc.m_gameCommitted = true;
                    alloc.m_next = 0;
                }
            }

            return true;
        }

        if (Read<SnapshotEnd>(_type, _body))
        {
            if (m_store)
            {
                for (auto& [id, alloc] : m_matches)
                {
                    if (alloc.m_game == _peer.m_instance && alloc.m_gameBoot == _peer.m_boot && alloc.m_restoreSnapshot)
                    {
                        alloc.m_close = true;
                        alloc.m_restoreSnapshot = false;
                    }
                }
            }

            m_seenGameSnapshot = true;
            link->second.m_synced = true;
            m_initialGames.erase(_peer.m_instance);
            return true;
        }

        if (const auto snapshot = Read<GameRoster>(_type, _body))
        {
            const auto& packet = snapshot->entry;
            if (!packet.roster.id || packet.roster.slots != 15)
                return false;

            for (size_t i = 0; i < 4; ++i)
            {
                if (!ValidName(packet.roster.players[i].name) || !packet.origins[i].request)
                    return false;
            }

            if (m_store)
                return ReconcileStoredRoster(_peer, *snapshot);

            if (auto existing = m_matches.find(packet.roster.id); existing != m_matches.end())
            {
                if (existing->second.m_game != _peer.m_instance || std::memcmp(&existing->second.m_packet, &packet, sizeof(packet)) != 0)
                    return false;

                existing->second.m_reconcile = false;
                return true;
            }

            std::set<Id> requests;
            std::set<std::string> names;
            for (size_t i = 0; i < packet.origins.size(); ++i)
            {
                const auto& origin = packet.origins[i];
                const auto name = Account(packet.roster.players[i].name);
                const auto* owner = m_queue.Owner(name);
                const auto prior = m_entries.find(origin.request);
                if (!origin.boot || !origin.lobby || !requests.insert(origin.request).second || !names.insert(name).second ||
                    (owner && owner->m_match) || (prior != m_entries.end() && prior->second.m_origin != origin))
                    return false;
            }

            auto& alloc = m_matches[packet.roster.id];
            alloc.m_game = _peer.m_instance;
            alloc.m_packet = packet;
            for (size_t i = 0; i < 4; ++i)
            {
                const auto& origin = packet.origins[i];
                const auto key = Account(packet.roster.players[i].name);
                if (auto* owner = m_queue.Owner(key); owner && owner->m_request.request != origin.request)
                {
                    auto& other = *owner;
                    m_queue.Retire(other, GetTickCount64());
                    const auto lobby = m_links.find({Role::Lobby, other.m_origin.lobby});
                    if (lobby != m_links.end())
                        Result(lobby->second.m_peer, other.m_request, false, 0);
                }

                auto& entry = m_entries[origin.request];
                entry.m_origin = origin;
                entry.m_forget = 0;
                entry.m_match = packet.roster.id;
                entry.m_request.request = origin.request;
                std::memcpy(entry.m_request.name, packet.roster.players[i].name, NAME_SIZE);
                m_queue.Claim(entry);
            }

            if (snapshot->committed)
            {
                Confirm(alloc, snapshot->slot);
            }
            else
            {
                alloc.m_cancel = true;
                alloc.m_slot = snapshot->slot;
            }

            return true;
        }

        const auto ack = Read<RosterAck>(_type, _body);
        if (!ack)
            return false;

        const auto it = m_matches.find(ack->id);
        if (it == m_matches.end() || it->second.m_game != _peer.m_instance)
            return true;

        auto& alloc = it->second;
        if (m_store && alloc.m_gameBoot != _peer.m_boot)
            return true;

        if (ack->status == RosterStatus::Admitted && alloc.m_confirmed)
            alloc.m_reconcile = false;

        if (ack->status == RosterStatus::Registered && !alloc.m_cancel && !alloc.m_confirmed && ack->slot != 0xffff)
        {
            alloc.m_decided = true;
            alloc.m_slot = ack->slot;
            alloc.m_next = 0;
        }
        else if (ack->status == RosterStatus::Busy || ack->status == RosterStatus::Cancelled || ack->status == RosterStatus::Rejected)
        {
            link->second.m_retry = GetTickCount64() + 400;
            if (m_store)
            {
                alloc.m_close = true;
                alloc.m_next = 0;
            }
            else
            {
                Release(ack->id);
            }
        }

        return true;
    }

    bool ReconcileStoredRoster(const PeerConnection& _peer, const GameRoster& _snapshot)
    {
        const auto id = _snapshot.entry.roster.id;
        const auto found = m_matches.find(id);
        if (found == m_matches.end())
        {
            InvalidStore();
            return true;
        }

        auto& alloc = found->second;
        const auto stored = WithoutTickets(alloc.m_packet);
        const auto received = WithoutTickets(_snapshot.entry);
        if (alloc.m_game != _peer.m_instance || alloc.m_gameBoot != _peer.m_boot ||
            std::memcmp(&stored, &received, sizeof(stored)) != 0 || _snapshot.slot == 0xffff ||
            (alloc.m_decided && alloc.m_slot != _snapshot.slot) ||
            (_snapshot.committed != 0 && alloc.m_stage < RedisStage::Committing && !alloc.m_storagePending) ||
            (!_snapshot.committed && alloc.m_stage == RedisStage::Admittable))
        {
            InvalidStore();
            return true;
        }

        alloc.m_packet = _snapshot.entry;
        alloc.m_restoreSnapshot = false;
        alloc.m_reconcile = false;
        if (_snapshot.committed)
        {
            alloc.m_gameCommitted = true;
            if (alloc.m_stage == RedisStage::Admittable && !alloc.m_confirmed && !alloc.m_close)
                Confirm(alloc, _snapshot.slot);
        }

        return true;
    }

    void Pulse()
    {
        if (m_store)
        {
            PollStore();
            if (!m_storeLoaded || m_storeInvalid)
                return;
        }

        const auto now = GetTickCount64();
        for (auto& [key, link] : m_links)
        {
            if (key.m_role == Role::Game && !link.m_synced && link.m_retry <= now)
            {
                m_peers.Send(link.m_peer, Encode(QueryActive{}));
                link.m_retry = now + 500;
            }
        }

        Allocate();
        for (auto& [id, alloc] : m_matches)
        {
            if (m_store)
            {
                if (!StorageReady() || alloc.m_storagePending || alloc.m_restoreSnapshot)
                    continue;

                if (alloc.m_stage == RedisStage::None)
                {
                    // Even if cancelled, replay an unacknowledged create to resolve whether it reached Redis.
                    Submit(RedisOperation::Create, alloc);
                    continue;
                }

                if (alloc.m_close)
                {
                    Submit(RedisOperation::Close, alloc);
                    continue;
                }

                if (alloc.m_decided && alloc.m_stage == RedisStage::Preparing)
                {
                    Submit(RedisOperation::Commit, alloc);
                    continue;
                }

                if (alloc.m_gameCommitted && alloc.m_stage == RedisStage::Committing)
                {
                    Submit(RedisOperation::Admit, alloc);
                    continue;
                }
            }

            const auto game = m_links.find({Role::Game, alloc.m_game});
            if (game == m_links.end() || !game->second.m_synced || (m_store && game->second.m_peer.m_boot != alloc.m_gameBoot) || alloc.m_next > now)
                continue;

            alloc.m_next = now + 400;
            auto& packet = alloc.m_packet;
            if (alloc.m_decided && !alloc.m_confirmed)
            {
                m_peers.Send(game->second.m_peer, Encode(CommitRoster{id}));
                continue;
            }

            if (!alloc.m_confirmed)
            {
                alloc.m_cancel |= PeerUtcMilliseconds() >= packet.roster.registerUntil;
                m_peers.Send(game->second.m_peer, alloc.m_cancel ? Encode(Cancel{id, packet.roster.registerUntil}) : Encode(packet));
                continue;
            }

            for (size_t i = 0; i < 4; ++i)
            {
                const auto& origin = packet.origins[i];
                const auto lobby = m_links.find({Role::Lobby, origin.lobby});
                if (!alloc.m_delivered[i] && lobby != m_links.end() && lobby->second.m_peer.m_boot == origin.boot && PeerUtcMilliseconds() < packet.roster.admitUntil)
                    m_peers.Send(lobby->second.m_peer, Encode(Assignment{origin.request, id, packet.roster.players[i].ticket, game->second.m_status.endpoint, static_cast<uint8_t>(i)}));
            }

            if (alloc.m_reconcile)
            {
                m_peers.Send(game->second.m_peer, Encode(QueryRoster{id}));
                // Retry until the game confirms whether the old slot survived reconnection.
            }
        }

        if (now >= m_nextCleanup)
        {
            for (auto it = m_entries.begin(); it != m_entries.end();)
            {
                auto& entry = it->second;
                if (entry.m_releasePending)
                {
                    const auto lobby = m_links.find({Role::Lobby, entry.m_origin.lobby});
                    // A disconnected lobby replays its own requests on reconnect.
                    if (lobby == m_links.end() || lobby->second.m_peer.m_boot != entry.m_origin.boot || Result(lobby->second.m_peer, entry.m_request, false, 0))
                        entry.m_releasePending = false;
                }

                if (entry.m_forget && entry.m_forget <= now && !entry.m_match && !entry.m_releasePending)
                {
                    it = m_entries.erase(it);
                }
                else
                {
                    ++it;
                }
            }

            m_nextCleanup = now + 1000;
        }
    }
};
}

int main(int _argc, char** _argv)
{
    if (_argc == 3 && std::string_view(_argv[1]) == "--stop")
        return ProcessStopSignal::Request(static_cast<DWORD>(std::stoul(_argv[2]))) ? 0 : 1;

    try
    {
        WinsockRuntime winsock;
        ProcessStopSignal stop;
        const auto config = PeerConfig::Load(Role::Match);
        MatchService service(config);
        std::exception_ptr failure;
        std::thread network([&] {
            try { service.Run(); }
            catch (...) { failure = std::current_exception(); ProcessStopSignal::Request(GetCurrentProcessId()); }
        });
        stop.Wait();
        service.Stop();
        network.join();
        if (failure)
            std::rethrow_exception(failure);
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }

    return 0;
}
