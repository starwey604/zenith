#pragma once
#include "island_motion.hpp"
#include <cstdio>

namespace island_sim
{
    using namespace island::motion;
    // IS6: one read-only projection for host console and dashboard tests.
    struct Display
    {
        Phase phase;
        Fault fault;
        unsigned online;
        bool active;
    };

    inline Display display(const Preview& p, const Input& in)
    {
        return {p.phase, p.fault, in.online,
                p.phase == Phase::Tracking || p.phase == Phase::Extending ||
                p.phase == Phase::Supporting || p.phase == Phase::Retracting};
    }

    inline std::array<char, 48> render(const Display& d)
    {
        constexpr const char* phases[] = {"OFF", "READY", "TRACK", "EXTEND", "SUPPORT", "RETRACT", "FAULT"};
        std::array<char, 48> text{};
        std::snprintf(text.data(), text.size(), "SIM %s RX=%X ERR=%u",
                      phases[static_cast<unsigned>(d.phase)], d.online, static_cast<unsigned>(d.fault));
        return text;
    }
}
