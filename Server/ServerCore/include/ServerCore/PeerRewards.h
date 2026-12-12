#pragma once

#include <Protocol/Peer.h>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

namespace wod::core
{
bool ValidReward(const peer::Reward& _reward);
std::filesystem::path PeerStateDirectory(const wchar_t* _purpose, uint16_t _instance);

// A record becomes visible only after its complete contents are flushed.
class PeerRewardStore
{
  public:
    explicit PeerRewardStore(std::filesystem::path _directory);
    bool Record(const peer::Reward& _reward);
    bool Remove(const peer::Id& _id);
    std::vector<peer::Reward> Load();

  private:
    std::filesystem::path Path(const peer::Id& _id) const;
    const std::filesystem::path m_directory;
    std::mutex m_mutex;
};

class PeerRewardQueue
{
  public:
    void LoadLegacy(std::filesystem::path _directory);
    bool Enqueue(const peer::Reward& _reward);
    bool Acknowledge(const peer::Id& _id, uint16_t _lobby);
    void SendAvailable(const std::function<bool(const peer::Reward&)>& _send);
    size_t Clear();

  private:
    struct PendingReward
    {
        peer::Reward m_reward;
        bool m_legacyFile;
    };

    std::mutex m_mutex;
    std::map<peer::Id, PendingReward> m_pending;
    std::unique_ptr<PeerRewardStore> m_legacyStore;
    peer::Id m_lastSent;
};
}
