#include "FreeRTOS.h"
#include "task.h"

// 为可选任务入口提供弱符号作为默认实现。
// 编译时若包含实际实现，则优先使用对应的强符号。

extern "C" __attribute__((weak)) void StartVofaTask(void* argument)
{
    (void)argument;
    for (;;)
        vTaskDelay(pdMS_TO_TICKS(1000));
}

// VOFA 数据流开关的兜底：编译时没打开 ZENITH_ENABLE_VOFA 时，shell 的
// `vofa on|power|off` 仍可正常链接，但没有实际数据输出。
extern "C" __attribute__((weak)) void VofaSetMode(int)
{
}

extern "C" __attribute__((weak)) int VofaGetMode()
{
    return 0;
}

extern "C" __attribute__((weak)) unsigned int VofaSentFrames()
{
    return 0;
}

extern "C" __attribute__((weak)) unsigned int VofaFailedFrames()
{
    return 0;
}

extern "C" __attribute__((weak)) unsigned int VofaLastResult()
{
    return 0;
}