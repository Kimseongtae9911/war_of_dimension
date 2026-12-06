#pragma once
#include "../Game_Server/MathUtil.h"
#include <bit>
#include <xmmintrin.h>

namespace wod_server
{
// 로드 후 불변. 전역 후보만 미리 전치해 질의마다 gather하는 비용을 없앤다.
class LobbyHeightCache
{
    struct alignas(16) Block
    {
        std::array<std::array<float, 4>, 16> m_values{};
        std::array<size_t, 4> m_ids{};
        unsigned m_mask = 0;
    };

  public:
    void Reset()
    {
        m_blocks.clear();
        m_sourceCount = 0;
        m_index = nullptr;
    }

    size_t Bytes() const
    {
        return m_blocks.capacity() * sizeof(Block);
    }

    void Build(const std::vector<Triangle>& _mesh, const TerrainSpatialIndex& _index)
    {
        Reset();
        const auto data = _index.Prepared(_mesh.size());
        if (data.empty())
            return;

        const auto globals = _index.GlobalIndices();
        m_blocks.resize((globals.size() + 3) / 4);
        for (size_t offset = 0; offset < globals.size(); ++offset)
        {
            const auto id = globals[offset];
            auto& block = m_blocks[offset / 4];
            const auto lane = offset % 4;
            const auto& a = _mesh[id].m_v1;
            const auto& cache = data[id];
            const float values[] = {
                a.m_x,         a.m_y,         a.m_z,         cache.m_normal[0],         cache.m_normal[1], cache.m_normal[2], cache.m_edge1[0], cache.m_edge1[1], cache.m_edge1[2], cache.m_edge2[0], cache.m_edge2[1], cache.m_edge2[2],
                cache.m_dot11, cache.m_dot12, cache.m_dot22, cache.m_inverseDenominator};
            for (size_t field = 0; field < 16; ++field)
                block.m_values[field][lane] = values[field];

            block.m_ids[lane] = id;
            if (a.m_y >= 1.5f && _mesh[id].m_v2.m_y >= 1.5f && _mesh[id].m_v3.m_y >= 1.5f)
                block.m_mask |= 1u << lane;
        }
        m_sourceCount = _mesh.size();
        m_index = &_index;
    }

