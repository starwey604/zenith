#pragma once

namespace chassis_remote {

// C/N with no input must precede a neutral S frame after any interruption.
struct DriveGate
{
    enum class Stage { wait_safe, wait_neutral, ready };
    Stage stage = Stage::wait_neutral;

    constexpr void lock() { stage = Stage::wait_safe; }
    constexpr bool accept(bool fresh, bool drive, bool safe, bool neutral)
    {
        if (!fresh) { lock(); return false; }
        if (!drive)
        {
            stage = safe && neutral ? Stage::wait_neutral : Stage::wait_safe;
            return false;
        }
        if (stage == Stage::wait_safe) return false;
        if (stage == Stage::wait_neutral && !neutral) return false;
        stage = Stage::ready;
        return true;
    }
};

} // namespace chassis_remote
