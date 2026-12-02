#pragma once

namespace wod_server
{
struct UserDataFromLobby;
class CMatch
{
    enum class ESceneType
    {
        Connecting,
        ReadyScene,
        LoadingScene,
        GameScene,
        ResultScene,
        Closing
    };

  public:
    CMatch()
    {
    }

    ~CMatch()
    {
    }

    //Connecting
    void ConnectUpdate(int _matchNum);
    void ClientConnect(const CS_LOGIN_PACKET* _packet, const UserDataFromLobby& _data, std::shared_ptr<CClient> _client);

    //ReadyScene
    void RegisterClient(int _matchID, int _id)
    {
        m_clientid[_matchID] = _id;
    }

    bool IsAllReady()
    {
        return std::ranges::all_of(m_clientReady, [](bool _ready) {
            return _ready;
        });
    }

    bool IsLoadComplete()
    {
        return std::ranges::all_of(m_clientLoading, [](bool _ready) {
            return _ready;
        });
    }

    void ReadyUpdate(int _matchNum);
    void SetReady(const CS_READY_PACKET *_packet);
    void SelectSkill(const CS_SKILL_SELECT_PACKET *_packet, std::shared_ptr<CClient> _client);
    void SelectJob(const CS_JOB_SELECT_PACKET *_packet, std::shared_ptr<CClient> _client);
    void SelectStat(const CS_STAT_SELECT_PACKET *_packet, std::shared_ptr<CClient> _client);

    //Loading
    void LoadComplete(const CS_LOAD_COMPLETE_PACKET *_packet, int _id)
    {
        m_clientLoading[_id] = true;
    }

    void LoadingUpdate(int _matchNum);

    //InGame
    void TeleportStart(std::shared_ptr<CClient> _client);
    void UseItem(const CS_USE_ITEM_PACKET *_packet, std::shared_ptr<CClient> _client);
    void InGameUpdate(int _matchNum);

    void Update();
    void PublishTelemetry(int _matchNum, TimePoint _now, bool _finished = false);

    void ObserveNpcActivation(int _id)
    {
        if (_id >= 0 && _id < MAX_MINION)
            m_minionSpawns[_id].store(0);
    }

    void ResetAdmission();
    bool RequiresAbort(uint8_t _participants, uint8_t _disconnected) const;
    bool StartSolo();
    bool StartClosing();
    bool AllowsGameplay() const { return m_sceneType < ESceneType::ResultScene; }

    uint64_t BeginGeneration() { return ++m_generation; }
    uint64_t Generation() const { return m_generation.load(); }

    template <typename Func> bool WithGeneration(uint64_t _generation, Func&& _f)
    {
        std::lock_guard lock(m_execution);
        if (!_generation || _generation != m_generation)
            return false;

        std::invoke(std::forward<Func>(_f));

        return true;
    }

    template <typename Func> void PushJob(Func&& _f)
    {
        m_jobQueue.PushJob(std::forward<Func>(_f));
    }

    const std::array<int, MAX_PLAYER>& GetClientIds() const
    {
        return m_clientid;
    }

  private:
    std::array<int, MAX_PLAYER> m_clientid = {-1, -1, -1, -1};
    std::array<bool, MAX_PLAYER> m_clientReady = {false, false, false, false};
    std::array<bool, MAX_PLAYER> m_clientLoading = {false, false, false, false};
    ESceneType m_sceneType = ESceneType::Connecting;
    JobQueue m_jobQueue{wod::core::JobBudget::Snapshot};
    std::mutex m_execution;
    std::atomic_uint64_t m_generation = 0;

    float m_readyTime = 120.f;
    TimePoint m_updateTime = {};
    TimePoint m_lastGoldUpdateTime = {};
    TimePoint m_lastPlayerHeal = {};
    TimePoint m_lastMinionRespawn = {};
    std::atomic<int64_t> m_lastObservation = 0;
    std::array<std::atomic<int64_t>, MAX_MINION> m_minionSpawns = {};
};

}
