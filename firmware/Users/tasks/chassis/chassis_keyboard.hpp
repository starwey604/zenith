#pragma once

#include "island_control.hpp"

namespace chassis_remote
{
    struct Keyboard
    {
        using Phase = island::motion::Phase;
        using Event = island::motion::Event;
        static constexpr unsigned shift = 1U << 4, ctrl = 1U << 5;
        static constexpr unsigned q = 1U << 6, e = 1U << 7, z = 1U << 11;
        unsigned previous{};
        bool entered{}, spin{}, extend_pending{};
        int direction{};

        enum class GearAction { Keep, Normal, Fast, Reject };

        GearAction gear(bool keyboard, unsigned keys, bool pause_edge, bool fast, bool locked) const
        {
            // Entering keyboard always selects normal. Coalesce simultaneous edges.
            if (keyboard && !entered) return fast ? GearAction::Normal : GearAction::Keep;
            if (!pause_edge && !(keyboard && (keys & ~previous & shift))) return GearAction::Keep;
            if (locked && !fast) return GearAction::Reject;
            return fast ? GearAction::Normal : GearAction::Fast;
        }

        static bool legsBusy(Phase p)
        {
            return p == Phase::Extending || p == Phase::Supporting || p == Phase::Retracting;
        }

        island::control::Request update(unsigned keys, Phase phase, float speed_max, bool tx, bool spin_safe = true)
        {
            // Ignore keys held through a mode change until released and pressed again.
            const unsigned edge = entered ? keys & ~previous : 0U;
            previous = keys;
            entered = true;
            island::control::Request r{};
            if (!tx || phase == Phase::Fault || phase == Phase::Disabled)
            {
                direction = 0;
                extend_pending = false;
            }
            if (spin)
            {
                if (edge & ctrl) spin = false;
                return r;
            }
            if ((edge & ctrl) && spin_safe && !direction && !legsBusy(phase) && !extend_pending)
            {
                spin = true;
                r.event = Event::Stop;
                return r;
            }
            if (!tx) return r;
            const bool forward = edge & q;
            const bool reverse = edge & z;
            if (phase == Phase::Fault)
            {
                // Reset consumes a fresh press. Recovery never replays a motion.
                if (edge & (q|e|z))
                {
                    r.remote_ok = r.authorized = true;
                    r.event = Event::Reset;
                }
                return r;
            }
            if ((keys & (q|z)) == (q|z)) direction = 0;
            else if (forward) direction = direction == 1 ? 0 : 1;
            else if (reverse) direction = direction == -1 ? 0 : -1;

            if ((edge & e) && phase != Phase::Retracting)
            {
                if (phase == Phase::Extending || phase == Phase::Supporting)
                    r.event = Event::Retract;
                else extend_pending = !extend_pending;
            }
            if (phase == Phase::Disabled)
            {
                if (!direction && !extend_pending) return r;
                r.event = Event::Prepare;
            }
            else if (phase == Phase::Ready) r.event = Event::Track;
            else if (phase == Phase::Tracking && extend_pending)
            {
                r.event = Event::Extend;
                extend_pending = false;
            }
            r.authorized = r.remote_ok = r.manual = true;
            const float target = direction * speed_max;
            r.speeds = {target,target};
            return r;
        }
    };
}
