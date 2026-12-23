#pragma once

#include "state.hpp"
#include <algorithm>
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
    // Owned by the chassis task. Follow gentle stick ramps across repeated RX frames.
    struct SprintPeak
    {
        static constexpr float kFollowPerMs = 0.005f;
        static constexpr float kTriggerGap = 0.30f;
        static constexpr float kReleaseDrop = 0.10f;
        static constexpr float kStartW = 30.f, kEndW = 35.f;
        static constexpr std::uint32_t kHoldMs = 100, kEndMs = 300;
        float reference{}, peak{};
        std::uint32_t last_ms{}, start_ms{};
        bool active{};

        float apply(std::uint32_t now, float demand, float budget, const SuperCapState& cap,
                    bool driving, bool spin, bool braking)
        {
            const auto elapsed = now - last_ms;
            last_ms = now;
            if (!driving || spin || cap.online || !cap.low_buffer || !(demand > 0.f) || !(budget > 0.f))
            {
                active = false;
                reference = driving && demand > 0.f ? demand : 0.f;
                return budget;
            }
            if (active)
            {
                peak = std::max(peak, demand);
                if (now - start_ms >= kEndMs || demand < peak - kReleaseDrop)
                    active = false;
                reference = demand;
            }
            else
            {
                reference = std::min(demand, reference + kFollowPerMs * elapsed);
                if (demand - reference >= kTriggerGap)
                {
                    start_ms = now;
                    peak = reference = demand;
                    active = true;
                }
            }
            if (!active || braking) return budget;
            const auto age = now - start_ms;
            const float ceiling = age <= kHoldMs ? kStartW :
                kStartW + (kEndW - kStartW) * (age - kHoldMs) / (kEndMs - kHoldMs);
            return std::min(budget, ceiling);
        }
    };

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
