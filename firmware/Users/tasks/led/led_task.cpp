#include "led_task.hpp"

#include "cmsis_os2.h"
#include "main.h" // SeqBuf 使用的 CMSIS 内核内置函数（__get_IPSR）
#include "state.hpp"
#include "ws2812.hpp"

extern "C" void StartLedTask(void* argument)
{
    /* USER CODE BEGIN StartLedTask */
    ws2812_init();
    state::write(LedState{false, 0, 0, 0});

    // 默认在品红色和绿色之间交替，每种颜色持续 500 ms。Shell 通过
    // LedState 发布手动指定的颜色。手动设置生效期间暂停闪烁，
    // 持续刷新指定颜色。仅本任务写入 SPI6。
    for(;;)
    {
        const auto led = state::get<LedState>();
        if (led.manual)
        {
            ws2812_set_color(led.r, led.g, led.b);
            if (ws2812_update())
            {
                ws2812_wait_ready();
            }
            osDelay(200);
            continue;
        }

        ws2812_set_color(200, 0, 100);
        if (ws2812_update())
        {
            ws2812_wait_ready();
        }
        osDelay(500);

        ws2812_set_color(0, 255, 0);
        if (ws2812_update())
        {
            ws2812_wait_ready();
        }
        osDelay(500);
    }
    /* USER CODE END StartLedTask */
}
