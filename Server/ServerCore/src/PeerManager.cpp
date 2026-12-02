#include <ServerCore/Net.h>
#include <ServerCore/PeerManager.h>
#include <algorithm>
#include <bcrypt.h>
#include <charconv>
#include <cstdlib>
#include <string_view>
#include <thread>
#include <utility>

#pragma comment(lib, "Bcrypt.lib")

namespace wod::core
{
namespace
{
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr size_t MaxLinks = 32;
constexpr size_t MaxQueuedFrames = 256;
constexpr auto HandshakeTimeout = 3s;
constexpr auto PingInterval = 2s;
constexpr auto HeartbeatTimeout = 6s;
constexpr auto StatusInterval = 2s;
constexpr auto StatusTimeout = 6s;

std::string Environment(const char* _name)
{
    char value[512]{};
    const auto size = GetEnvironmentVariableA(_name, value, sizeof(value));
    if (size >= sizeof(value))
        throw std::invalid_argument(std::string(_name) + " is too long");

    return std::string(value, size);
}

uint16_t ReadPort(std::string_view _value, const char* _name)
{
    unsigned int port = 0;
    const auto end = _value.data() + _value.size();
    const auto [ptr, error] = std::from_chars(_value.data(), end, port);
    if (error != std::errc{} || ptr != end || port < 1024 || port > UINT16_MAX)
        throw std::invalid_argument(std::string("Invalid port in ") + _name);

    return static_cast<uint16_t>(port);
}

uint16_t Port(const char* _name, uint16_t _fallback)
{
    const auto value = Environment(_name);

    return value.empty() ? _fallback : ReadPort(value, _name);
}

sockaddr_in Loopback(uint16_t _port)
{
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(_port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    return address;
}

void MakeNonblocking(SOCKET _socket)
{
    u_long nonblocking = 1;
    if (ioctlsocket(_socket, FIONBIO, &nonblocking) != 0)
        throw SocketError("peer nonblocking", WSAGetLastError());

    const BOOL noDelay = TRUE;
    if (setsockopt(_socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay)) != 0)
        throw SocketError("peer TCP_NODELAY", WSAGetLastError());
}

}

struct PeerManager::Target
{
    uint16_t m_port;
    Link* m_link = nullptr;
    Clock::time_point m_retry{};
    std::chrono::milliseconds m_backoff{100};

    void Retry()
    {
        m_link = nullptr;
        m_retry = Clock::now() + m_backoff;
        m_backoff = (std::min)(m_backoff * 2, 3000ms);
    }
};

struct PeerManager::Link
{
    ~Link()
    {
        if (m_socket != INVALID_SOCKET)
            closesocket(m_socket);
    }

