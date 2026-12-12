#include <ServerCore/Net.h>
#include <ServerCore/PeerManager.h>
#include "RedisMatchStore.h"
#include "MatchQueue.h"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <thread>

namespace wod::matchmaking
{
namespace
{
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr size_t MaxJobs = 256;
constexpr size_t MaxActive = 8192;
constexpr size_t RecordSize = sizeof(peer::RoutedRoster) + sizeof(peer::Id) + 5;
constexpr size_t MatchIdSize = 32;
constexpr size_t MaxReply = 1 + (RecordSize + MatchIdSize) * MaxActive;

// All scripts return a single RESP bulk string. Validate types before mutating keys.
constexpr std::string_view Ledger = R"lua(
local function valid(k, t)
    local kind = redis.call('TYPE', k).ok
    return kind == 'none' or kind == t
end
local op, schema, id, row, previous, identity, limit = unpack(ARGV)
if redis.call('GET', KEYS[1]) ~= schema then return 'I' end
if op == 'health' then return 'A' end
if not valid(KEYS[2], 'hash') or not valid(KEYS[3], 'hash') then return 'I' end
if op == 'load' then
    local count = redis.call('HLEN', KEYS[2])
    if count > tonumber(limit) or redis.call('HLEN', KEYS[3]) ~= count * 4 then return 'I' end
    local rows = redis.call('HGETALL', KEYS[2])
    -- The caller supplies the packed record layout. Check the same snapshot returned to the worker.
    local width, first, stride, size = tonumber(ARGV[8]), tonumber(ARGV[9]), tonumber(ARGV[10]), tonumber(ARGV[11])
    for i = 1, #rows, 2 do
        local match, record = rows[i], rows[i + 1]
        if #match ~= 32 or #record ~= width then return 'I' end
        for seat = 0, 3 do
            local pos = first + seat * stride
            local name = string.match(string.sub(record, pos, pos + size - 1), '^([^%z]+)%z')
            if not name then return 'I' end
            local account = string.gsub(name, '[A-Z]', string.lower)
            if redis.call('HGET', KEYS[3], account) ~= match then return 'I' end
        end
    end
    return 'A' .. table.concat(rows)
end
if not valid(KEYS[4], 'string') then return 'I' end
local stored = redis.call('HGET', KEYS[2], id)
local closed = redis.call('GET', KEYS[4])
local function owns()
    for i = 8, 11 do
        if redis.call('HGET', KEYS[3], ARGV[i]) ~= id then return false end
    end
    return true
end
if op == 'create' then
    if closed then return 'D' end
    if stored then
        if stored == row and owns() then return 'A' end
        if string.sub(stored, 4) == identity then return 'I' end
        return 'D'
    end
    if redis.call('HLEN', KEYS[2]) >= tonumber(limit) then return 'C' end
    for i = 8, 11 do
        if redis.call('HEXISTS', KEYS[3], ARGV[i]) == 1 then return 'C' end
    end
    redis.call('HSET', KEYS[2], id, row)
    for i = 8, 11 do redis.call('HSET', KEYS[3], ARGV[i], id) end
    return 'A'
end
if op == 'close' then
    if not stored then
        if closed == identity then return 'A' end
        return 'I'
    end
    if string.sub(stored, 4) ~= identity or not owns() then return 'I' end
    redis.call('SET', KEYS[4], identity, 'EX', 86400)
    redis.call('HDEL', KEYS[2], id)
    for i = 8, 11 do redis.call('HDEL', KEYS[3], ARGV[i]) end
    return 'A'
end
if closed or not stored or not owns() then return 'I' end
if stored == row then return 'A' end
if stored ~= previous then return 'I' end
redis.call('HSET', KEYS[2], id, row)
return 'A'
)lua";

std::string Environment(const char* _name)
{
    char buffer[128]{};
    const DWORD size = GetEnvironmentVariableA(_name, buffer, sizeof(buffer));
    if (size >= sizeof(buffer))
        throw std::invalid_argument(std::string(_name) + " exceeds maximum length");

    return {buffer, size};
}

bool ValidLabel(std::string_view _label)
{
    return !_label.empty() && std::ranges::all_of(_label, [](char _ch) {
        return (_ch >= '0' && _ch <= '9') || (_ch >= 'a' && _ch <= 'z') || (_ch >= 'A' && _ch <= 'Z') || _ch == '-' || _ch == '_';
    });
}

template<class T> void Append(std::string& _bytes, const T& _value)
{
    _bytes.append(reinterpret_cast<const char*>(&_value), sizeof(_value));
}

std::string RecordBytes(const RedisMatchRecord& _record)
{
    std::string bytes;
    bytes.reserve(RecordSize);
    Append(bytes, _record.m_stage);
    Append(bytes, _record.m_slot);
    Append(bytes, _record.m_game);
    Append(bytes, _record.m_gameBoot);
    Append(bytes, WithoutTickets(_record.m_roster));

    return bytes;
}

std::optional<RedisMatchRecord> DecodeRecord(std::string_view _bytes)
{
    if (_bytes.size() != RecordSize)
        return {};

    RedisMatchRecord record;
    auto read = [&_bytes](auto& _value) {
        std::memcpy(&_value, _bytes.data(), sizeof(_value));
        _bytes.remove_prefix(sizeof(_value));
    };
    read(record.m_stage);
    read(record.m_slot);
    read(record.m_game);
    read(record.m_gameBoot);
    read(record.m_roster);
    if (record.m_stage < RedisStage::Preparing || record.m_stage > RedisStage::Admittable ||
        (record.m_stage == RedisStage::Preparing) != (record.m_slot == 0xffff) ||
        !record.m_game || !record.m_gameBoot || !record.m_roster.roster.id || record.m_roster.roster.slots != 15)
        return {};

    for (size_t i = 0; i < 4; ++i)
    {
        const auto& origin = record.m_roster.origins[i];
        const auto& player = record.m_roster.roster.players[i];
        if (!origin.lobby || !origin.boot || !origin.request || !peer::ValidName(player.name) || player.ticket)
            return {};
    }

    return record;
}

class RedisConnection
{
  public:
    ~RedisConnection() { Disconnect(); }

