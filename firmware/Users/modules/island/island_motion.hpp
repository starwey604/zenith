#pragma once

// Shared deterministic planner. All values are in mechanism coordinates, never CAN payloads.
#include "island_health.hpp"
#include <algorithm>
#include <array>
#include <cmath>

#include <optional>

namespace island::motion
{
    using Pair = std::array<float, 2>;
    constexpr unsigned tick_ms = 2;
    static_assert(1000 / tick_ms == 2 * island_def::kPlannedCommandHz);

    enum class Phase { Disabled, Ready, Tracking, Extending, Supporting, Retracting, Fault };
    enum class Event { None, Prepare, Track, Extend, Retract, Stop, Reset };
    enum class Fault { None, Emergency, Remote, Calibration, Feedback, Spin, Timing,
                       Limit, Skew, Stall, Timeout, Invalid, Transmission };

    struct Calibration
    {
        float speed_max, acceleration, stall_command, stall_speed;
        float home, extended, tolerance, skew_max;
        unsigned travel_ms, timeout_ms, stall_ms, watchdog_ms;

        bool valid() const
        {
            for (float value : {speed_max, acceleration, stall_command, stall_speed, home,
                                extended, tolerance, skew_max})
                if (!std::isfinite(value)) return false;
            return speed_max >= stall_command && stall_command > stall_speed && stall_speed >= 0 &&
                   acceleration > 0 && tolerance > 0 && extended - home > 2 * tolerance &&
                   skew_max > 0 && travel_ms >= 2 * tick_ms && timeout_ms > travel_ms &&
                   stall_ms > 0 && watchdog_ms > 2 * tick_ms;
        }
    };

    struct Input
    {
        bool emergency{}, remote_ok{}, spinning{};
        unsigned online{}, faults{}, enabled{};
        Pair requested{}, speed{}, angle{};
        Event event{};
        bool manual{};
        std::optional<Pair> lower{}, upper{};
    };

    struct Preview
    {
        Phase phase{};
        Fault fault{};
        unsigned due{}; // Bits 0/1 tracks, 2/3 legs. No hardware sink.
        Pair tracks{}, legs{};
    };

    inline constexpr float smooth(float u)
    {
        u = std::clamp(u, 0.f, 1.f);
        return u * u * u * (10.f + u * (-15.f + 6.f * u));
    }

    class Model
    {
        std::optional<Calibration> calibration;
        Phase phase{Phase::Disabled};
        Fault fault{};
        Pair tracks{}, legs{}, start{};
        std::array<unsigned, 2> stalled{};
        unsigned elapsed{}, last_ms{}, track_ms{}, leg_ms{};
        bool track_turn{true};

        Preview stop(Fault reason)
        {
            phase = reason == Fault::None ? Phase::Disabled : Phase::Fault;
            fault = reason;
            tracks = legs = start = {};
            elapsed = 0;
            stalled = {};
            return {phase, fault};
        }

    public:
        explicit Model(std::optional<Calibration> c = {}) : calibration(c) {}

        Preview abort(Fault reason) { return stop(reason); }

