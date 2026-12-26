#pragma once

#include "chassis_def.hpp"
#include <algorithm>
#include <array>
#include <cmath>

namespace chassis_safety
{
    struct ProtectedDrive
    {
        float x{}, y{};
        std::array<bool, 4> clipped{};
        bool initialized{};

        static constexpr bool active(bool protect, bool spin, bool remote)
        {
            return protect && !spin && remote;
        }

        void seed(float vx, float vy)
        {
            x = std::isfinite(vx) ? vx : 0.f;
            y = std::isfinite(vy) ? vy : 0.f;
            initialized = true;
        }

        // Release immediately on each axis. Only new driving demand consumes
        // the shared acceleration allowance, including after a sign change.
        void ramp(float& vx, float& vy, float dt)
        {
            const float bx = std::clamp(x, std::min(vx, 0.f), std::max(vx, 0.f));
            const float by = std::clamp(y, std::min(vy, 0.f), std::max(vy, 0.f));
            const float dx = vx - bx, dy = vy - by;
            const float delta2 = dx * dx + dy * dy;
            const float step = chassis_def::kProtectAccelMps2 *
                ((dt > 0.f && dt <= chassis_def::kMaxDtS) ? dt : chassis_def::kPeriodS);
            if (delta2 > step * step)
            {
                const float scale = step / std::sqrt(delta2);
                vx = bx + dx * scale;
                vy = by + dy * scale;
            }
            x = vx;
            y = vy;
        }

        static bool braking(float measured, float amps)
        {
            return std::fabs(measured) > chassis_def::kStopSpeedRadS && amps * measured < 0.f;
        }

        // A mirrored wheel can drive with negative current. Leave braking alone.
        float limit(unsigned wheel, float amps, bool braking)
        {
            constexpr float cap = chassis_def::kProtectDriveCurrentA;
            const float out = braking ? amps : std::clamp(amps, -cap, cap);
            clipped[wheel] = out != amps;
            return out;
        }
    };
}
