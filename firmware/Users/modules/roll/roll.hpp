#pragma once
#include <cstdint>

struct RemoteState;

// 由 500 Hz 底盘任务独占，底盘未驱动时也要执行。
namespace roll
{
    [[nodiscard]] bool init();
    struct Status
    {
        bool initialized, ready, running;
        std::uint8_t online_mask, active_mask, brake_mask;
        std::int16_t left_rpm, right_rpm;
        float target_rpm;
    };
    void tick(const RemoteState& remote, float dt_s, bool inhibited);
    [[nodiscard]] Status status();
}
