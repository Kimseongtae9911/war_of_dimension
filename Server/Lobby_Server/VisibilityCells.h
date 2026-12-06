#pragma once
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace wod_server
{
// 채널 소유 작업 전용. Cell은 후보만 줄이고 실제 가시 거리는 호출자가 판정한다.
class VisibilityCells
{
  public:
    struct BatchStats
    {
        uint64_t m_players = 0;
        uint64_t m_cellQueries = 0;
        uint64_t m_candidates = 0;
    };

    explicit VisibilityCells(size_t _capacity, float _cellSize) : m_entries(_capacity), m_cellSize(_cellSize)
    {
        if (!std::isfinite(_cellSize) || _cellSize <= 0)
            throw std::invalid_argument("invalid visibility cell size");
    }

    void Update(int _slot, float _x, float _z)
    {
        assert(!m_processing);
        auto& entry = m_entries.at(_slot);
        const Cell cell{Coordinate(_x), Coordinate(_z)};
        if (entry.m_active && entry.m_cell == cell)
            return;

        if (entry.m_active)
            RemoveFromCell(_slot);

        auto& members = m_cells[cell].m_members;
        entry.m_cell = cell;
        entry.m_offset = members.size();
        entry.m_active = true;
        members.push_back(_slot);
    }

    void Remove(int _slot)
    {
        assert(!m_processing);
        auto& entry = m_entries.at(_slot);
        if (!entry.m_active)
            return;

        RemoveFromCell(_slot);
        entry.m_active = false;
        entry.m_dirty = false;
        std::erase(m_dirty, _slot);
    }

    void MarkDirty(int _slot)
    {
        assert(!m_processing);
        auto& entry = m_entries.at(_slot);
        if (!entry.m_active || entry.m_dirty)
            return;

        entry.m_dirty = true;
        m_dirty.push_back(_slot);
    }

    bool IsDirty(int _slot) const
    {
        return m_entries.at(_slot).m_dirty;
    }

    bool AreNeighbors(int _first, int _second) const
    {
        const auto& a = m_entries.at(_first);
        const auto& b = m_entries.at(_second);

        return a.m_active && b.m_active && std::abs(static_cast<int64_t>(a.m_cell.m_x) - b.m_cell.m_x) <= 1 && std::abs(static_cast<int64_t>(a.m_cell.m_z) - b.m_cell.m_z) <= 1;
    }

    // callback 안에서 소속/dirty를 변경하지 않는다. 개인 시야 변경은 허용한다.
    // 이탈 정리 → 셀 쌍 판정 → 전체 publish. 첫 인자는 항상 dirty 유저다.
    template <class Retire, class UpdatePair, class Publish> BatchStats ProcessPairs(Retire&& _retire, UpdatePair&& _update, Publish&& _publish)
    {
        assert(!m_processing);
        m_processing = true;
        BatchStats stats;
        try
        {
            stats.m_players = m_dirty.size();
            // 기존 Cell의 앞부분에 dirty를 모은다. 후보 목록/해시를 새로 만들지 않는다.
            for (int slot : m_dirty)
            {
                auto& entry = m_entries[slot];
                auto& cell = m_cells.at(entry.m_cell);
                if (cell.m_dirtyCount == 0)
                    m_dirtyCells.push_back(entry.m_cell);

                const size_t target = cell.m_dirtyCount++;
                const int displaced = cell.m_members[target];
                cell.m_members[entry.m_offset] = displaced;
                m_entries[displaced].m_offset = entry.m_offset;
                cell.m_members[target] = slot;
                entry.m_offset = target;
            }
            for (int slot : m_dirty)
                _retire(slot);

            for (const auto& key : m_dirtyCells)
            {
                const auto& source = m_cells.at(key);
                ++stats.m_cellQueries;
                for (int x = -1; x <= 1; ++x)
                    for (int z = -1; z <= 1; ++z)
                    {
                        const auto found = m_cells.find({key.m_x + x, key.m_z + z});
                        if (found == m_cells.end())
                            continue;

                        const auto& target = found->second;
                        // 기존 지표 의미 유지: dirty별 논리 후보 수(자신 포함).
                        stats.m_candidates += source.m_dirtyCount * target.m_members.size();
                        for (size_t i = 0; i < source.m_dirtyCount; ++i)
                        {
                            const int slot = source.m_members[i];
                            for (size_t j = target.m_dirtyCount; j < target.m_members.size(); ++j)
                                _update(slot, target.m_members[j], false);

                            // 같은 Cell은 삼각 영역, 다른 Cell은 좌표 순서 한 방향만 평가한다.
                            if (x < 0 || (x == 0 && z < 0))
                                continue;

                            const size_t start = (x == 0 && z == 0) ? i + 1 : 0;
                            for (size_t j = start; j < target.m_dirtyCount; ++j)
                                _update(slot, target.m_members[j], true);
                        }
                    }
            }
            for (int slot : m_dirty)
                _publish(slot);
        }
        catch (...)
        {
            ClearDirty();
            throw;
        }
        ClearDirty();

        return stats;
    }

  private:
    struct Cell
    {
        int m_x = 0;
        int m_z = 0;
        bool operator==(const Cell&) const = default;
    };

    struct CellHash
    {
        size_t operator()(const Cell& _cell) const
        {
            const auto key = (static_cast<uint64_t>(static_cast<uint32_t>(_cell.m_x)) << 32) | static_cast<uint32_t>(_cell.m_z);

            return std::hash<uint64_t>{}(key);
        }
    };

    struct Entry
    {
        Cell m_cell;
        size_t m_offset = 0;
        bool m_active = false;
        bool m_dirty = false;
    };

    int Coordinate(float _position) const
    {
        const double value = std::floor(static_cast<double>(_position) / m_cellSize);
        if (!std::isfinite(value) || value < std::numeric_limits<int>::min() + 1.0 || value > std::numeric_limits<int>::max() - 1.0)
            throw std::out_of_range("visibility position outside cell coordinates");

        return static_cast<int>(value);
    }

    void RemoveFromCell(int _slot)
    {
        auto& entry = m_entries[_slot];
        auto found = m_cells.find(entry.m_cell);
        auto& members = found->second.m_members;
        const int last = members.back();
        members[entry.m_offset] = last;
        m_entries[last].m_offset = entry.m_offset;
        members.pop_back();
        if (members.empty())
            m_cells.erase(found);
    }

    void ClearDirty()
    {
        for (int slot : m_dirty)
            m_entries[slot].m_dirty = false;

        for (const auto& key : m_dirtyCells)
            m_cells.at(key).m_dirtyCount = 0;

        m_dirtyCells.clear();
        m_dirty.clear();
        m_processing = false;
    }

    struct CellMembers
    {
        std::vector<int> m_members;
        size_t m_dirtyCount = 0;
    };

    std::vector<Entry> m_entries;
    std::unordered_map<Cell, CellMembers, CellHash> m_cells;
    std::vector<Cell> m_dirtyCells;
    std::vector<int> m_dirty;
    float m_cellSize;
    bool m_processing = false;
};
}
