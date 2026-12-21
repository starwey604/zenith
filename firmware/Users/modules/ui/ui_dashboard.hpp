#pragma once

#include <cstdint>

namespace ui_dashboard
{
    struct TaskStats
    {
        std::uint32_t sample_hz, cpu_permille, stack_free_min;
    };

    // Initialize once before starting the low-priority DMA dashboard task.
    void init();
    bool startTask();

    // Owned by uiThread. Coalesce changes at 500 Hz and transmit at most 20 Hz.
    void tick(std::uint32_t now_ms);
    void selfTest();
    void setEnabled(bool on);
    [[nodiscard]] bool enabled();
    [[nodiscard]] std::uint32_t sentFrames();
    [[nodiscard]] std::uint32_t droppedFrames();
    [[nodiscard]] TaskStats taskStats();
}
