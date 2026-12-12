#pragma once

#include "protocol.h"
#include <array>
#include <compare>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <type_traits>
#include <vector>

namespace wod::peer
{
inline constexpr uint8_t FrameVersion = 1;
inline constexpr uint8_t Version = 3;
inline constexpr uint16_t MaxFrame = 16 * 1024;
inline constexpr uint16_t DefaultPort = 8912;

enum class Role : uint8_t { Lobby = 1, Game = 2, Match = 4 };
enum class Type : uint8_t
{
    Hello = 1, Ping, Pong, HelloAck, Status,
    RegisterRoster = 16, RosterAck, CancelRoster,
    Reward = 32, RewardAck,
    QueueRequest = 48, QueueResult, RoutedRoster, Assignment, AssignmentAck, QueryRoster, GameRoster, SnapshotEnd, QueryActive, CommitRoster, Committed, MatchClosed, ClosedAck, LobbySynced
};
enum class RosterStatus : uint8_t { Registered = 1, Busy, Rejected, Cancelled, Admitted };
enum class ServiceState : uint8_t { NotReady, Ready, Draining };

#pragma pack(push, 1)
struct Id
{
    std::array<uint8_t, 16> bytes{};

    auto operator<=>(const Id&) const = default;

    explicit operator bool() const { return *this != Id{}; }
};

struct Header
{
    uint16_t size;
    uint8_t version;
    Type type;
};

struct Hello
{
    static constexpr Type Message = Type::Hello;
    Role role;
    uint16_t instance;
    Id boot;
    uint8_t databaseRewards;
    uint8_t minVersion = Version;
    uint8_t maxVersion = Version;
};

struct HelloAck
{
    static constexpr Type Message = Type::HelloAck;
    Id remoteBoot;
    uint8_t version;
};

struct PublicEndpoint
{
    std::array<char, 16> address{};
    uint16_t port = 0;

    bool operator==(const PublicEndpoint&) const = default;
};

struct Status
{
    static constexpr Type Message = Type::Status;
    uint64_t sequence = 0;
    ServiceState state = ServiceState::NotReady;
    uint16_t freeSlots = 0;
    PublicEndpoint endpoint;
};

struct Ping
{
    static constexpr Type Message = Type::Ping;
    uint64_t nonce;
};

struct Pong
{
    static constexpr Type Message = Type::Pong;
    uint64_t nonce;
};

struct Participant
{
    char name[NAME_SIZE];
    ModelCustomize model;
    Id ticket;
};

struct Roster
{
    static constexpr Type Message = Type::RegisterRoster;
    Id id;
    uint64_t registerUntil; // Unix millisecond deadline, converted to a local monotonic lease on receipt.
    uint64_t admitUntil;
    uint8_t slots;
    std::array<Participant, 4> players;
};

struct Cancel
{
    static constexpr Type Message = Type::CancelRoster;
    Id id;
    uint64_t registerUntil;
};

struct RosterAck
{
    static constexpr Type Message = Type::RosterAck;
    Id id;
    RosterStatus status;
    uint16_t slot;
};

struct QueueRequest
{
    static constexpr Type Message = Type::QueueRequest;
    Id request;
    uint64_t generation;
    uint64_t revision;
    uint8_t role;
    uint8_t join;
    char name[NAME_SIZE];
    ModelCustomize model;
    uint64_t order;
};

struct QueueResult
{
    static constexpr Type Message = Type::QueueResult;
    Id request;
    uint64_t revision;
    uint8_t waiting;
    uint64_t order;
};

struct Origin
{
    uint16_t lobby;
    Id boot;
    Id request;
    PublicEndpoint endpoint;

    bool operator==(const Origin&) const = default;
};

struct RoutedRoster
{
    static constexpr Type Message = Type::RoutedRoster;
    Roster roster;
    std::array<Origin, 4> origins;
};

struct Assignment
{
    static constexpr Type Message = Type::Assignment;
    Id request;
    Id match;
    Id ticket;
    PublicEndpoint game;
    uint8_t seat;
};

struct AssignmentAck
{
    static constexpr Type Message = Type::AssignmentAck;
    Id request;
    Id match;
};

struct QueryRoster
{
    static constexpr Type Message = Type::QueryRoster;
    Id match;
};

struct CommitRoster
{
    static constexpr Type Message = Type::CommitRoster;
    Id match;
};

struct Committed
{
    static constexpr Type Message = Type::Committed;
    Id match;
    uint16_t slot;
};

struct MatchClosed
{
    static constexpr Type Message = Type::MatchClosed;
    Id match;
};

struct ClosedAck
{
    static constexpr Type Message = Type::ClosedAck;
    Id match;
};

struct LobbySynced
{
    static constexpr Type Message = Type::LobbySynced;
};

struct QueryActive
{
    static constexpr Type Message = Type::QueryActive;
};

struct GameRoster
{
    static constexpr Type Message = Type::GameRoster;
    RoutedRoster entry;
    uint16_t slot;
    uint8_t committed;
};

struct SnapshotEnd
{
    static constexpr Type Message = Type::SnapshotEnd;
};

struct RewardEntry
{
    char name[NAME_SIZE];
    int16_t token;
};

struct Reward
{
    static constexpr Type Message = Type::Reward;
    Id id;
    uint16_t lobby;
    int64_t completedAt;
    uint8_t slots;
    std::array<RewardEntry, 4> players;
};

struct RewardAck
{
    static constexpr Type Message = Type::RewardAck;
    Id id;
};
#pragma pack(pop)

static_assert(sizeof(Header) == 4);
static_assert(sizeof(Roster) == 33 + 4 * (NAME_SIZE + sizeof(ModelCustomize) + sizeof(Id)));
static_assert(sizeof(Reward) == 27 + 4 * (NAME_SIZE + sizeof(int16_t)));
static_assert(sizeof(Roster) + sizeof(Header) <= MaxFrame);

template<class T>
std::vector<char> Encode(const T& _packet)
{
    static_assert(std::is_trivially_copyable_v<T> && sizeof(Header) + sizeof(T) <= MaxFrame);
    const Header header{static_cast<uint16_t>(sizeof(Header) + sizeof(T)), FrameVersion, T::Message};
    std::vector<char> bytes(header.size);
    std::memcpy(bytes.data(), &header, sizeof(header));
    std::memcpy(bytes.data() + sizeof(header), &_packet, sizeof(T));

    return bytes;
}

template<class T>
std::optional<T> Read(Type _type, std::span<const char> _body)
{
    static_assert(std::is_trivially_copyable_v<T>);
    if (_type != T::Message || _body.size() != sizeof(T))
        return std::nullopt;

    T packet{};
    std::memcpy(&packet, _body.data(), sizeof(T));

    return packet;
}

inline bool ValidName(const char (&_name)[NAME_SIZE])
{
    return _name[0] != '\0' && std::memchr(_name, 0, NAME_SIZE);
}

inline bool ValidRosterName(const char (&_name)[NAME_SIZE], uint8_t _slots)
{
#if defined(LOCAL_TEST) && !defined(WITH_DATABASE)
    // 타이틀에서 직접 입장하는 로컬 테스트는 로비 로그인 이전의 빈 이름을 사용한다.
    if ((_slots == 1 || _slots == 8) && _name[0] == '\0')
        return true;
#else
    (void)_slots;
#endif

    return ValidName(_name);
}
}
