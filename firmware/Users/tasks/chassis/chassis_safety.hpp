#pragma once

#include "state.hpp"
#include <algorithm>
#include <cmath>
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
    struct Translation
    {
        float x{}, y{};
        float magnitude() const { return std::max(std::fabs(x), std::fabs(y)); }
        float dot(Translation other) const { return x * other.x + y * other.y; }
    };

    // Owned by the chassis task. Follow gentle stick ramps across repeated RX frames.
    struct SprintPeak
    {
        static constexpr float kFollowPerMs = 0.005f;
        static constexpr float kTriggerGap = 0.30f;
        static constexpr float kReleaseDrop = 0.10f;
        static constexpr float kStartW = 30.f, kReverseW = 28.f, kEndW = 35.f;
        // 方向记忆门槛与保持窗口：键鼠松键→反向按键之间、遥控快速回中再反向时，
        // 中性区往往持续 100~200 ms。窗口若太短，previous 被清零，反向检测失效，
        // 反向起步直接吃满预算（实测 51.6 W 峰值即由此而来）。
        static constexpr float kDirectionMin = 0.3f;
        static constexpr std::uint32_t kCrossingMs = 250;
        static constexpr std::uint32_t kHoldMs = 100, kEndMs = 300;
        float reference{}, peak{};
        std::uint32_t last_ms{}, start_ms{};
        Translation previous{};
        std::uint32_t direction_ms{};
        enum class Phase { Idle, Launch, Braking, Reverse };
        Phase phase{};

        float apply(std::uint32_t now, Translation input, float budget, bool sprint_derate,
                    bool driving, bool spin, bool braking)
        {
            const float demand = input.magnitude();
            const auto elapsed = now - last_ms;
            last_ms = now;
            if (!driving || spin || !sprint_derate || !(budget > 0.f))
            {
                phase = Phase::Idle;
                previous = {};
                reference = driving && demand > 0.f ? demand : 0.f;
                return budget;
            }
            // Remember a strong command across a brief neutral stick or key transition.
            if (now - direction_ms > kCrossingMs) previous = {};
            if (!(demand > 0.f))
            {
                phase = Phase::Idle;
                reference = 0.f;
                return budget;
            }
            if (demand >= kDirectionMin)
            {
                const float dot = previous.dot(input);
                // Angle >= 120 degrees, without normalization or trigonometry.
                if (dot < 0.f && 4.f * dot * dot >= previous.dot(previous) * input.dot(input))
                {
                    phase = Phase::Braking;
                }
                else if (phase == Phase::Braking && dot <= 0.f) phase = Phase::Idle;
                previous = input;
                direction_ms = now;
            }
            if (phase == Phase::Braking)
            {
                reference = demand;
                if (demand < kDirectionMin) phase = Phase::Idle;
                else if (braking) return budget;
                else
                {
                    phase = Phase::Reverse;
                    start_ms = now;
                    peak = demand;
                }
            }
            else if (phase != Phase::Idle)
            {
                peak = std::max(peak, demand);
                if (now - start_ms >= kEndMs || demand < peak - kReleaseDrop)
                    phase = Phase::Idle;
                reference = demand;
            }
            else
            {
                reference = std::min(demand, reference + kFollowPerMs * elapsed);
                if (demand - reference >= kTriggerGap)
                {
                    start_ms = now;
                    peak = reference = demand;
                    phase = Phase::Launch;
                }
            }
            if (phase == Phase::Idle || braking) return budget;
            const auto age = now - start_ms;
            const float start_w = phase == Phase::Reverse ? kReverseW : kStartW;
            const float ceiling = age <= kHoldMs ? start_w :
                start_w + (kEndW - start_w) * (age - kHoldMs) / (kEndMs - kHoldMs);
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
