#pragma once
#include "island_interlock.hpp"

namespace island::control
{
    // 空字段视为无效。仅填写逐台实测的硬件参数。
    inline constexpr StopLimits kStopLimits{};
    inline constexpr Settings kSettings{
        .motion = {},
        .axes = {{
            {}, // 右履带
            {}, // 左履带
            {}, // 左支腿
            {}, // 右支腿
        }},
        .freshness_ms = 0
    };
}
