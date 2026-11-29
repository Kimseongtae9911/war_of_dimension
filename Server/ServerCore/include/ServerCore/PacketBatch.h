#pragma once
#include <array>
#include <cstring>
#include <span>
#include <stdexcept>
#include <vector>

namespace wod::core
{
// 직렬 소유자 전용. 패킷 경계와 수신자별 순서를 보존하며 제출 메모리를 제한한다.
template <class Target, size_t Capacity = 256, size_t SubmitCount = 64> class PacketBatch
{
    static_assert(Capacity >= 2 && SubmitCount > 0);

  public:
    struct Block
    {
        Target* m_target = nullptr;
        size_t m_length = 0;
        std::array<char, Capacity> m_bytes{};
    };

    explicit PacketBatch(size_t _slots) : m_slots(_slots)
    {
        m_touched.reserve(_slots);
    }

    void Clear() noexcept
    {
        for (const auto slot : m_touched)
        {
            m_slots[slot].m_target = nullptr;
            m_slots[slot].m_length = 0;
        }

        m_touched.clear();
        m_readyCount = 0;
    }

    template <class Submit> void Append(size_t _slot, Target* _target, std::span<const char> _packet, Submit&& _submit)
    {
        try
        {
            if (!_target || _packet.empty() || _packet.size() > Capacity)
                throw std::invalid_argument("Invalid packet batch frame");

            auto& block = m_slots.at(_slot);
            if (!block.m_target)
            {
                m_touched.push_back(_slot);
                block.m_target = _target;
            }
            else if (block.m_target != _target)
            {
                throw std::logic_error("Packet batch slot changed during flush");
            }

            if (block.m_length + _packet.size() > Capacity)
                Queue(block, _submit);

            std::memcpy(block.m_bytes.data() + block.m_length, _packet.data(), _packet.size());
            block.m_length += _packet.size();
        }
        catch (...)
        {
            Clear();
            throw;
        }
    }

    template <class Submit> void Flush(Submit&& _submit)
    {
        try
        {
            for (const auto slot : m_touched)
                Queue(m_slots[slot], _submit);

            SubmitReady(_submit);
            Clear();
        }
        catch (...)
        {
            Clear();
            throw;
        }
    }

  private:
    template <class Submit> void SubmitReady(Submit& _submit)
    {
        const auto count = m_readyCount;
        m_readyCount = 0;
        if (count)
            _submit(std::span<const Block>(m_ready.data(), count));
    }

    template <class Submit> void Queue(Block& _block, Submit& _submit)
    {
        if (!_block.m_length)
            return;

        if (m_ready.empty())
            m_ready.resize(SubmitCount);

        auto& ready = m_ready[m_readyCount++];
        ready.m_target = _block.m_target;
        ready.m_length = _block.m_length;
        std::memcpy(ready.m_bytes.data(), _block.m_bytes.data(), _block.m_length);
        _block.m_length = 0;
        if (m_readyCount == SubmitCount)
            SubmitReady(_submit);
    }

    std::vector<Block> m_slots;
    std::vector<size_t> m_touched;
    std::vector<Block> m_ready;
    size_t m_readyCount = 0;
};
}
