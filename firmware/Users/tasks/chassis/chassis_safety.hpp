#pragma once

#include "state.hpp"
#include <cstdint>

enum FaultBit : std::uint8_t
{
    kFaultWheelLost  = 1U << 0,
    kFaultMotorError = 1U << 1,
    kFaultOverTemp   = 1U << 2,
    kFaultBusOff     = 1U << 3,
    kFaultRemoteLost = 1U << 4,
};

namespace chassis_safety
{
    enum class WheelCheck { Ready, Waiting, Fault };

    // Only missing first feedback is quiet. Waiting still inhibits all drive output.
    constexpr WheelCheck checkWheels(std::uint8_t flags, bool lost_seen, bool recovering,
                                     bool in_grace)
    {
        if (!flags) return WheelCheck::Ready;
        if (flags == kFaultWheelLost && !lost_seen && !recovering && in_grace)
            return WheelCheck::Waiting;
        return WheelCheck::Fault;
    }

    inline PowerLimitState stoppedPower(std::uint32_t now, float ref_w, float energy_pct)
    {
        PowerLimitState p{};
        p.stopped = true;
        p.p_ref_w = ref_w;
        p.energy_pct = energy_pct;
        p.timestamp_ms = now;
        return p;
    }
}