    void Disconnect()
    {
        if (m_socket != INVALID_SOCKET)
            closesocket(std::exchange(m_socket, INVALID_SOCKET));
    }

    std::string Exchange(uint16_t _port, const std::vector<std::string_view>& _arguments)
    {
        if (m_socket == INVALID_SOCKET)
            Connect(_port);

        m_deadline = Clock::now() + 1s;
        std::string request = "*" + std::to_string(_arguments.size()) + "\r\n";
        for (auto arg : _arguments)
        {
            request += "$" + std::to_string(arg.size()) + "\r\n";
            request.append(arg).append("\r\n");
        }

        const char* data = request.data();
        auto remaining = static_cast<int>(request.size());
        while (remaining)
        {
            Wait(true);
            const int sent = send(m_socket, data, remaining, 0);
            if (sent < 0 && WSAGetLastError() == WSAEWOULDBLOCK)
                continue;

            if (sent <= 0)
                throw std::runtime_error("Redis send failed");

            data += sent;
            remaining -= sent;
        }

        char first = 0;
        Receive(&first, 1);
        if (first == '-')
        {
            // Read only the error code. Closing the connection discards the remaining text.
            std::string code;
            while (code.size() < 32)
            {
                char ch = 0;
                Receive(&ch, 1);
                if (ch == ' ' || ch == '\r')
                    break;

                code.push_back(ch);
            }

            Disconnect();
            if (code == "LOADING" || code == "TRYAGAIN" || code == "BUSY" || code == "CLUSTERDOWN" || code == "MASTERDOWN")
                throw std::runtime_error("Temporary Redis error");

            return "I";
        }

        if (first != '$')
            throw std::runtime_error("Unexpected Redis response type");

        char length[16]{};
        size_t used = 0;
        for (; used < sizeof(length); ++used)
        {
            Receive(length + used, 1);
            if (length[used] == '\r')
                break;
        }

        unsigned size = 0;
        const auto [end, error] = std::from_chars(length, length + used, size);
        char newline = 0;
        Receive(&newline, 1);
        if (error != std::errc{} || end != length + used || used == sizeof(length) || newline != '\n' || !size || size > MaxReply)
            throw std::runtime_error("Invalid Redis response length");

        std::string reply(size, '\0');
        Receive(reply.data(), static_cast<int>(size));
        char trailer[2]{};
        Receive(trailer, 2);
        if (trailer[0] != '\r' || trailer[1] != '\n')
            throw std::runtime_error("Invalid Redis response terminator");

        return reply;
    }

  private:
    SOCKET m_socket = INVALID_SOCKET;
    Clock::time_point m_deadline{};

    void Wait(bool _write)
    {
        const auto remaining = std::chrono::duration_cast<std::chrono::microseconds>(m_deadline - Clock::now()).count();
        if (remaining <= 0)
            throw std::runtime_error("Redis timeout");

        timeval wait{static_cast<long>(remaining / 1000000), static_cast<long>(remaining % 1000000)};
        fd_set sockets{}, errors{};
        FD_SET(m_socket, &sockets);
        FD_SET(m_socket, &errors);
        const int result = select(0, _write ? nullptr : &sockets, _write ? &sockets : nullptr, &errors, &wait);
        if (result <= 0 || FD_ISSET(m_socket, &errors))
            throw std::runtime_error("Redis socket wait failed");
    }

