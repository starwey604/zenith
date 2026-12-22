#pragma once

#include "island_settings.hpp"

namespace island
{
    // Only the chassis task owns this state. Button inputs are rising edges.
    struct RemoteMode
    {
        bool selected{};
        control::Request request{};

        // Return true when the normal dial/trigger mode selector must be suppressed.
        bool update(bool drive, bool normal, bool left, bool right, bool trigger,
                    float ly, motion::Phase phase, float speed_max, bool available = true)
        {
            using motion::Phase;
            using motion::Event;
            request = {};
            if (!drive || !normal || !available)
            {
                selected = false;
                return false;
            }
            const bool busy = phase == Phase::Extending || phase == Phase::Supporting ||
                              phase == Phase::Retracting;
            if (!selected)
            {
                if (!left) return false;
                if (right || ly != 0.f) return true;
                selected = phase != Phase::Fault;
                request.event = phase == Phase::Fault ? Event::Reset : Event::Prepare;
            }
            else if ((left || right) && !busy)
            {
                selected = false;
                request.event = Event::Stop;
                return true;
            }
            else if (phase == Phase::Fault || phase == Phase::Disabled)
            {
                // Never start from a held stick after a missed prepare or a fault.
                return true;
            }
            else if (phase == Phase::Ready)
                request.event = Event::Track;
            else if (trigger && !left && !right)
            {
                if (phase == Phase::Tracking) request.event = Event::Extend;
                if (phase == Phase::Supporting || phase == Phase::Extending)
                    request.event = Event::Retract;
            }
            request.remote_ok = true;
            request.authorized = true;
            request.manual = true;
            const float speed = std::clamp(ly,-1.f,1.f) * speed_max;
            request.speeds = {speed,speed};
            return true;
        }
    };
}
