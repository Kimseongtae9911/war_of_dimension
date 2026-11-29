#include "../../Lobby_Server/VisibilityCells.h"
#include <array>
#include <random>
#include <set>

namespace
{
using wod_server::VisibilityCells;
int checks = 0;

void Check(bool _ok, const char* _message)
{
    ++checks;
    if (!_ok)
        throw std::runtime_error(_message);
}

struct Position
{
    float m_x, m_y, m_z;
};

bool Near(const Position& _a, const Position& _b)
{
    const double x = static_cast<double>(_a.m_x) - _b.m_x;
    const double y = static_cast<double>(_a.m_y) - _b.m_y;
    const double z = static_cast<double>(_a.m_z) - _b.m_z;

    return x * x + y * y + z * z <= 900.0;
}

using Pair = std::pair<int, int>;

Pair Key(int _a, int _b)
{
    return std::minmax(_a, _b);
}

void BruteForce()
{
    constexpr int capacity = 128;
    VisibilityCells cells(capacity, 30);
    std::array<Position, capacity> positions{};
    std::array<bool, capacity> active{}, dirty{}, eligible{};
    std::set<Pair> views;
    std::mt19937 random(5287);
    std::uniform_real_distribution<float> coordinate(-120, 120);
    for (int round = 0; round < 120; ++round)
    {
        dirty.fill(false);
        for (int i = 0; i < capacity; ++i)
        {
            if (round > 0 && random() % 17 == 0)
            {
                cells.MarkDirty(i);
                cells.Remove(i);
                active[i] = false;
                std::erase_if(views, [i](Pair _pair) {
                    return _pair.first == i || _pair.second == i;
                });
            }
            if (round == 0 || random() % 3 == 0)
            {
                positions[i] = {coordinate(random), coordinate(random) * .3f, coordinate(random)};
                cells.Update(i, positions[i].m_x, positions[i].m_z);
                active[i] = true;
            }
            if (active[i] && (round == 0 || random() % 2 == 0))
            {
                dirty[i] = true;
                eligible[i] = random() % 7 != 0;
                cells.MarkDirty(i);
                cells.MarkDirty(i);
            }
        }
        auto expected = views;
        std::set<Pair> expectedVisits, actualVisits;
        for (int i = 0; i < capacity; ++i)
            for (int j = i + 1; j < capacity; ++j)
            {
                if (!active[i] || !active[j] || (!dirty[i] && !dirty[j]))
                    continue;

                if (eligible[i] && eligible[j] && Near(positions[i], positions[j]))
                    expected.emplace(i, j);
                else
                    expected.erase({i, j});

                const auto cell = [&](int _slot, bool _x) {
                    return static_cast<int>(std::floor((_x ? positions[_slot].m_x : positions[_slot].m_z) / 30));
                };
                if (std::abs(cell(i, true) - cell(j, true)) <= 1 && std::abs(cell(i, false) - cell(j, false)) <= 1)
                    expectedVisits.emplace(i, j);
            }
        int retired = 0, published = 0;
        const int count = static_cast<int>(std::count(dirty.begin(), dirty.end(), true));
        const auto stats = cells.ProcessPairs(
            [&](int _slot) {
                ++retired;
                std::erase_if(views, [&](Pair _pair) {
                    return (_pair.first == _slot || _pair.second == _slot) && !cells.AreNeighbors(_pair.first, _pair.second);
                });
            },
            [&](int _source, int _target, bool _targetDirty) {
                Check(retired == count && published == 0, "retire then evaluate then publish");
                Check(_source != _target && dirty[_source] && dirty[_target] == _targetDirty, "pair direction preserves dirty initialization contract");
                const auto key = Key(_source, _target);
                Check(actualVisits.insert(key).second, "each unordered cell/player pair visited once");
                if (eligible[_source] && eligible[_target] && Near(positions[_source], positions[_target]))
                    views.insert(key);
                else
                    views.erase(key);
            },
            [&](int _slot) {
                Check(actualVisits == expectedVisits && dirty[_slot], "publish only after every expected spatial pair");
                ++published;
            });
        Check(views == expected, "partial dirty/move without publish/teleport/remove/reuse/state changes match brute force");
        Check(stats.m_players == count && published == count, "dirty dedup and exactly one publish");
        for (int i = 0; i < capacity; ++i)
            Check(!cells.IsDirty(i), "all dirty flags cleared");
    }
}

void BoundariesAndFailure()
{
    VisibilityCells cells(8, 30);
    std::array<Position, 8> positions{{{0, 0, 0}, {-30, 0, 0}, {30, 0, 0}, {-.01f, 0, -.01f}, {29.99f, 0, 29.99f}, {0, 31, 0}, {90, 0, 90}, {-90, 0, -90}}};
    for (int i = 0; i < 8; ++i)
        cells.Update(i, positions[i].m_x, positions[i].m_z);

    for (int round = 0; round < 4; ++round)
    {
        for (int i = 0; i < 8; ++i)
            cells.MarkDirty(i);

        std::set<Pair> actual, expected;
        cells.ProcessPairs(
            [](int) {
            },
            [&](int _a, int _b, bool) {
                if (Near(positions[_a], positions[_b]))
                    actual.insert(Key(_a, _b));
            },
            [](int) {
            });
        for (int i = 0; i < 8; ++i)
            for (int j = i + 1; j < 8; ++j)
                if (Near(positions[i], positions[j]))
                    expected.emplace(i, j);

        Check(actual == expected, "inclusive radius, negative floor, vertical exclusion, membership reordering");
        positions[6] = positions[round];
        cells.Remove(6);
        cells.Update(6, positions[6].m_x, positions[6].m_z);
    }
    for (float invalid : {std::numeric_limits<float>::infinity(), std::numeric_limits<float>::max(), std::numeric_limits<float>::quiet_NaN()})
    {
        bool rejected = false;
        try
        {
            cells.Update(0, invalid, 0);
        }
        catch (const std::out_of_range&)
        {
            rejected = true;
        }
        Check(rejected, "invalid coordinates rejected before changing membership");
    }
    for (int stage = 0; stage < 3; ++stage)
    {
        cells.MarkDirty(0);
        cells.MarkDirty(1);
        bool threw = false;
        try
        {
            cells.ProcessPairs(
                [&](int) {
                    if (stage == 0)
                        throw stage;
                },
                [&](int, int, bool) {
                    if (stage == 1)
                        throw stage;
                },
                [&](int) {
                    if (stage == 2)
                        throw stage;
                });
        }
        catch (int)
        {
            threw = true;
        }
        Check(threw && !cells.IsDirty(0) && !cells.IsDirty(1), "callback failure clears dirty partition and ownership");
        cells.Remove(0);
        cells.Update(0, 0, 0);
        cells.MarkDirty(0);
        int pairs = 0;
        const auto stats = cells.ProcessPairs(
            [](int) {
            },
            [&](int _a, int _b, bool _dirty) {
                Check(_a == 0 && _b != 0 && !_dirty, "failed partition does not leak into next batch");
                ++pairs;
            },
            [](int) {
            });
        Check(stats.m_players == 1 && pairs > 0, "membership offsets survive failure and reuse");
    }
    cells.Remove(7);
    cells.Remove(7);
    cells.MarkDirty(7);
    Check(cells.ProcessPairs(
                   [](int) {
                   },
                   [](int, int, bool) {
                   },
                   [](int) {
                   })
                  .m_players == 0,
          "inactive slot cannot become dirty");
}

void CandidateCost()
{
    for (int groups : {1, 4})
    {
        VisibilityCells cells(128, 30);
        for (int i = 0; i < 128; ++i)
        {
            cells.Update(i, static_cast<float>((i % groups) * 120), 0);
            cells.MarkDirty(i);
        }
        uint64_t pairs = 0;
        const auto stats = cells.ProcessPairs(
            [](int) {
            },
            [&](int, int, bool) {
                ++pairs;
            },
            [](int) {
            });
        Check(stats.m_cellQueries == static_cast<uint64_t>(groups), "one neighborhood lookup per dirty cell");
        Check(stats.m_candidates == 128 * 128 / groups, "legacy logical candidates metric preserved");
        Check(pairs == static_cast<uint64_t>(groups * (128 / groups) * (128 / groups - 1) / 2), "only unique pairs invoke callback");
    }
}
}

int RunVisibilityCellsTests()
{
    checks = 0;
    BruteForce();
    BoundariesAndFailure();
    CandidateCost();

    return checks;
}
