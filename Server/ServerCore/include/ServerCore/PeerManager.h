#pragma once

#include <Protocol/Peer.h>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace wod::core
{
// These endpoints are loopback-only. The caller starts the worker after local initialization.
struct PeerConfig
{
    peer::Role m_role;
    uint16_t m_instance;
    uint16_t m_listener;
    std::vector<uint16_t> m_targets;
    bool m_databaseRewards = false;
    peer::PublicEndpoint m_publicEndpoint;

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
    struct Outbound
    {
        PeerConnection m_peer;
        std::vector<char> m_frame;
    };

    void Dispatch();
    bool Read(Link& _link);
    bool Handle(Link& _link, peer::Type _type, std::span<const char> _body);
    bool Write(Link& _link);
    void Queue(Link& _link, std::vector<char> _frame);
    void Disconnect(Link& _link);
    void PublishStatus(Link& _link, std::chrono::steady_clock::time_point _now, const peer::Status& _status);
    bool ValidEndpoint(const peer::PublicEndpoint& _endpoint, peer::Role _role) const;

    const PeerConfig m_config;
    const peer::Id m_boot;
    MessageHandler m_message;
    StateHandler m_state;
    PulseHandler m_pulse;
    std::vector<std::unique_ptr<Link>> m_links;
    std::vector<Target> m_targets;
    std::mutex m_outboundMutex;
    std::deque<Outbound> m_outbound;
    std::mutex m_statusMutex;
    peer::Status m_localStatus;
    uintptr_t m_listener = ~uintptr_t{0};
    uint64_t m_nextGeneration = 0;
    std::atomic_bool m_stopping = false;
};
}
