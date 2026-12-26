#pragma once

#include <cstdint>

namespace ui_dashboard
{
    struct TaskStats
    {
        std::uint32_t sample_hz, cpu_permille, stack_free_min;
    };

    // 启动低优先级的 DMA 仪表盘任务前初始化一次。
    void init();
    bool startTask();

    // 由 uiThread 独占。以 500 Hz 合并变化，发送频率最高为 20 Hz。
    void tick(std::uint32_t now_ms);
    void selfTest();
    void setEnabled(bool on);
    [[nodiscard]] bool enabled();
    [[nodiscard]] std::uint32_t sentFrames();
    [[nodiscard]] std::uint32_t droppedFrames();
    [[nodiscard]] TaskStats taskStats();
}
