#include <cmath>
#include <cstdint>
#include <cstring>

#pragma pack(push, 1)

struct MoveEntry
{
    uint64_t m_sequence;
    unsigned char m_body[25];
    uint8_t m_valid;
};

struct DecodeResult
{
    uint32_t m_count = 0, m_ownCount = 0, m_newCount = 0, m_error = 0;
    double m_distance = 0;
    float m_x = 0, m_y = 0, m_z = 0, m_measureX = 0, m_measureZ = 0;
    int32_t m_direction = 0;
    uint8_t m_ownSeen = 0;
    int32_t m_newIds[32]{};
};

#pragma pack(pop)
static_assert(sizeof(MoveEntry) == 34 && sizeof(DecodeResult) == 177);

extern "C" __declspec(dllexport) uint64_t DecoderLayout()
{
    return (uint64_t{sizeof(MoveEntry)} << 32) | sizeof(DecodeResult);
}

// 최대32 frame: Python 입력·취소 task에 기존과 같은 양보 상한을 유지한다.
extern "C" __declspec(dllexport) void DecodeMoves(MoveEntry* _entries, const unsigned char* _bytes, uint32_t _length, uint8_t _type, uint64_t _sequence, int32_t _ownId, bool _measure, bool _hasPosition, double _lastX, double _lastZ,
                                                  DecodeResult* _result)
{
    *_result = {};
    for (uint32_t offset = 0; offset + 27 <= _length && _result->m_count < 32; offset += 27)
    {
        const auto* frame = _bytes + offset;
        if (frame[0] != 27 || frame[1] != _type)
            break;

        int32_t id;
        float x, y, z;
        std::memcpy(&id, frame + 2, 4);
        if (id < 0 || id >= 4096)
            break; // 기존 Python 경로의 ID 계약을 유지한다.

        std::memcpy(&x, frame + 6, 4);
        std::memcpy(&y, frame + 10, 4);
        std::memcpy(&z, frame + 14, 4);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
        {
            _result->m_error = 1;
            break;
        }

        auto& entry = _entries[id];
        if (!entry.m_valid)
            _result->m_newIds[_result->m_newCount++] = id;

        entry.m_valid = 1;
        entry.m_sequence = _sequence + ++_result->m_count;
        std::memcpy(entry.m_body, frame + 2, 25);
        if (id == _ownId)
        {
            const auto direction = static_cast<int8_t>(frame[18]);
            _result->m_ownSeen = 1;
            _result->m_x = x;
            _result->m_y = y;
            _result->m_z = z;
            _result->m_direction = direction;
            if (_measure && direction != 0)
            {
                ++_result->m_ownCount;
                _result->m_measureX = x;
                _result->m_measureZ = z;
                if (_hasPosition)
                    _result->m_distance += std::hypot(double(x) - _lastX, double(z) - _lastZ);

                _hasPosition = true;
                _lastX = x;
                _lastZ = z;
            }
        }
    }
}