    SOCKET m_socket = INVALID_SOCKET;
    Target* m_target = nullptr;
    PeerConnection m_peer{};
    bool m_connecting = false;
    bool m_negotiated = false;
    bool m_closed = false;
    uint8_t m_version = 0;
    Clock::time_point m_deadline = Clock::now() + HandshakeTimeout;
    Clock::time_point m_nextPing{};
    Clock::time_point m_nextStatus{};
    Clock::time_point m_statusDeadline{};
    uint64_t m_nextNonce = 0;
    uint64_t m_pingPending = 0;
    uint64_t m_sentStatusSequence = 0;
    uint64_t m_sentStatusRevision = 0;
    std::optional<peer::Status> m_remoteStatus;
    bool m_statusExpired = false;
    std::vector<char> m_input;
    std::deque<std::vector<char>> m_output;
    size_t m_offset = 0;
};

PeerConfig PeerConfig::Load(peer::Role _role)
{
    const bool lobby = _role == peer::Role::Lobby;
    const auto listener = Port("WOD_PEER_PORT", peer::DefaultPort);
    PeerConfig config{_role, lobby ? Port("WOD_LOBBY_PORT", LOBBY_PORT) : Port("WOD_GAME_PORT", GAME_PORT),
                      static_cast<uint16_t>(lobby ? listener : 0), {}};
    auto advertised = Environment("WOD_PEER_PUBLIC_ADDRESS");
    if (advertised.empty())
        advertised = "127.0.0.1";

    if (advertised.size() >= config.m_publicEndpoint.address.size())
        throw std::invalid_argument("Invalid WOD_PEER_PUBLIC_ADDRESS");

    std::ranges::copy(advertised, config.m_publicEndpoint.address.begin());
    config.m_publicEndpoint.port = config.m_instance;
    if (lobby)
        return config;

    const auto value = Environment("WOD_LOBBY_PEERS");
    std::string_view remaining = value;
    if (remaining.empty())
        config.m_targets.push_back(listener);

    while (!remaining.empty())
    {
        const auto comma = remaining.find(',');
        const auto port = ReadPort(remaining.substr(0, comma), "WOD_LOBBY_PEERS");
        if (config.m_targets.size() >= MaxLinks || std::ranges::find(config.m_targets, port) != config.m_targets.end())
            throw std::invalid_argument("Too many or duplicate WOD_LOBBY_PEERS");

        config.m_targets.push_back(port);
        if (comma == std::string_view::npos)
            break;

        remaining.remove_prefix(comma + 1);
        if (remaining.empty())
            throw std::invalid_argument("Empty WOD_LOBBY_PEERS endpoint");
    }

    return config;
}

peer::Id NewPeerId()
{
    peer::Id id;
    if (BCryptGenRandom(nullptr, id.bytes.data(), static_cast<ULONG>(id.bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0 || !id)
        throw std::runtime_error("Could not generate peer ID");

    return id;
}

std::string PeerIdText(const peer::Id& _id)
{
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    text.reserve(_id.bytes.size() * 2);
    for (const auto byte : _id.bytes)
    {
        text.push_back(digits[byte >> 4]);
        text.push_back(digits[byte & 15]);
    }

    return text;
}

uint64_t PeerUtcMilliseconds()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}

PeerManager::PeerManager(PeerConfig _config, MessageHandler _message, StateHandler _state, PulseHandler _pulse)
    : m_config(std::move(_config)), m_boot(NewPeerId()), m_message(std::move(_message)), m_state(std::move(_state)), m_pulse(std::move(_pulse))
{
    if (!ValidEndpoint(m_config.m_publicEndpoint, m_config.m_role))
        throw std::invalid_argument("Invalid peer public endpoint");

    m_localStatus.endpoint = m_config.m_publicEndpoint;
    for (const auto port : m_config.m_targets)
        m_targets.push_back({port});

    if (!m_config.m_listener)
        return;

    Link listener;
    listener.m_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener.m_socket == INVALID_SOCKET)
        throw SocketError("peer socket", WSAGetLastError());

    MakeNonblocking(listener.m_socket);
    const BOOL exclusive = TRUE;
    if (setsockopt(listener.m_socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) != 0)
        throw SocketError("peer exclusive address", WSAGetLastError());

    const auto address = Loopback(m_config.m_listener);
    if (bind(listener.m_socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 || listen(listener.m_socket, SOMAXCONN) != 0)
        throw SocketError("peer listen", WSAGetLastError());

    m_listener = std::exchange(listener.m_socket, INVALID_SOCKET);
}

PeerManager::~PeerManager()
{
    m_links.clear();
    if (m_listener != INVALID_SOCKET)
        closesocket(m_listener);
}

void PeerManager::Stop()
{
    m_stopping = true;
}

void PeerManager::Publish(peer::ServiceState _state, uint16_t _freeSlots)
{
    std::lock_guard lock(m_statusMutex);
    if (m_localStatus.state == peer::ServiceState::Draining)
        return;

    if (m_localStatus.state == _state && m_localStatus.freeSlots == _freeSlots)
        return;

    m_localStatus.state = _state;
    m_localStatus.freeSlots = _freeSlots;
    ++m_localStatus.sequence;
}

bool PeerManager::ValidEndpoint(const peer::PublicEndpoint& _endpoint, peer::Role _role) const
{
    if (!_endpoint.port)
        return _role != peer::Role::Lobby && _role != peer::Role::Game &&
            std::ranges::all_of(_endpoint.address, [](char _ch) { return _ch == 0; });

    const auto end = std::ranges::find(_endpoint.address, '\0');
    if (end == _endpoint.address.end() || !std::ranges::all_of(end, _endpoint.address.end(), [](char _ch) { return _ch == 0; }))
        return false;

    IN_ADDR address{};

    return inet_pton(AF_INET, _endpoint.address.data(), &address) == 1 &&
        address.s_addr != htonl(INADDR_ANY) && address.s_addr != htonl(INADDR_BROADCAST);
}

void PeerManager::PublishStatus(Link& _link, Clock::time_point _now, const peer::Status& _status)
{
    if (_now < _link.m_nextStatus && _link.m_sentStatusRevision == _status.sequence)
        return;

    _link.m_sentStatusRevision = _status.sequence;
    _link.m_nextStatus = _now + StatusInterval;
    auto frame = _status;
    frame.sequence = ++_link.m_sentStatusSequence;
    Queue(_link, peer::Encode(frame));
}

bool PeerManager::Send(const PeerConnection& _peer, std::vector<char> _frame)
{
    std::lock_guard lock(m_outboundMutex);
    if (m_stopping || m_outbound.size() >= MaxQueuedFrames)
        return false;

    m_outbound.push_back({_peer, std::move(_frame)});

    return true;
}

void PeerManager::Dispatch()
{
    std::deque<Outbound> pending;
    {
        std::lock_guard lock(m_outboundMutex);
        pending.swap(m_outbound);
    }
    for (auto& frame : pending)
    {
        const auto link = std::ranges::find_if(m_links, [&](const auto& _link) {
            return _link->m_remoteStatus && !_link->m_closed && _link->m_peer == frame.m_peer;
        });
        if (link != m_links.end())
            Queue(**link, std::move(frame.m_frame));
    }
}

void PeerManager::Queue(Link& _link, std::vector<char> _frame)
{
    if (_link.m_output.size() >= MaxQueuedFrames)
    {
        Disconnect(_link);
        return;
    }

    _link.m_output.push_back(std::move(_frame));
}

void PeerManager::Disconnect(Link& _link)
{
    if (std::exchange(_link.m_closed, true))
        return;

    if (_link.m_target)
        _link.m_target->Retry();

    if (_link.m_remoteStatus && !m_stopping)
        m_state(_link.m_peer, std::nullopt);
}

bool PeerManager::Handle(Link& _link, peer::Type _type, std::span<const char> _body)
{
    if (!_link.m_negotiated)
    {
        if (!_link.m_version)
        {
            const auto hello = peer::Read<peer::Hello>(_type, _body);
            const auto expected = m_config.m_role == peer::Role::Lobby ? peer::Role::Game : peer::Role::Lobby;
            if (!hello || hello->role != expected || !hello->instance || !hello->boot ||
                hello->databaseRewards != static_cast<uint8_t>(m_config.m_databaseRewards) ||
                !hello->minVersion || hello->minVersion > peer::Version || hello->maxVersion < peer::Version)
                return false;

            for (const auto& other : m_links)
            {
                if (other->m_version && !other->m_closed && other->m_peer.m_role == hello->role && other->m_peer.m_instance == hello->instance)
                    return false;
            }

            _link.m_peer = {hello->instance, hello->boot, ++m_nextGeneration, hello->role};
            _link.m_version = peer::Version;
            Queue(_link, peer::Encode(peer::HelloAck{hello->boot, _link.m_version}));

            return true;
        }

        const auto ack = peer::Read<peer::HelloAck>(_type, _body);
        if (!ack || ack->version != _link.m_version || ack->remoteBoot != m_boot)
            return false;

        _link.m_negotiated = true;
        _link.m_deadline = Clock::now() + HeartbeatTimeout;
        _link.m_nextPing = Clock::now() + PingInterval;

        return true;
    }

    if (const auto ping = peer::Read<peer::Ping>(_type, _body))
    {
        if (!ping->nonce)
            return false;

        Queue(_link, peer::Encode(peer::Pong{ping->nonce}));

        return true;
    }

    if (const auto pong = peer::Read<peer::Pong>(_type, _body))
    {
        if (!_link.m_pingPending || _link.m_pingPending != pong->nonce)
            return false;

        _link.m_pingPending = 0;
        _link.m_deadline = Clock::now() + HeartbeatTimeout;

        return true;
    }

    if (const auto status = peer::Read<peer::Status>(_type, _body))
    {
        if (!status->sequence || status->state > peer::ServiceState::Draining ||
            !ValidEndpoint(status->endpoint, _link.m_peer.m_role) ||
            (status->state != peer::ServiceState::Ready && status->freeSlots))
            return false;

        const auto& previous = _link.m_remoteStatus;
        if (previous && (status->sequence <= previous->sequence || status->endpoint != previous->endpoint))
            return false;

        const bool changed = !previous || _link.m_statusExpired || previous->state != status->state || previous->freeSlots != status->freeSlots;
        _link.m_remoteStatus = status;
        _link.m_statusExpired = false;
        _link.m_statusDeadline = Clock::now() + StatusTimeout;
        if (_link.m_target)
            _link.m_target->m_backoff = 100ms;

        if (changed)
            m_state(_link.m_peer, status);

        return true;
    }

    if (!_link.m_remoteStatus || _type < peer::Type::RegisterRoster)
        return false;

    return m_message(_link.m_peer, _type, _body);
}

bool PeerManager::Read(Link& _link)
{
    std::array<char, 4096> buffer;
    const int count = recv(_link.m_socket, buffer.data(), static_cast<int>(buffer.size()), 0);
    if (count <= 0)
        return count == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK;

    _link.m_input.insert(_link.m_input.end(), buffer.begin(), buffer.begin() + count);
    size_t offset = 0;
    while (_link.m_input.size() - offset >= sizeof(peer::Header))
    {
        peer::Header header{};
        std::memcpy(&header, _link.m_input.data() + offset, sizeof(header));
        if (header.size < sizeof(header) || header.size > peer::MaxFrame || header.version != peer::FrameVersion)
            return false;

        if (_link.m_input.size() - offset < header.size)
            break;

        if (!Handle(_link, header.type, {_link.m_input.data() + offset + sizeof(header), header.size - sizeof(header)}))
            return false;

        offset += header.size;
    }

    _link.m_input.erase(_link.m_input.begin(), _link.m_input.begin() + offset);

    return true;
}

bool PeerManager::Write(Link& _link)
{
    while (!_link.m_output.empty())
    {
        const auto& frame = _link.m_output.front();
        const int count = send(_link.m_socket, frame.data() + _link.m_offset, static_cast<int>(frame.size() - _link.m_offset), 0);
        if (count <= 0)
            return count == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK;

        _link.m_offset += count;
        if (_link.m_offset == frame.size())
        {
            _link.m_output.pop_front();
            _link.m_offset = 0;
        }
    }

    return true;
}

void PeerManager::Run()
{
    const auto hello = peer::Encode(peer::Hello{m_config.m_role, m_config.m_instance, m_boot, static_cast<uint8_t>(m_config.m_databaseRewards)});
    auto nextPulse = Clock::now();
    std::vector<WSAPOLLFD> poll;
    poll.reserve(MaxLinks + 1);
    while (!m_stopping)
    {
        const auto now = Clock::now();
        if (m_pulse && now >= nextPulse)
        {
            nextPulse = now + 100ms;
            m_pulse();
        }
        for (auto& target : m_targets)
        {
            if (target.m_link || now < target.m_retry)
                continue;

            auto link = std::make_unique<Link>();
            link->m_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (link->m_socket == INVALID_SOCKET)
            {
                target.Retry();
                continue;
            }

            MakeNonblocking(link->m_socket);
            const auto address = Loopback(target.m_port);
            link->m_connecting = connect(link->m_socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR;
            if (link->m_connecting && WSAGetLastError() != WSAEWOULDBLOCK)
            {
                target.Retry();
                continue;
            }

            Queue(*link, hello);
            link->m_target = &target;
            target.m_link = link.get();
            m_links.push_back(std::move(link));
        }

        peer::Status status;
        {
            std::lock_guard lock(m_statusMutex);
            status = m_localStatus;
        }
        for (auto& link : m_links)
        {
            if (now >= link->m_deadline)
            {
                Disconnect(*link);
                continue;
            }
            if (!link->m_negotiated)
                continue;

            PublishStatus(*link, now, status);
            if (now >= link->m_nextPing && !link->m_pingPending)
            {
                link->m_pingPending = ++link->m_nextNonce;
                Queue(*link, peer::Encode(peer::Ping{link->m_pingPending}));
                link->m_nextPing = now + PingInterval;
            }
            if (link->m_remoteStatus && !link->m_statusExpired && now >= link->m_statusDeadline)
            {
                link->m_statusExpired = true;
                auto expired = *link->m_remoteStatus;
                expired.state = peer::ServiceState::NotReady;
                expired.freeSlots = 0;
                m_state(link->m_peer, expired);
            }
        }

        Dispatch();
        std::erase_if(m_links, [](const auto& _link) { return _link->m_closed; });

        poll.clear();
        const size_t listeners = m_listener != INVALID_SOCKET ? 1 : 0;
        if (listeners)
            poll.push_back({m_listener, POLLRDNORM, 0});

        for (const auto& link : m_links)
        {
            const short events = link->m_connecting || !link->m_output.empty() ? POLLRDNORM | POLLWRNORM : POLLRDNORM;
            poll.push_back({link->m_socket, events, 0});
        }

        if (poll.empty())
        {
            std::this_thread::sleep_for(10ms);
            continue;
        }

        if (WSAPoll(poll.data(), static_cast<ULONG>(poll.size()), 10) == SOCKET_ERROR)
            throw SocketError("peer poll", WSAGetLastError());

        for (size_t i = 0; i < m_links.size(); ++i)
        {
            auto& link = *m_links[i];
            const auto events = poll[i + listeners].revents;
            if (events & (POLLERR | POLLHUP | POLLNVAL))
            {
                Disconnect(link);
                continue;
            }

            if (link.m_connecting && (events & POLLWRNORM))
                link.m_connecting = false;

            if (!link.m_connecting &&
                (((events & POLLRDNORM) && !Read(link)) || ((events & POLLWRNORM) && !Write(link))))
                Disconnect(link);
        }

        if (listeners && (poll.front().revents & POLLRDNORM))
        {
            auto link = std::make_unique<Link>();
            link->m_socket = accept(m_listener, nullptr, nullptr);
            if (link->m_socket != INVALID_SOCKET && m_links.size() < MaxLinks)
            {
                MakeNonblocking(link->m_socket);
                Queue(*link, hello);
                m_links.push_back(std::move(link));
            }
        }
    }

    m_links.clear();
}
}