    void Connect(uint16_t _port)
    {
        m_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        u_long nonblocking = 1;
        const BOOL noDelay = TRUE;
        if (m_socket == INVALID_SOCKET || ioctlsocket(m_socket, FIONBIO, &nonblocking) ||
            setsockopt(m_socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay)))
            throw std::runtime_error("Redis socket initialization failed");

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(_port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(m_socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0)
            return;

        if (WSAGetLastError() != WSAEWOULDBLOCK)
            throw std::runtime_error("Redis connect failed");

        m_deadline = Clock::now() + 2s;
        Wait(true);
        int error = 0;
        int size = sizeof(error);
        if (getsockopt(m_socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) || error)
            throw std::runtime_error("Redis connect failed");
    }

    void Receive(char* _buffer, int _bytes)
    {
        while (_bytes)
        {
            Wait(false);
            const int received = recv(m_socket, _buffer, _bytes, 0);
            if (received < 0 && WSAGetLastError() == WSAEWOULDBLOCK)
                continue;

            if (received <= 0)
                throw std::runtime_error("Redis receive failed");

            _buffer += received;
            _bytes -= received;
        }
    }
};
}

peer::RoutedRoster WithoutTickets(peer::RoutedRoster _packet)
{
    for (auto& player : _packet.roster.players)
        player.ticket = {};

    return _packet;
}

struct RedisMatchStore::Worker
{
    struct Job
    {
        RedisOperation m_operation = RedisOperation::Load;
        RedisMatchRecord m_record{};
    };

    const uint16_t m_port;
    const std::string m_prefix;
    const std::string m_epoch;
    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<Job> m_jobs;
    std::vector<RedisMatchResult> m_results;
    size_t m_outstanding = 0;
    std::atomic_bool m_ready = false;
    bool m_stop = false;
    std::thread m_thread;

    Worker(uint16_t _port, std::string _pool, std::string _epoch)
        : m_port(_port), m_prefix("wod:{" + _pool + "}:"), m_epoch("1:" + _epoch), m_thread([this] { Run(); }) {}

    ~Worker()
    {
        Stop();
        m_thread.join();
    }

    void Stop()
    {
        {
            std::lock_guard lock(m_mutex);
            m_stop = true;
            m_ready = false;
        }

        m_wake.notify_one();
    }

    RedisMatchResult Execute(RedisConnection& _connection, const Job* _job) const
    {
        const RedisMatchRecord empty{};
        const auto& record = _job ? _job->m_record : empty;
        const auto id = core::PeerIdText(record.m_roster.roster.id);
        const auto marker = m_prefix + "schema", matches = m_prefix + "matches", accounts = m_prefix + "accounts", closed = m_prefix + "closed:" + id;
        const auto limit = std::to_string(MaxActive);
        RedisMatchResult result;
        result.m_id = record.m_roster.roster.id;
        result.m_operation = _job ? _job->m_operation : RedisOperation::Load;
        constexpr std::array names{"load", "create", "commit", "admit", "close"};
        const std::string_view operation = _job ? names[static_cast<size_t>(result.m_operation)] : "health";
        auto target = record;
        auto previous = record;
        if (result.m_operation == RedisOperation::Create)
        {
            target.m_stage = RedisStage::Preparing;
            target.m_slot = 0xffff;
        }
        else if (result.m_operation == RedisOperation::Commit)
        {
            target.m_stage = RedisStage::Committing;
            previous.m_stage = RedisStage::Preparing;
            previous.m_slot = 0xffff;
        }
        else if (result.m_operation == RedisOperation::Admit)
        {
            target.m_stage = RedisStage::Admittable;
            previous.m_stage = RedisStage::Committing;
        }

        const auto row = RecordBytes(target), old = RecordBytes(previous);
        const std::string_view identity = std::string_view(row).substr(3);
        std::array<std::string, 4> keys;
        std::vector<std::string_view> args{"EVAL", Ledger, "4", marker, matches, accounts, closed, operation, m_epoch, id, row, old, identity, limit};
        if (_job && result.m_operation == RedisOperation::Load)
        {
            constexpr size_t firstName = RecordSize - sizeof(peer::RoutedRoster) + offsetof(peer::RoutedRoster, roster) + offsetof(peer::Roster, players) + offsetof(peer::Participant, name);
            keys = {std::to_string(RecordSize), std::to_string(firstName + 1), std::to_string(sizeof(peer::Participant)), std::to_string(NAME_SIZE)};
            args.insert(args.end(), keys.begin(), keys.end());
        }
        else if (_job)
        {
            for (size_t i = 0; i < keys.size(); ++i)
            {
                keys[i] = Account(record.m_roster.roster.players[i].name);
                args.push_back(keys[i]);
            }
        }

        const auto reply = _connection.Exchange(m_port, args);
        switch (reply.front())
        {
        case 'A': result.m_status = RedisStatus::Applied; break;
        case 'D': result.m_status = RedisStatus::Collision; break;
        case 'C': result.m_status = RedisStatus::Conflict; break;
        default: result.m_status = RedisStatus::Invalid; break;
        }

        if (_job && result.m_operation == RedisOperation::Load && result.m_status == RedisStatus::Applied)
        {
            std::string_view rows(reply);
            rows.remove_prefix(1);
            while (!rows.empty())
            {
                const auto key = rows.substr(0, MatchIdSize);
                const auto decoded = DecodeRecord(rows.substr(key.size(), RecordSize));
                if (!decoded || key != core::PeerIdText(decoded->m_roster.roster.id))
                {
                    result.m_status = RedisStatus::Invalid;
                    result.m_active.clear();
                    break;
                }

                result.m_active.push_back(*decoded);
                rows.remove_prefix(MatchIdSize + RecordSize);
            }
        }

        return result;
    }

