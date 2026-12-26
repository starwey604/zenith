#pragma once

#include <cstdint>

namespace motor::can3
{
    inline constexpr std::uint8_t kLeftId = 6, kRightId = 7;
    inline constexpr std::uint32_t kGroupId = 0x1FF;

    // C620 高组固定携带 5～8 号四个槽位，只允许中间两路有电流指令。
    constexpr bool permits(std::uint32_t id, const std::uint8_t* data, std::uint32_t len)
    {
        return id == kGroupId && len == 8 && data &&
               data[0] == 0 && data[1] == 0 && data[6] == 0 && data[7] == 0;
    }
}
