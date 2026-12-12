#include <ServerCore/Net.h>
#include <ServerCore/PeerManager.h>
#include "PeerTls.h"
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
constexpr size_t MaxQueuedBytes = 256 * 1024;
constexpr size_t MaxControlFrames = 32;
constexpr auto ConnectTimeout = 2s;
constexpr auto HandshakeTimeout = 3s;
constexpr auto PingInterval = 2s;
constexpr auto HeartbeatTimeout = 6s;
constexpr auto StatusInterval = 2s;
constexpr auto StatusTimeout = 6s;

std::string Environment(const char* _name)
{
    const auto capacity = GetEnvironmentVariableA(_name, nullptr, 0);
    if (!capacity)
        return {};

    std::string value(capacity, '\0');
    const auto size = GetEnvironmentVariableA(_name, value.data(), capacity);
    if (size >= capacity)
        throw std::invalid_argument(std::string(_name) + " changed during startup");

    value.resize(size);

    return value;
}

uint16_t Number(std::string_view _value, const char* _name, unsigned _min, unsigned _max = UINT16_MAX)
{
    unsigned int number = 0;
    const auto end = _value.data() + _value.size();
    const auto [ptr, error] = std::from_chars(_value.data(), end, number);
    if (error != std::errc{} || ptr != end || number < _min || number > _max)
        throw std::invalid_argument(std::string("Invalid number in ") + _name);

    return static_cast<uint16_t>(number);
}

uint16_t Port(const char* _name, uint16_t _fallback)
{
    const auto value = Environment(_name);

    return value.empty() ? _fallback : Number(value, _name, 1024);
}

sockaddr_in NativeAddress(const PeerAddress& _peer)
{
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(_peer.m_port);
    if (inet_pton(AF_INET, _peer.m_ipv4.c_str(), &address.sin_addr) != 1 ||
        address.sin_addr.s_addr == htonl(INADDR_ANY) || address.sin_addr.s_addr == htonl(INADDR_BROADCAST) ||
        IN_MULTICAST(ntohl(address.sin_addr.s_addr)))
        throw std::invalid_argument("Invalid peer IPv4 endpoint");

    return address;
}

std::pair<std::string_view, std::string_view> Split(std::string_view _value, char _delimiter, const char* _name)
{
    const auto index = _value.find(_delimiter);
    if (index == 0 || index == std::string_view::npos || index + 1 == _value.size())
        throw std::invalid_argument(std::string("Invalid entry in ") + _name);

    return {_value.substr(0, index), _value.substr(index + 1)};
}

template<class Func> void ReadList(std::string_view _value, Func&& _f)
{
    while (!_value.empty())
    {
        const auto index = _value.find(',');
        _f(_value.substr(0, index));
        if (index == std::string_view::npos)
            return;

        _value.remove_prefix(index + 1);
        if (_value.empty())
            throw std::invalid_argument("Empty peer configuration entry");
    }
}

PeerAddress ReadAddress(std::string_view _text, const char* _name)
{
    const auto [address, port] = Split(_text, ':', _name);
    PeerAddress result{std::string(address), Number(port, _name, 1024)};
    NativeAddress(result);

    return result;
}

PeerKey ReadPeerKey(std::string_view _text, const char* _name)
{
    const auto [role, instance] = Split(_text, ':', _name);

    return {static_cast<peer::Role>(Number(role, _name, 1, UINT8_MAX)), Number(instance, _name, 1)};
}