    void Run()
    {
        RedisConnection connection;
        auto retry = Clock::now();
        auto backoff = 250ms;
        for (;;)
        {
            std::optional<Job> job;
            {
                std::unique_lock lock(m_mutex);
                m_wake.wait_until(lock, retry, [this] { return m_stop || (m_ready && !m_jobs.empty()); });
                if (m_stop)
                    return;

                if (m_ready && !m_jobs.empty())
                {
                    job = m_jobs.front();
                    m_jobs.pop_front();
                }
            }

            RedisMatchResult result;
            if (job)
            {
                result.m_operation = job->m_operation;
                result.m_id = job->m_record.m_roster.roster.id;
            }

            try
            {
                result = Execute(connection, job ? &*job : nullptr);
            }
            catch (const std::runtime_error&)
            {
                connection.Disconnect();
            }

            const bool invalid = job && result.m_status == RedisStatus::Invalid;
            const bool ready = result.m_status == RedisStatus::Applied || result.m_status == RedisStatus::Conflict || result.m_status == RedisStatus::Collision;
            if (ready)
            {
                retry = Clock::now() + 1s;
                backoff = 250ms;
            }
            else
            {
                retry = Clock::now() + backoff;
                backoff = (std::min)(backoff * 2, 5000ms);
            }

            {
                std::lock_guard lock(m_mutex);
                if (m_stop)
                    return;

                m_ready = ready;
                if (job)
                    m_results.push_back(std::move(result));
            }

            if (invalid)
                return;
        }
    }
};

std::unique_ptr<RedisMatchStore> RedisMatchStore::FromEnvironment()
{
    const auto portText = Environment("WOD_REDIS_PORT");
    const auto pool = Environment("WOD_REDIS_POOL");
    const auto epoch = Environment("WOD_REDIS_EPOCH");
    if (portText.empty() && pool.empty() && epoch.empty())
        return {};

#if !defined(LOCAL_TEST) || defined(WITH_DATABASE)
    throw std::invalid_argument("Loopback Redis matchmaking requires LOCAL_TEST without WITH_DATABASE");
#endif
    unsigned port = 0;
    const auto [end, error] = std::from_chars(portText.data(), portText.data() + portText.size(), port);
    if (error != std::errc{} || end != portText.data() + portText.size() || !port || port > UINT16_MAX || !ValidLabel(pool) || !ValidLabel(epoch))
        throw std::invalid_argument("Redis requires WOD_REDIS_PORT, WOD_REDIS_POOL and WOD_REDIS_EPOCH");

    return std::unique_ptr<RedisMatchStore>(new RedisMatchStore(static_cast<uint16_t>(port), pool, epoch));
}

RedisMatchStore::RedisMatchStore(uint16_t _port, std::string _pool, std::string _epoch)
    : m_worker(std::make_unique<Worker>(_port, std::move(_pool), std::move(_epoch))) {}

RedisMatchStore::~RedisMatchStore() = default;

bool RedisMatchStore::Ready() const { return m_worker->m_ready; }

void RedisMatchStore::Stop() { m_worker->Stop(); }

bool RedisMatchStore::Submit(RedisOperation _operation, const RedisMatchRecord& _record)
{
    {
        std::lock_guard lock(m_worker->m_mutex);
        if (m_worker->m_stop || !m_worker->m_ready || m_worker->m_outstanding == MaxJobs)
            return false;

        m_worker->m_jobs.push_back({_operation, _record});
        ++m_worker->m_outstanding;
    }

    m_worker->m_wake.notify_one();

    return true;
}

std::vector<RedisMatchResult> RedisMatchStore::TakeResults()
{
    std::vector<RedisMatchResult> results;
    const std::lock_guard lock(m_worker->m_mutex);
    results.swap(m_worker->m_results);
    m_worker->m_outstanding -= results.size();

    return results;
}
}
