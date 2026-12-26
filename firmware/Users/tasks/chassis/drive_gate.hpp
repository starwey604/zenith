#pragma once

namespace chassis_remote {

// 控制中断后，须先在 C 或 N 档保持无输入，再接收一帧输入回中的 S 档数据。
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

} // 命名空间 chassis_remote