PeerCertificatePin ReadPin(std::string_view _text)
{
    PeerCertificatePin pin{};
    if (_text.size() != pin.size() * 2)
        throw std::invalid_argument("Peer certificate fingerprint must contain 64 hexadecimal digits");

    for (size_t i = 0; i < pin.size(); ++i)
    {
        const auto* begin = _text.data() + i * 2;
        const auto [ptr, error] = std::from_chars(begin, begin + 2, pin[i], 16);
        if (error != std::errc{} || ptr != begin + 2)
            throw std::invalid_argument("Invalid peer certificate fingerprint");
    }

    return pin;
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

// Only the peer thread consumes the signal. Concurrent producers coalesce on m_polling.
struct PeerManager::WakeSignal
{
    SOCKET m_socket = INVALID_SOCKET;

    ~WakeSignal()
    {
        if (m_socket != INVALID_SOCKET)
            closesocket(m_socket);
    }

    void Open()
    {
        auto address = NativeAddress({"127.0.0.1", 0});
        int length = sizeof(address);
        u_long nonblocking = 1;
        const BOOL exclusive = TRUE;
        m_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (m_socket == INVALID_SOCKET ||
            setsockopt(m_socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) != 0 ||
            bind(m_socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
            getsockname(m_socket, reinterpret_cast<sockaddr*>(&address), &length) != 0 ||
            connect(m_socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
            ioctlsocket(m_socket, FIONBIO, &nonblocking) != 0)
            throw SocketError("peer wake socket", WSAGetLastError());
    }

    void Notify() const
    {
        // If the socket buffer is full the reader is already signalled. Poll also has a bounded timeout.
        send(m_socket, "w", 1, 0);
    }

    void Drain() const
    {
        char signal;
        while (recv(m_socket, &signal, 1, 0) > 0)
        {
        }
    }
};

struct PeerManager::Target
{
    Target(PeerTargetConfig _config, bool _secure)
        : m_config(std::move(_config)), m_secure(_secure), m_backoff(InitialDelay()) {}

    PeerTargetConfig m_config;
    const bool m_secure;
    Link* m_link = nullptr;
    Clock::time_point m_retry{};
    std::chrono::milliseconds m_backoff;

    std::chrono::milliseconds InitialDelay() const { return m_secure ? 500ms : 100ms; }

    void Retry()
    {
        m_link = nullptr;
        auto delay = m_backoff;
        if (m_secure)
        {
            uint32_t jitter = 0;
            if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&jitter), sizeof(jitter), BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0)
                delay = m_backoff / 2 + std::chrono::milliseconds(jitter % (m_backoff.count() / 2 + 1));
        }

        m_retry = Clock::now() + delay;
        m_backoff = (std::min)(m_backoff * 2, m_secure ? 30000ms : 3000ms);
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
    std::unique_ptr<PeerTlsStream> m_tls;
    bool m_sentHello = false;
    bool m_connecting = false;
    bool m_negotiated = false;
    bool m_closed = false;
    uint8_t m_version = 0;
    Clock::time_point m_deadline = Clock::now() + HandshakeTimeout;
    Clock::time_point m_nextPing{};
    Clock::time_point m_nextStatus{};
    Clock::time_point m_statusDeadline{};
    Clock::time_point m_negotiatedAt{};
    uint64_t m_nextNonce = 0;
    uint64_t m_pingPending = 0;
    uint64_t m_sentStatusSequence = 0;
    uint64_t m_sentStatusRevision = 0;
    std::optional<peer::Status> m_remoteStatus;
    bool m_statusExpired = false;
    std::vector<char> m_input;
    std::deque<std::vector<char>> m_controls;
    std::deque<std::vector<char>> m_messages;
    std::deque<std::vector<char>> m_output;
    size_t m_offset = 0;
    size_t m_sendingMessageBytes = 0;
};

PeerConfig PeerConfig::Load(peer::Role _role)
{
    const bool lobby = _role == peer::Role::Lobby;
    const bool game = _role == peer::Role::Game;
    const uint16_t clientPort = lobby ? Port("WOD_LOBBY_PORT", LOBBY_PORT) : game ? Port("WOD_GAME_PORT", GAME_PORT) : 0;
    const auto matchPort = Port("WOD_MATCH_PORT", 8913);
    const auto instance = Environment("WOD_PEER_INSTANCE");
    const auto localPin = Environment("WOD_PEER_CERT_SHA256");
    const auto allowed = Environment("WOD_PEER_ALLOWED");
    const auto targets = Environment("WOD_PEER_TARGETS");
    const auto listener = Environment("WOD_PEER_LISTEN");
    const bool tls = !localPin.empty() || !allowed.empty() || !targets.empty() || !listener.empty();
    PeerConfig config{};
    config.m_role = _role;
    config.m_databaseRewards = (lobby || game) && Environment("WOD_DB_MODE") == "odbc";
    config.m_legacyMatch = Environment("WOD_MATCH_LEGACY") == "1";
    config.m_instance = instance.empty() ? (_role == peer::Role::Match ? matchPort : clientPort) : Number(instance, "WOD_PEER_INSTANCE", 1);
    if (!config.m_instance)
        throw std::invalid_argument("WOD_PEER_INSTANCE is required");

    auto advertised = Environment("WOD_PEER_PUBLIC_ADDRESS");
    if (tls && clientPort && advertised.empty())
        throw std::invalid_argument("WOD_PEER_PUBLIC_ADDRESS is required in TLS mode");

    if (!tls && clientPort && advertised.empty())
        advertised = "127.0.0.1";

    if (advertised.size() >= config.m_publicEndpoint.address.size())
        throw std::invalid_argument("Invalid WOD_PEER_PUBLIC_ADDRESS");

    std::ranges::copy(advertised, config.m_publicEndpoint.address.begin());
    config.m_publicEndpoint.port = clientPort;
    if (tls)
    {
        if (localPin.empty() || allowed.empty() || instance.empty() || (listener.empty() && targets.empty()))
            throw std::invalid_argument("TLS requires a certificate, allowed peers, an instance, and at least one peer address");

        config.m_certificate = ReadPin(localPin);
        if (!listener.empty())
            config.m_listener = ReadAddress(listener, "WOD_PEER_LISTEN");

        std::map<PeerCertificatePin, PeerKey> pins;
        ReadList(allowed, [&](std::string_view _entry) {
            const auto [identity, digest] = Split(_entry, '@', "WOD_PEER_ALLOWED");
            const auto key = ReadPeerKey(identity, "WOD_PEER_ALLOWED");
            const auto pin = ReadPin(digest);
            if (key == PeerKey{_role, config.m_instance} || pin == *config.m_certificate ||
                !pins.emplace(pin, key).second || pins.size() > MaxLinks * 2)
                throw std::invalid_argument("Invalid or duplicate allowed peer certificate");

            config.m_allowed[key].push_back(pin);
        });
        ReadList(targets, [&](std::string_view _entry) {
            const auto [identity, address] = Split(_entry, '@', "WOD_PEER_TARGETS");
            const auto key = ReadPeerKey(identity, "WOD_PEER_TARGETS");
            if (!config.m_allowed.contains(key) || config.m_targets.size() >= MaxLinks ||
                std::ranges::any_of(config.m_targets, [key](const auto& _target) { return _target.m_expected == key; }))
                throw std::invalid_argument("Peer target has a missing or duplicate identity");

            config.m_targets.push_back({ReadAddress(address, "WOD_PEER_TARGETS"), key});
        });
        if (!config.m_legacyMatch && (lobby || game))
        {
            const auto matchIdentity = [](const auto& _item) { return _item.first.m_role == peer::Role::Match; };
            const auto matchTarget = [](const auto& _target) { return _target.m_expected && _target.m_expected->m_role == peer::Role::Match; };
            if (std::ranges::count_if(config.m_allowed, matchIdentity) != 1 || std::ranges::count_if(config.m_targets, matchTarget) != 1)
                throw std::invalid_argument("A matchmaking pool requires one authenticated Match target");
        }

    }
    else
    {
#if !defined(LOCAL_TEST) || defined(WITH_DATABASE)
        if (Environment("WOD_PEER_LOCAL") != "1")
            throw std::invalid_argument("Peer TLS configuration is required. WOD_PEER_LOCAL=1 enables isolated loopback development");
#endif
        if (!lobby && !game && _role != peer::Role::Match)
            throw std::invalid_argument("Additional peer roles require configured TLS peers");

        const auto listenerPort = Port("WOD_PEER_PORT", peer::DefaultPort);
        config.m_loopbackRole = lobby ? peer::Role::Game : peer::Role::Lobby;
        if (_role == peer::Role::Match)
        {
            config.m_listener = PeerAddress{"127.0.0.1", matchPort};
            return config;
        }

        if (!config.m_legacyMatch)
            config.m_targets.push_back({{"127.0.0.1", matchPort}, PeerKey{peer::Role::Match, matchPort}});

        if (lobby)
        {
            config.m_listener = PeerAddress{"127.0.0.1", listenerPort};
            return config;
        }

        const auto loopbackTargets = Environment("WOD_LOBBY_PEERS");
        if (loopbackTargets.empty())
            config.m_targets.push_back({{"127.0.0.1", listenerPort}, {}});

        ReadList(loopbackTargets, [&](std::string_view _entry) {
            const auto port = Number(_entry, "WOD_LOBBY_PEERS", 1024);
            if (config.m_targets.size() >= MaxLinks ||
                std::ranges::any_of(config.m_targets, [port](const auto& _target) { return _target.m_address.m_port == port; }))
                throw std::invalid_argument("Too many or duplicate WOD_LOBBY_PEERS");

            config.m_targets.push_back({{"127.0.0.1", port}, {}});
        });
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

    if (m_config.m_certificate)
    {
        m_tlsCredentials = std::make_unique<PeerTlsCredentials>(*m_config.m_certificate,
            m_config.m_listener.has_value(), !m_config.m_targets.empty());
    }
    else if (!m_config.m_loopbackRole || (m_config.m_listener && m_config.m_listener->m_ipv4 != "127.0.0.1") ||
        std::ranges::any_of(m_config.m_targets, [](const auto& _target) { return _target.m_address.m_ipv4 != "127.0.0.1"; }))
    {
        throw std::invalid_argument("Plain peer connections are limited to the loopback development profile");
    }

    m_wake = std::make_unique<WakeSignal>();
    m_wake->Open();
    m_localStatus.endpoint = m_config.m_publicEndpoint;
    for (const auto& target : m_config.m_targets)
        m_targets.emplace_back(target, m_tlsCredentials != nullptr);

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

    const auto address = NativeAddress(*m_config.m_listener);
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
    if (m_polling.exchange(false))
        m_wake->Notify();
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

bool PeerManager::StartLink(Link& _link)
{
    if (!m_tlsCredentials)
    {
        SendHello(_link);
        return true;
    }

    std::vector<PeerCertificatePin> pins;
    if (_link.m_target)
    {
        if (!_link.m_target->m_config.m_expected)
            return false;

        pins = m_config.m_allowed.at(*_link.m_target->m_config.m_expected);
    }
    else
    {
        for (const auto& [key, expectedPins] : m_config.m_allowed)
        {
            if (std::ranges::none_of(m_targets, [key](const auto& _target) { return _target.m_config.m_expected == key; }))
                pins.insert(pins.end(), expectedPins.begin(), expectedPins.end());
        }
    }

    if (pins.empty())
        return false;

    _link.m_tls = std::make_unique<PeerTlsStream>(*m_tlsCredentials, !_link.m_target, std::move(pins));

    return _link.m_tls->Start(_link.m_output);
}

void PeerManager::SendHello(Link& _link)
{
    const uint8_t version = m_config.m_legacyMatch ? 2 : peer::Version;
    const peer::Hello hello{m_config.m_role, m_config.m_instance, m_boot, static_cast<uint8_t>(m_config.m_databaseRewards), version, version};
    Queue(_link, peer::Encode(hello));
    _link.m_sentHello = true;
}

bool PeerManager::Authorize(const Link& _link, const peer::Hello& _hello) const
{
    const PeerKey key{_hello.role, _hello.instance};
    if (!key.m_instance || !static_cast<uint8_t>(key.m_role) || key == PeerKey{m_config.m_role, m_config.m_instance})
        return false;

    const bool sharesRewards = (m_config.m_role == peer::Role::Lobby && key.m_role == peer::Role::Game) ||
        (m_config.m_role == peer::Role::Game && key.m_role == peer::Role::Lobby);
    if (_hello.databaseRewards > 1 || (sharesRewards && _hello.databaseRewards != static_cast<uint8_t>(m_config.m_databaseRewards)))
        return false;

    if (!_link.m_tls)
    {
        if (_link.m_target && _link.m_target->m_config.m_expected)
            return _link.m_target->m_config.m_expected == key;

        if (m_config.m_role == peer::Role::Match)
            return key.m_role == peer::Role::Lobby || key.m_role == peer::Role::Game;

        return m_config.m_loopbackRole == key.m_role;
    }

    if (_link.m_target && _link.m_target->m_config.m_expected != key)
        return false;

    const auto allowed = m_config.m_allowed.find(key);

    return allowed != m_config.m_allowed.end() &&
        std::ranges::find(allowed->second, _link.m_tls->RemotePin()) != allowed->second.end();
}

bool PeerManager::Send(const PeerConnection& _peer, std::vector<char> _frame)
{
    if (_frame.size() < sizeof(peer::Header) || _frame.size() > peer::MaxFrame)
        return false;

    peer::Header header{};
    std::memcpy(&header, _frame.data(), sizeof(header));
    if (header.version != peer::FrameVersion || header.size != _frame.size() || header.type < peer::Type::RegisterRoster)
        return false;

    std::unique_lock lock(m_outboundMutex);
    const auto found = m_outboundBudgets.find(_peer.m_generation);
    if (m_stopping || found == m_outboundBudgets.end() || found->second.m_peer != _peer)
        return false;

    auto& budget = found->second;
    const auto bytes = _frame.size();
    if (budget.m_frames >= MaxQueuedFrames || bytes > MaxQueuedBytes - budget.m_bytes)
        return false;

    m_outbound.push_back({_peer, std::move(_frame)});
    ++budget.m_frames;
    budget.m_bytes += bytes;
    const bool wake = m_polling.exchange(false);
    lock.unlock();
    if (wake)
        m_wake->Notify();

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
            (*link)->m_messages.push_back(std::move(frame.m_frame));
    }
}

void PeerManager::Queue(Link& _link, std::vector<char> _frame)
{
    if (_link.m_controls.size() >= MaxControlFrames)
    {
        Disconnect(_link);
        return;
    }

    _link.m_controls.push_back(std::move(_frame));
}

void PeerManager::Disconnect(Link& _link)
{
    if (std::exchange(_link.m_closed, true))
        return;

    if (_link.m_target)
        _link.m_target->Retry();

    if (_link.m_remoteStatus)
    {
        {
            std::lock_guard lock(m_outboundMutex);
            m_outboundBudgets.erase(_link.m_peer.m_generation);
        }
        if (!m_stopping)
            m_state(_link.m_peer, std::nullopt);
    }
}

bool PeerManager::Handle(Link& _link, peer::Type _type, std::span<const char> _body)
{
    if (!_link.m_negotiated)
    {
        if (!_link.m_version)
        {
            const uint8_t version = m_config.m_legacyMatch ? 2 : peer::Version;
            const auto hello = peer::Read<peer::Hello>(_type, _body);
            if (!hello || !hello->boot || !Authorize(_link, *hello) ||
                !hello->minVersion || hello->minVersion > version || hello->maxVersion < version)
                return false;

            for (const auto& other : m_links)
            {
                if (other->m_version && !other->m_closed && other->m_peer.m_role == hello->role && other->m_peer.m_instance == hello->instance)
                    return false;
            }

            _link.m_peer = {hello->instance, hello->boot, ++m_nextGeneration, hello->role};
            _link.m_version = version;
            Queue(_link, peer::Encode(peer::HelloAck{hello->boot, _link.m_version}));

            return true;
        }

        const auto ack = peer::Read<peer::HelloAck>(_type, _body);
        if (!ack || ack->version != _link.m_version || ack->remoteBoot != m_boot)
            return false;

        _link.m_negotiated = true;
        _link.m_negotiatedAt = Clock::now();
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

        if (!previous)
        {
            std::lock_guard lock(m_outboundMutex);
            m_outboundBudgets.emplace(_link.m_peer.m_generation, OutboundBudget{_link.m_peer});
        }

        const bool changed = !previous || _link.m_statusExpired || previous->state != status->state || previous->freeSlots != status->freeSlots;
        _link.m_remoteStatus = status;
        _link.m_statusExpired = false;
        _link.m_statusDeadline = Clock::now() + StatusTimeout;
        if (_link.m_target && Clock::now() - _link.m_negotiatedAt >= 10s)
            _link.m_target->m_backoff = _link.m_target->InitialDelay();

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

    if (_link.m_tls)
    {
        if (!_link.m_tls->Receive({buffer.data(), static_cast<size_t>(count)}, _link.m_input, _link.m_output))
            return false;

        if (_link.m_tls->Ready() && !_link.m_sentHello)
            SendHello(_link);
    }
    else
    {
        _link.m_input.insert(_link.m_input.end(), buffer.begin(), buffer.begin() + count);
    }
    size_t offset = 0;
    while (_link.m_input.size() - offset >= sizeof(peer::Header))
    {
        peer::Header header{};
        std::memcpy(&header, _link.m_input.data() + offset, sizeof(header));
        if (header.size < sizeof(header) || header.size > peer::MaxFrame || header.version != peer::FrameVersion)
            return false;

        if (_link.m_input.size() - offset < header.size)
            break;

        if (!Handle(_link, header.type, {_link.m_input.data() + offset + sizeof(header), header.size - sizeof(header)}) || _link.m_closed)
            return false;

        offset += header.size;
    }

    _link.m_input.erase(_link.m_input.begin(), _link.m_input.begin() + offset);

    return true;
}

bool PeerManager::Write(Link& _link)
{
    for (size_t submitted = 0; submitted < MaxControlFrames;)
    {
        if (_link.m_output.empty())
        {
            const bool control = !_link.m_controls.empty();
            auto& pending = control ? _link.m_controls : _link.m_messages;
            if (pending.empty())
                return true;

            auto plain = std::move(pending.front());
            pending.pop_front();
            _link.m_sendingMessageBytes = control ? 0 : plain.size();
            auto wire = _link.m_tls ? _link.m_tls->Encrypt(plain) : std::move(plain);
            if (wire.empty())
                return false;

            _link.m_output.push_back(std::move(wire));
        }

        const auto& frame = _link.m_output.front();
        const int count = send(_link.m_socket, frame.data() + _link.m_offset, static_cast<int>(frame.size() - _link.m_offset), 0);
        if (count <= 0)
            return count == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK;

        _link.m_offset += count;
        if (_link.m_offset == frame.size())
        {
            _link.m_output.pop_front();
            _link.m_offset = 0;
            ++submitted;
            if (_link.m_sendingMessageBytes)
            {
                std::lock_guard lock(m_outboundMutex);
                auto& budget = m_outboundBudgets.at(_link.m_peer.m_generation);
                --budget.m_frames;
                budget.m_bytes -= std::exchange(_link.m_sendingMessageBytes, 0);
            }
        }
    }

    return true;
}

void PeerManager::Run()
{
    auto nextPulse = Clock::now();
    std::vector<WSAPOLLFD> poll;
    poll.reserve(MaxLinks + 2);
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
            const auto address = NativeAddress(target.m_config.m_address);
            link->m_connecting = connect(link->m_socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR;
            if (link->m_connecting && WSAGetLastError() != WSAEWOULDBLOCK)
            {
                target.Retry();
                continue;
            }

            link->m_target = &target;
            if (link->m_connecting)
                link->m_deadline = now + ConnectTimeout;

            if (!StartLink(*link))
            {
                target.Retry();
                continue;
            }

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
            const bool outgoing = link->m_connecting || !link->m_output.empty() || !link->m_controls.empty() || !link->m_messages.empty();
            const short events = outgoing ? POLLRDNORM | POLLWRNORM : POLLRDNORM;
            poll.push_back({link->m_socket, events, 0});
        }

        poll.push_back({m_wake->m_socket, POLLRDNORM, 0});
        int timeout = 0;
        {
            std::lock_guard lock(m_outboundMutex);
            if (m_outbound.empty() && !m_stopping)
            {
                m_polling = true;
                timeout = 10;
            }
        }

        const int ready = WSAPoll(poll.data(), static_cast<ULONG>(poll.size()), timeout);
        m_polling = false;
        if (ready == SOCKET_ERROR)
            throw SocketError("peer poll", WSAGetLastError());

        if (poll.back().revents & POLLRDNORM)
            m_wake->Drain();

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
            {
                int error = 0;
                int length = sizeof(error);
                if (getsockopt(link.m_socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0 || error)
                {
                    Disconnect(link);
                    continue;
                }

                link.m_connecting = false;
                link.m_deadline = Clock::now() + HandshakeTimeout;
            }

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
                if (StartLink(*link))
                    m_links.push_back(std::move(link));
            }
        }
    }

    m_links.clear();
}
}
