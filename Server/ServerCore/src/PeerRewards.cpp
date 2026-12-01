#include <ServerCore/Net.h>
#include <ServerCore/PeerManager.h>
#include <ServerCore/PeerRewards.h>
#include <fstream>

namespace wod::core
{
namespace
{
std::filesystem::path EnvironmentPath(const wchar_t* _name)
{
    const auto size = GetEnvironmentVariableW(_name, nullptr, 0);
    if (!size)
        return {};

    std::wstring value(size, L'\0');
    const auto count = GetEnvironmentVariableW(_name, value.data(), size);
    if (!count || count >= size)
        throw std::runtime_error("Could not read peer state path");

    value.resize(count);

    return value;
}

std::optional<peer::Reward> ReadReward(const std::filesystem::path& _path)
{
    std::ifstream file(_path, std::ios::binary);
    peer::Reward reward{};
    if (!file.read(reinterpret_cast<char*>(&reward), sizeof(reward)) || file.peek() != std::char_traits<char>::eof() || !ValidReward(reward))
        return std::nullopt;

    return reward;
}
}

bool ValidReward(const peer::Reward& _reward)
{
    if (!_reward.id || !_reward.lobby || _reward.completedAt <= 0 || _reward.slots != 15)
        return false;

    for (size_t i = 0; i < _reward.players.size(); ++i)
    {
        const auto& player = _reward.players[i];
        if (!peer::ValidName(player.name) || player.token <= 0)
            return false;

        for (size_t j = 0; j < i; ++j)
        {
            if (std::strcmp(player.name, _reward.players[j].name) == 0)
                return false;
        }
    }

    return true;
}

std::filesystem::path PeerStateDirectory(const wchar_t* _purpose, uint16_t _instance)
{
    auto root = EnvironmentPath(L"WOD_PEER_STATE");
    if (root.empty())
    {
        root = EnvironmentPath(L"LOCALAPPDATA");
        if (root.empty())
            throw std::runtime_error("Set WOD_PEER_STATE or LOCALAPPDATA");

        root /= L"NewWod";
        root /= L"Peer";
    }

    return root / (std::wstring(_purpose) + L"-" + std::to_wstring(_instance));
}

PeerRewardStore::PeerRewardStore(std::filesystem::path _directory)
    : m_directory(std::move(_directory))
{
    std::filesystem::create_directories(m_directory);
}

std::filesystem::path PeerRewardStore::Path(const peer::Id& _id) const
{
    return m_directory / (PeerIdText(_id) + ".reward");
}

bool PeerRewardStore::Record(const peer::Reward& _reward)
{
    if (!ValidReward(_reward))
        return false;

    const auto path = Path(_reward.id);
    std::lock_guard lock(m_mutex);
    std::error_code error;
    if (std::filesystem::exists(path, error))
    {
        const auto existing = ReadReward(path);

        return existing && std::memcmp(&*existing, &_reward, sizeof(_reward)) == 0;
    }

    if (error)
        return false;

    auto temporary = path;
    temporary.replace_extension(L".tmp");
    const auto file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;

    DWORD written = 0;
    const bool saved = WriteFile(file, &_reward, sizeof(_reward), &written, nullptr) && written == sizeof(_reward) && FlushFileBuffers(file);
    CloseHandle(file);
    if (saved && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH))
        return true;

    DeleteFileW(temporary.c_str());

    return false;
}

bool PeerRewardStore::Remove(const peer::Id& _id)
{
    std::lock_guard lock(m_mutex);
    if (DeleteFileW(Path(_id).c_str()))
        return true;

    return GetLastError() == ERROR_FILE_NOT_FOUND;
}

std::vector<peer::Reward> PeerRewardStore::Load()
{
    std::lock_guard lock(m_mutex);
    std::vector<peer::Reward> rewards;
    for (const auto& entry : std::filesystem::directory_iterator(m_directory))
    {
        if (entry.path().extension() != L".reward")
            continue;

        const auto reward = ReadReward(entry.path());
        if (!reward || entry.path() != Path(reward->id))
            throw std::runtime_error("Invalid persisted peer reward");

        rewards.push_back(*reward);
    }

    return rewards;
}

void PeerRewardQueue::LoadLegacy(std::filesystem::path _directory)
{
    if (!std::filesystem::exists(_directory))
        return;

    auto store = std::make_unique<PeerRewardStore>(std::move(_directory));
    const auto rewards = store->Load();
    std::lock_guard lock(m_mutex);
    for (const auto& reward : rewards)
        m_pending.emplace(reward.id, PendingReward{reward, true});

    m_legacyStore = std::move(store);
}

bool PeerRewardQueue::Enqueue(const peer::Reward& _reward)
{
    if (!ValidReward(_reward))
        return false;

    std::lock_guard lock(m_mutex);
    const auto [entry, inserted] = m_pending.try_emplace(_reward.id, PendingReward{_reward, false});

    return inserted || std::memcmp(&entry->second.m_reward, &_reward, sizeof(_reward)) == 0;
}

bool PeerRewardQueue::Acknowledge(const peer::Id& _id, uint16_t _lobby)
{
    std::lock_guard lock(m_mutex);
    const auto found = m_pending.find(_id);
    if (found == m_pending.end() || found->second.m_reward.lobby != _lobby)
        return false;

    if (found->second.m_legacyFile && !m_legacyStore->Remove(_id))
        return false;

    m_pending.erase(found);

    return true;
}

void PeerRewardQueue::SendAvailable(const std::function<bool(const peer::Reward&)>& _send)
{
    std::lock_guard lock(m_mutex);
    constexpr size_t MaxSends = 32;
    size_t sent = 0;
    auto entry = m_pending.upper_bound(m_lastSent);
    for (size_t remaining = m_pending.size(); remaining != 0 && sent < MaxSends; --remaining)
    {
        if (entry == m_pending.end())
            entry = m_pending.begin();

        const auto& [id, pending] = *entry++;
        if (_send(pending.m_reward))
        {
            m_lastSent = id;
            ++sent;
        }
    }
}

size_t PeerRewardQueue::Clear()
{
    std::lock_guard lock(m_mutex);
    const auto count = m_pending.size();
    m_pending.clear();
    m_legacyStore.reset();
    m_lastSent = {};

    return count;
}
}