    bool Cast(const Ray& _ray, const std::vector<Triangle>& _mesh, float& _height, const TerrainSpatialIndex& _index) const
    {
        if (m_index != &_index || m_sourceCount != _mesh.size() || _ray.m_direction.m_x != 0 || _ray.m_direction.m_y != -1 || _ray.m_direction.m_z != 0 || !std::isfinite(_ray.m_origin.m_y) || std::abs(_ray.m_origin.m_y) > 1024)
            return _ray.RayCast(_mesh, _height, &_index);

        const auto candidates = _index.Query(_ray.m_origin.m_x, _ray.m_origin.m_z, _mesh.size());
        if (!candidates.Indexed())
            return _ray.RayCast(_mesh, _height, &_index);

        wod::core::TickProfile::Scope profile(wod::core::TickProfile::Stage::HeightRay);
        uint64_t visited = 0;
        size_t limit = _mesh.size();
        const auto prepared = _index.Prepared(_mesh.size());
        for (const auto id : candidates.Local())
        {
            ++visited;
            if (Intersect(_ray, _mesh[id], prepared[id], _height))
            {
                limit = id;
                break;
            }
        }
        const auto ox = _mm_set1_ps(_ray.m_origin.m_x), oy = _mm_set1_ps(_ray.m_origin.m_y), oz = _mm_set1_ps(_ray.m_origin.m_z);
        const auto dx = _mm_set1_ps(_ray.m_direction.m_x), dy = _mm_set1_ps(_ray.m_direction.m_y), dz = _mm_set1_ps(_ray.m_direction.m_z);
        const auto zero = _mm_setzero_ps();
        const auto dot = [](__m128 _x, __m128 _y, __m128 _z, __m128 _a, __m128 _b, __m128 _c) {
            return _mm_add_ps(_mm_add_ps(_mm_mul_ps(_x, _a), _mm_mul_ps(_y, _b)), _mm_mul_ps(_z, _c));
        };
        for (const auto& block : m_blocks)
        {
            if (block.m_ids[0] >= limit)
                break;

            unsigned laneMask = block.m_mask;
            for (unsigned lane = 0; lane < 4; ++lane)
            {
                if (block.m_ids[lane] >= limit)
                    laneMask &= ~(1u << lane);
            }
            visited += std::popcount(laneMask);
            const auto ax = _mm_load_ps(block.m_values[0].data());
            const auto ay = _mm_load_ps(block.m_values[1].data());
            const auto az = _mm_load_ps(block.m_values[2].data());
            const auto nx = _mm_load_ps(block.m_values[3].data());
            const auto ny = _mm_load_ps(block.m_values[4].data());
            const auto nz = _mm_load_ps(block.m_values[5].data());
            const auto d = _mm_div_ps(dot(_mm_sub_ps(ax, ox), _mm_sub_ps(ay, oy), _mm_sub_ps(az, oz), nx, ny, nz), dot(dx, dy, dz, nx, ny, nz));
            auto valid = _mm_cmpge_ps(d, zero);
            if (!(_mm_movemask_ps(valid) & laneMask))
                continue;

            const auto px = _mm_sub_ps(_mm_add_ps(ox, _mm_mul_ps(dx, d)), ax);
            const auto py = _mm_sub_ps(_mm_add_ps(oy, _mm_mul_ps(dy, d)), ay);
            const auto pz = _mm_sub_ps(_mm_add_ps(oz, _mm_mul_ps(dz, d)), az);
            const auto p1 = dot(px, py, pz, _mm_load_ps(block.m_values[6].data()), _mm_load_ps(block.m_values[7].data()), _mm_load_ps(block.m_values[8].data()));
            const auto p2 = dot(px, py, pz, _mm_load_ps(block.m_values[9].data()), _mm_load_ps(block.m_values[10].data()), _mm_load_ps(block.m_values[11].data()));
            const auto d11 = _mm_load_ps(block.m_values[12].data());
            const auto d12 = _mm_load_ps(block.m_values[13].data());
            const auto d22 = _mm_load_ps(block.m_values[14].data());
            const auto inverse = _mm_load_ps(block.m_values[15].data());
            const auto u = _mm_mul_ps(_mm_sub_ps(_mm_mul_ps(d22, p1), _mm_mul_ps(d12, p2)), inverse);
            const auto v = _mm_mul_ps(_mm_sub_ps(_mm_mul_ps(d11, p2), _mm_mul_ps(d12, p1)), inverse);
            valid = _mm_and_ps(valid, _mm_and_ps(_mm_cmpge_ps(u, zero), _mm_cmpge_ps(v, zero)));
            valid = _mm_and_ps(valid, _mm_cmple_ps(_mm_add_ps(u, v), _mm_set1_ps(1.f)));
            const auto mask = static_cast<unsigned>(_mm_movemask_ps(valid)) & laneMask;
            if (mask)
            {
                float distances[4];
                _mm_storeu_ps(distances, d);
                SetHeight(_ray, distances[std::countr_zero(mask)], _height);
                profile.Work(visited);

                return true;
            }
        }
        profile.Work(visited);

        return limit != _mesh.size();
    }

  private:
    static void SetHeight(const Ray& _ray, float _distance, float& _height)
    {
        if (::abs(_ray.m_direction.m_y * _distance) - RAY_OFFSET >= 0.8f)
        {
            _height = _ray.m_origin.m_y - RAY_OFFSET;
        }
        else
        {
            _height = _ray.m_origin.m_y + _ray.m_direction.m_y * _distance;
        }
    }

    static bool Intersect(const Ray& _ray, const Triangle& _triangle, const TerrainSpatialIndex::TriangleData& _cache, float& _height)
    {
        if (_triangle.m_v1.m_y < 1.5f || _triangle.m_v2.m_y < 1.5f || _triangle.m_v3.m_y < 1.5f)
            return false;

        const Vector3 normal{_cache.m_normal[0], _cache.m_normal[1], _cache.m_normal[2]};
        const float d = (_triangle.m_v1 - _ray.m_origin).Dot(normal) / _ray.m_direction.Dot(normal);
        if (d >= 0.f)
        {
            const auto point = _ray.m_origin + _ray.m_direction * d - _triangle.m_v1;
            const Vector3 edge1{_cache.m_edge1[0], _cache.m_edge1[1], _cache.m_edge1[2]};
            const Vector3 edge2{_cache.m_edge2[0], _cache.m_edge2[1], _cache.m_edge2[2]};
            const float p1 = point.Dot(edge1), p2 = point.Dot(edge2);
            const float u = (_cache.m_dot22 * p1 - _cache.m_dot12 * p2) * _cache.m_inverseDenominator;
            const float v = (_cache.m_dot11 * p2 - _cache.m_dot12 * p1) * _cache.m_inverseDenominator;
            if (u >= 0.f && v >= 0.f && u + v <= 1.f)
            {
                SetHeight(_ray, d, _height);

                return true;
            }
        }

        return false;
    }

    std::vector<Block> m_blocks;
    size_t m_sourceCount = 0;
    const TerrainSpatialIndex* m_index = nullptr;
};

}