        Preview step(unsigned now, const Input& in)
        {
            if (in.emergency) return stop(Fault::Emergency);
            if (phase == Phase::Fault && in.event != Event::Reset) return {phase, fault};
            if (phase == Phase::Disabled && in.event != Event::Prepare) return {};
            if (!calibration || !calibration->valid()) return stop(Fault::Calibration);
            const auto& c = *calibration;
            if (!in.remote_ok) return stop(Fault::Remote);
            if (in.spinning) return stop(Fault::Spin);
            if (in.online != 0xF || in.enabled != 0xF || in.faults) return stop(Fault::Feedback);
            for (unsigned i = 0; i < 2; ++i)
            {
                if (!std::isfinite(in.angle[i]) || !std::isfinite(in.requested[i]) ||
                    !std::isfinite(in.speed[i])) return stop(Fault::Invalid);
                const float low = in.lower ? (*in.lower)[i] : c.home;
                const float high = in.upper ? (*in.upper)[i] : c.extended;
                if (!(low <= in.angle[i] && in.angle[i] <= high)) return stop(Fault::Limit);
            }
            if (std::abs(in.angle[0] - in.angle[1]) > c.skew_max) return stop(Fault::Skew);
            if (in.event == Event::Reset || in.event == Event::Stop) return stop(Fault::None);

            const auto near = [&](float target) {
                return std::abs(in.angle[0] - target) <= c.tolerance &&
                       std::abs(in.angle[1] - target) <= c.tolerance;
            };
            if (phase == Phase::Supporting && !near(c.extended)) return stop(Fault::Limit);
            if (phase == Phase::Tracking && !near(c.home)) return stop(Fault::Limit);
            if (phase == Phase::Disabled)
            {
                if (!near(c.home)) return stop(Fault::Limit);
                phase = Phase::Ready;
                legs = in.angle;
                last_ms = track_ms = leg_ms = now;
                track_turn = true;
                return {phase, fault};
            }
            if (now == last_ms) return {phase, fault};
            if (now - last_ms != tick_ms) return stop(Fault::Timing);
            last_ms = now;

            if (phase == Phase::Ready)
            {
                if (!near(c.home)) return stop(Fault::Limit);
                if (in.event != Event::Track) return {phase, fault};
                phase = Phase::Tracking;
                track_ms = leg_ms = now - tick_ms;
            }
            if (now - track_ms >= c.watchdog_ms || now - leg_ms >= c.watchdog_ms)
                return stop(Fault::Timing);
            if ((phase == Phase::Tracking && in.event == Event::Extend) ||
                ((phase == Phase::Supporting || (in.manual && phase == Phase::Extending)) &&
                 in.event == Event::Retract))
            {
                const bool reversing = phase == Phase::Extending;
                phase = in.event == Event::Extend ? Phase::Extending : Phase::Retracting;
                // A transition may coincide with the track slot. Drop the old leg target immediately.
                start = legs = reversing ? legs : in.angle;
                elapsed = 0;
                leg_ms = now;
            }
            const bool tracks_due = track_turn;
            track_turn = !track_turn;
            if (tracks_due)
            {
                const auto dt = now - track_ms;
                track_ms = now;
                const auto delta = c.acceleration * (float(dt) / 1000.f);
                for (unsigned i = 0; i < 2; ++i)
                {
                    const float target = in.manual || phase == Phase::Tracking
                        ? std::clamp(in.requested[i], -c.speed_max, c.speed_max) : 0.f;
                    tracks[i] += std::clamp(target - tracks[i], -delta, delta);
                    if (std::abs(tracks[i]) >= c.stall_command && std::abs(in.speed[i]) <= c.stall_speed)
                    {
                        stalled[i] += dt;
                        if (stalled[i] >= c.stall_ms) return stop(Fault::Stall);
                    }
                    else stalled[i] = 0;
                }
            }
            else
            {
                const auto dt = now - leg_ms;
                leg_ms = now;
                if (phase == Phase::Extending || phase == Phase::Retracting)
                {
                    elapsed += dt;
                    const float target = phase == Phase::Extending ? c.extended : c.home;
                    const float u = smooth(float(elapsed) / float(c.travel_ms));
                    for (unsigned i = 0; i < 2; ++i)
                    {
                        const float planned = std::lerp(start[i], target, u);
                        const float other = in.angle[1 - i];
                        // Bound the leading leg by the other leg's measured travel.
                        legs[i] = std::clamp(planned, other - c.skew_max, other + c.skew_max);
                    }
                    if (elapsed >= c.travel_ms && near(target))
                    {
                        if (phase == Phase::Retracting && !in.manual) return stop(Fault::None);
                        phase = phase == Phase::Retracting ? Phase::Tracking : Phase::Supporting;
                    }
                    else if (elapsed >= c.timeout_ms) return stop(Fault::Timeout);
                }
            }
            return {phase, fault, tracks_due ? 0x3U : 0xCU, tracks, legs};
        }
    };

}
