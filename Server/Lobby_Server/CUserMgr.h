#pragma once
#include "AccountOwners.h"
#include "VisibilityCells.h"
#include "CPacketSender.h"

namespace wod_server
{

class CUserMgr : public TSingleton<CUserMgr>
{
  public:
    bool Initialize() override;
    bool Release() override;

    void MakeClientObject(int _key)
    {
        m_clients.insert({_key, new CClient});
    }

    void InitializeClient(int _index, const std::string& _ip);
    void DisconnectClient(int _key);
    void ClientReset(int _index);
    bool ClaimAccount(const std::string& _name, CClient* _client);
    void ReleaseAccount(CClient* _client);
    void PublishBalance(const std::string& _name, const PlayerInfo& _balance);

    bool RegisterClientToChannel(CClient* _client);
    bool ChangeChannel(int _curChannel, int _changeChannel, CClient* _client);
    void UpdateVisibilityPosition(CClient* _client);
    void QueueVisibilityUpdate(CClient* _client);
    std::string VisibilityStatsJson() const;

    void ClearWorkQueues()
    {
        for (auto& entry : m_clients)
            entry.second->ClearWorkQueue();

        for (auto& channel : m_visibilityChannels)
            channel->m_workQueue.Clear();
    }

    CClient* GetClient(int _id)
    {
        return m_clients.at(_id);
    }

    const concurrency::concurrent_unordered_map<int, CClient*>& GetAllClient() const
    {
        return m_clients;
    }

    // 채널 소유 callback 또는 전역 배타 구간에서만 사용한다. span을 비동기 작업에 보관하지 않는다.
    std::span<CClient* const> GetChannelClients(int _channel) const
    {
        return m_channelClient.at(_channel);
    }

  private:
    struct ChannelVisibility
    {
        explicit ChannelVisibility(int _channel, int _capacity, float _distance) : m_cells(_capacity, _distance), m_movementBatch(_capacity)
        {
            m_workQueue.SetChannel(_channel);
        }

        VisibilityCells m_cells;
        CPacketSender::MovementBatch m_movementBatch;
        LobbyDispatcher::SessionWorkQueue m_workQueue;
        bool m_queued = false;
    };

    void FlushVisibility(int _channel);
    void RemoveFromViews(CClient* _client);
    AccountOwners m_accountOwners;
    std::vector<std::unique_ptr<ChannelVisibility>> m_visibilityChannels;
    std::atomic_uint64_t m_visibilityBatches = 0;
    std::atomic_uint64_t m_visibilityPlayers = 0;
    std::atomic_uint64_t m_visibilityCellQueries = 0;
    std::atomic_uint64_t m_visibilityCandidates = 0;
    std::atomic_uint64_t m_visibilityPairChecks = 0;
    concurrency::concurrent_unordered_map<int, CClient*> m_clients;

    std::mutex m_channelLock;
    std::vector<std::vector<CClient*>> m_channelClient = std::vector<std::vector<CClient*>>(CHANNEL_NUM, std::vector<CClient*>(LOBBY_CHANNEL_CAPACITY, nullptr));
};

}
