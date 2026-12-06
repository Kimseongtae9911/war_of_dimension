#pragma once

#include <Protocol/Peer.h>
#include <memory>
#include <string>
#include <vector>

namespace wod::matchmaking
{
enum class RedisStage : uint8_t { None, Preparing, Committing, Admittable };
enum class RedisOperation : uint8_t { Load, Create, Commit, Admit, Close };
enum class RedisStatus : uint8_t { Applied, Collision, Conflict, Unavailable, Invalid };

struct RedisMatchRecord
{
    peer::RoutedRoster m_roster{};
    peer::Id m_gameBoot{};
    uint16_t m_game = 0;
    uint16_t m_slot = 0xffff;
    RedisStage m_stage = RedisStage::None;
};

struct RedisMatchResult
{
    peer::Id m_id{};
    RedisOperation m_operation = RedisOperation::Load;
    RedisStatus m_status = RedisStatus::Unavailable;
    std::vector<RedisMatchRecord> m_active;
};

class RedisMatchStore
{
  public:
    static std::unique_ptr<RedisMatchStore> FromEnvironment();
    ~RedisMatchStore();

    bool Submit(RedisOperation _operation, const RedisMatchRecord& _record = {});
    std::vector<RedisMatchResult> TakeResults();
    bool Ready() const;
    void Stop();

  private:
    struct Worker;
    explicit RedisMatchStore(uint16_t _port, std::string _pool, std::string _epoch);
    std::unique_ptr<Worker> m_worker;
};

peer::RoutedRoster WithoutTickets(peer::RoutedRoster _packet);
}
