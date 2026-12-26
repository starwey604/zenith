#pragma once

#include "roll_def.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace roll
{
    constexpr float rotorRadS(float rpm)
    {
        return rpm * (2.f * std::numbers::pi_v<float> / 60.f);
    }

    struct Gate
    {
        bool centered{}, armed{}, pressed{};
        std::uint8_t active_mask{}, brake_mask{};
        std::uint32_t brake_start_ms{};
        std::uint32_t last_frame{};
        float rpm{};

        bool update(std::uint8_t available, std::uint32_t now, std::uint32_t frame,
                    std::uint8_t mode, float dial, bool trigger)
        {
            const auto selected = active_mask | brake_mask;
            if (!available || (selected & available) != selected ||
                mode != kSwitchN || now - frame > kRemoteTimeoutMs ||
                !std::isfinite(dial) || std::fabs(dial) > (centered ? kLeaveCenter : kEnterCenter))
            {
                *this = {};
                return false;
            }
            if (centered && frame - last_frame > kRemoteTimeoutMs) *this = {};
            centered = true;
            last_frame = frame;
            // 进入控制模式或故障恢复时，持续按住扳机不能启动摩擦轮。
            if (!trigger) armed = true;
            // 仅在启动沿选定电机，中途上线的轮子等待下次启动。
            if (armed && trigger && !pressed && !brake_mask)
            {
                if (active_mask)
                {
                    brake_mask = active_mask;
                    brake_start_ms = now;
                    active_mask = 0;
                }
                else active_mask = available;
            }
            pressed = trigger;
            return active_mask != 0;
        }

        float advance(float dt_s)
        {
            rpm = active_mask ? std::min(kTargetRotorRpm, rpm + kRampRpmPerS * dt_s) : 0.f;
            return rotorRadS(rpm);
        }
    };
}
