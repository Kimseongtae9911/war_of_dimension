#include <ServerCore/PacketBatch.h>
#include <map>
#include <string>

int RunPacketBatchTests()
{
    using Batch = wod::core::PacketBatch<int, 16, 3>;
    Batch batch(4);
    int targets[4]{};
    std::map<int*, std::string> actual, expected;
    int checks = 0;
    auto check = [&](bool _ok) {
        ++checks;
        if (!_ok)
            throw std::runtime_error("PacketBatch contract");
    };
    auto submit = [&](std::span<const Batch::Block> _blocks) {
        check(_blocks.size() <= 3);
        for (const auto& block : _blocks)
        {
            check(block.m_length > 0 && block.m_length <= 16);
            actual[block.m_target].append(block.m_bytes.data(), block.m_length);
        }
    };
    for (int round = 0; round < 100; ++round)
    {
        for (int slot = 0; slot < 4; ++slot)
        {
            const std::string packet((round % 16) + 1, static_cast<char>('a' + slot));
            expected[&targets[slot]] += packet;
            batch.Append(slot, &targets[slot], packet, submit);
        }
    }
    batch.Flush(submit);
    check(actual == expected);
    batch.Flush(submit);
    check(actual == expected);
    batch.Append(0, &targets[0], std::string("discard"), submit);
    batch.Clear();
    batch.Append(0, &targets[1], std::string("new"), submit);
    batch.Flush(submit);
    expected[&targets[1]] += "new";
    check(actual == expected);
    batch.Append(1, &targets[1], std::string("failure"), submit);
    try
    {
        batch.Flush([](auto) {
            throw std::runtime_error("submit failed");
        });
    }
    catch (const std::runtime_error&)
    {
        ++checks;
    }
    batch.Flush(submit);
    check(actual == expected);
    batch.Append(1, &targets[1], std::string("stale"), submit);
    try
    {
        batch.Append(1, &targets[2], std::string("reuse"), submit);
    }
    catch (const std::logic_error&)
    {
        ++checks;
    }
    batch.Flush(submit);
    check(actual == expected);

    return checks;
}
