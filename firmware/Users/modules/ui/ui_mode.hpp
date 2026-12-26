#pragma once

namespace ui_dashboard
{
    enum class GearDisplay { Normal, Boost, Test, Safe, Protect };

    constexpr GearDisplay gearDisplay(bool fault, bool unlimited, bool fast, bool protect = false)
    {
        if (fault) return GearDisplay::Safe;
        if (protect) return GearDisplay::Protect;
        if (unlimited) return GearDisplay::Test;
        return fast ? GearDisplay::Boost : GearDisplay::Normal;
    }

    constexpr const char* gearText(GearDisplay gear)
    {
        switch (gear)
        {
            case GearDisplay::Test: return "TEST";
            case GearDisplay::Safe: return "SAFE";
            case GearDisplay::Protect: return "PROT";
            case GearDisplay::Boost: return "BOOST";
            default: return "NORM";
        }
    }

    template<class Cap>
    constexpr const char* protectionLabel(const Cap& cap, bool fault)
    {
        if (fault) return "SAFE";
        if (!cap.online) return "CAP OFF";
        if (!cap.tx_enable) return "CAP DIS";
        if (!cap.available || cap.energy_pct > 100) return "CAP NA";
        if (cap.low_buffer) return "LOW BUF";
        if (cap.low_energy || cap.energy_hold) return "LOW CAP";
        return nullptr;
    }

    constexpr const char* modePrefix(bool keyboard, bool spin, bool climb)
    {
        if (climb) return keyboard ? "KB ISLAND " : "ISLAND ";
        if (spin) return keyboard ? "KB SPIN " : "SPIN ";
        return keyboard ? "KB " : "MODE ";
    }
}
