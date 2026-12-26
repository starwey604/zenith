#pragma once
#include "island_control.hpp"

namespace island
{
    // All limits require commissioning. Speeds are in feedback coordinates (rad/s).
    struct StopLimits
    {
        float gyro{}, wheel{}, track{};
        unsigned stable_ms{}, imu_age_ms{};
        bool valid() const
        {
            return gyro > 0 && wheel > 0 && track > 0 && std::isfinite(gyro) &&
                   std::isfinite(wheel) && std::isfinite(track) && stable_ms && imu_age_ms;
        }
    };

    struct StopWindow
    {
        bool counting{};
        unsigned since{};
        bool update(unsigned now, bool still, unsigned duration)
        {
            if (!still) { counting = false; return false; }
            if (!counting) { since = now; counting = true; }
            return now - since >= duration;
        }
    };

    struct Interlock
    {
        StopWindow chassis{}, tracks{};
        bool prepare{}, spin{true};

        template<class Wheels, class Feedback>
        void update(unsigned now, const StopLimits& limits, const control::Settings& cfg,
                    const island_def::Configs& motors, const Wheels& wheels, float gyro, unsigned imu_ms, const Feedback& rx,
                    bool tracking, bool blocked)
        {
            bool base = limits.valid() && wheels.online_mask == 15 && imu_ms &&
                        now-imu_ms < limits.imu_age_ms && std::abs(gyro) <= limits.gyro;
            for (float v : wheels.speed_rad_s) base &= std::abs(v) <= limits.wheel;
            bool healthy = limits.valid() && rx.registered_mask == 15 && rx.online_mask == 15 &&
                           !rx.fault_mask && !blocked;
            bool parked = true;
            for (unsigned i=0; i<4; ++i)
            {
                const auto& f = rx.motors[i];
                healthy &= f.rx_count && now-f.received_ms < cfg.freshness_ms;
                if (i<2) parked &= std::abs(f.speed_rad_s) <= limits.track;
            }
            const bool stopped = tracks.update(now,healthy && parked && !tracking,limits.stable_ms);
            bool home = true;
            for (unsigned i=2;i<4;++i)
                home &= motors[i].direction.has_value() && std::abs(rx.motors[i].position_rad-cfg.axes[i].zero -
                            *motors[i].direction*cfg.axes[i].ratio*cfg.motion.home)
                            <= cfg.axes[i].ratio*cfg.motion.tolerance;
            spin = stopped && home;
            prepare = chassis.update(now,base,limits.stable_ms) && stopped && home;
            for (const auto& f:rx.motors)
                prepare &= f.status == unsigned(motor::DmStatus::Enabled);
        }
    };
}
