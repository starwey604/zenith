#pragma once
#include "island_interlock.hpp"

namespace island::control
{
    // Empty fields are invalid. Populate only from individual hardware measurements.
    inline constexpr StopLimits kStopLimits{};
    inline constexpr Settings kSettings{
        .motion = {},
        .axes = {{
            {}, // Right track
            {}, // Left track
            {}, // Left leg
            {}, // Right leg
        }},
        .freshness_ms = 0
    };
}
