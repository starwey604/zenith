#pragma once

#include <cstdint>

namespace island
{
    enum class Index : std::uint8_t
    {
        rightTrack = 0, leftTrack = 1, leftLeg = 2, rightLeg = 3
    };

    // 仅供底盘任务调用。完成标定后仍需单独授权才能发送指令。
    inline constexpr bool kAllowTx = false;
    namespace motion { enum class Phase; }
    [[nodiscard]] bool configured();
    [[nodiscard]] bool releasing();
    [[nodiscard]] motion::Phase phase();
    namespace control { struct Request; }
    void tick(unsigned now_ms, const control::Request& request);
    bool init();
    void poll(float dt_s);
    void stopAll();
    [[nodiscard]] bool active();
    [[nodiscard]] std::uint8_t onlineMask();
    void printStatus();
}
