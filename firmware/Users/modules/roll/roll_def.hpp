#pragma once

#include <cstdint>
#include "can3_policy.hpp"

namespace roll
{
    using motor::can3::kLeftId;
    using motor::can3::kRightId;
    using motor::can3::kGroupId;
    inline constexpr std::uint32_t kRemoteTimeoutMs = 100;
    inline constexpr std::uint8_t kSwitchN = 1;
    inline constexpr float kEnterCenter = 0.32f, kLeaveCenter = 0.40f;

    // Bench max-output setting: target beyond the M3508's reachable rotor speed
    // so the speed loop stays saturated ("go straight to max").
    inline constexpr float kTargetRotorRpm = 12000.f;
    inline constexpr int kLeftSign = -1, kRightSign = +1;
    // 普通扳机停止时按反馈制动，接近零速即卸力。
    inline constexpr float kBrakeMaxA = 4.f;
    inline constexpr int kBrakeReleaseRpm = 25;
    inline constexpr std::uint32_t kBrakeTimeoutMs = 1200, kBrakeFeedbackMs = 10;
    // No ramp and no current limit: jump straight to full C620 current (20 A).
    // 无论减速比如何，指令和反馈均采用转子角速度（rad/s）。
    inline constexpr float kRampRpmPerS = 1.0e7f;
    inline constexpr float kCurrentA = 20.f;
    inline constexpr float kKp = 0.025f, kKi = 0.04f;
    static_assert((kLeftSign == 1 || kLeftSign == -1) &&
                  (kRightSign == 1 || kRightSign == -1));
    static_assert(kTargetRotorRpm > 0 && kRampRpmPerS > 0 && kCurrentA > 0 && kCurrentA <= 20);
}
