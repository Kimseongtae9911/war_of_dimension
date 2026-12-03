#pragma once

#include <Protocol/Peer.h>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace wod::core
{
struct PeerKey
{
    peer::Role m_role;
    uint16_t m_instance;

    auto operator<=>(const PeerKey&) const = default;
};

struct PeerAddress
{
    std::string m_ipv4;
    uint16_t m_port;
};

using PeerCertificatePin = std::array<uint8_t, 32>;

struct PeerTargetConfig
{
    PeerAddress m_address;
    std::optional<PeerKey> m_expected;
};

struct PeerConfig
{
    peer::Role m_role;
    uint16_t m_instance;
    std::optional<PeerAddress> m_listener;
    std::vector<PeerTargetConfig> m_targets;
    bool m_databaseRewards = false;
    bool m_legacyMatch = false;
    peer::PublicEndpoint m_publicEndpoint;
    std::optional<peer::Role> m_loopbackRole;
    std::optional<PeerCertificatePin> m_certificate;
    std::map<PeerKey, std::vector<PeerCertificatePin>> m_allowed;

    static PeerConfig Load(peer::Role _role);
};

struct PeerConnection
{
    uint16_t m_instance;
    peer::Id m_boot;
    uint64_t m_generation;
    peer::Role m_role;

    bool operator==(const PeerConnection&) const = default;
};

peer::Id NewPeerId();
std::string PeerIdText(const peer::Id& _id);
uint64_t PeerUtcMilliseconds();

class PeerTlsCredentials;

class PeerManager
{
  public:
    using MessageHandler = std::function<bool(const PeerConnection&, peer::Type, std::span<const char>)>;
    using StateHandler = std::function<void(const PeerConnection&, const std::optional<peer::Status>&)>;
    using PulseHandler = std::function<void()>;

    PeerManager(PeerConfig _config, MessageHandler _message, StateHandler _state, PulseHandler _pulse = {});
    ~PeerManager();
    PeerManager(const PeerManager&) = delete;
    PeerManager& operator=(const PeerManager&) = delete;

    void Run();
    void Stop();
    void Publish(peer::ServiceState _state, uint16_t _freeSlots = 0);
    bool Send(const PeerConnection& _peer, std::vector<char> _frame);

    uint16_t Instance() const { return m_config.m_instance; }

  private:
    struct Link;
    struct Target;
    struct WakeSignal;
    struct Outbound
    {
        PeerConnection m_peer;
        std::vector<char> m_frame;
    };
    struct OutboundBudget
    {
        PeerConnection m_peer;
        size_t m_frames = 0;
        size_t m_bytes = 0;
    };

    void Dispatch();
    bool Read(Link& _link);
    bool Handle(Link& _link, peer::Type _type, std::span<const char> _body);
    bool Write(Link& _link);
    void Queue(Link& _link, std::vector<char> _frame);
    void Disconnect(Link& _link);
    void PublishStatus(Link& _link, std::chrono::steady_clock::time_point _now, const peer::Status& _status);
    bool ValidEndpoint(const peer::PublicEndpoint& _endpoint, peer::Role _role) const;
    bool StartLink(Link& _link);
    void SendHello(Link& _link);
    bool Authorize(const Link& _link, const peer::Hello& _hello) const;

    const PeerConfig m_config;
    const peer::Id m_boot;
    std::unique_ptr<PeerTlsCredentials> m_tlsCredentials;
    MessageHandler m_message;
    StateHandler m_state;
    PulseHandler m_pulse;
    std::vector<std::unique_ptr<Link>> m_links;
    std::vector<Target> m_targets;
    std::unique_ptr<WakeSignal> m_wake;
    std::atomic_bool m_polling = false;
    std::mutex m_outboundMutex;
    std::deque<Outbound> m_outbound;
    std::map<uint64_t, OutboundBudget> m_outboundBudgets;
    std::mutex m_statusMutex;
    peer::Status m_localStatus;
    uintptr_t m_listener = ~uintptr_t{0};
    uint64_t m_nextGeneration = 0;
    std::atomic_bool m_stopping = false;
};
}
