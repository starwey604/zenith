#include "buzzer_task.hpp"
#include "buzzer.hpp"
#include "cmd_queue.hpp"
#include "cmsis_os2.h"
#include "tim.h"
#include "melody.hpp"
#include "chassis_cmd.hpp"
#include <atomic>

namespace {
std::atomic<melody::Request> pending{melody::Request::None};
std::atomic<bool> remote_loss{false};
std::atomic<bool> boot_ready{false};
}

void buzzer_task::setBootReady(bool ready)
{
    boot_ready.store(ready, std::memory_order_relaxed);
}

void melody::setRemoteLoss(bool lost)
{
    remote_loss.store(lost);
}

void melody::request(Request value)
{
    pending.store(value);
}

// 任务状态
enum BuzzerTaskState
{
    STATE_IDLE, // 等待下一条指令
    STATE_PLAYING, // 正在播放提示音
    STATE_DELAY_BETWEEN // 两次提示音之间的间隔
};

struct BuzzerTaskContext
{
    BuzzerTaskState state;
    BuzzerCmd current_cmd;
    uint8_t times_remaining;
    uint32_t delay_counter;
};

extern "C" void StartBuzzerTask(void* argument)
{
    // 使用 TIM12 和指定通道初始化蜂鸣器
    auto buzzer = Buzzer(&htim12, TIM_CHANNEL_2);

    BuzzerTaskContext ctx{};
    melody::Player player{};
    melody::Automatic automatic{};
    ctx.state = STATE_IDLE;
    ctx.times_remaining = 0;
    ctx.delay_counter = 0;

    uint32_t last_wake_time = osKernelGetTickCount();

    /* 任务主循环 */
    for (;;)
    {
        constexpr uint32_t TASK_PERIOD_MS = 50, MUSIC_PERIOD_MS = 5;
        const uint32_t current_time = osKernelGetTickCount();
        const uint32_t elapsed = current_time - last_wake_time;

        // 更新蜂鸣器计时
        if (elapsed > 0)
        {
            buzzer.update(elapsed);
        }

        switch (ctx.state)
        {
        case STATE_IDLE:
            {
                // 尝试从队列中读取指令，不阻塞等待
                const osStatus_t status = cmd::get(ctx.current_cmd, 0);
                // 首次播放等四轮就绪且报警队列空闲，避免上电时序不同吞掉请求。
                const auto music = automatic.select(
                    pending.exchange(melody::Request::None), remote_loss.load(),
                    chassis_cmd::alarmSound(), player.current,
                    status == osErrorResource && boot_ready.load(std::memory_order_relaxed));
                // 音乐不占用报警队列。收到队列中的提示音指令时，立即停止音乐。
                player.tick(buzzer, current_time, music, status != osErrorResource);
                if (status == osOK)
                {
                    // 已收到指令
                    ctx.times_remaining = ctx.current_cmd.times;
                    if (ctx.times_remaining == 0)
                    {
                        ctx.times_remaining = 1;
                    }

                    // 开始播放第一次提示音
                    buzzer.start(ctx.current_cmd.tone, ctx.current_cmd.duration);

                    ctx.state = STATE_PLAYING;
                }
                break;
            }

        case STATE_PLAYING:
            {
                // 检查当前提示音是否播放完毕
                if (!buzzer.isRunning())
                {
                    ctx.times_remaining--;

                    if (ctx.times_remaining > 0)
                    {
                        // 短暂间隔后重复播放提示音，例如间隔 100 ms
                        ctx.delay_counter = 100; // 两次提示音间隔 100 ms
                        ctx.state = STATE_DELAY_BETWEEN;
                    }
                    else
                    {
                        // 所有提示音均已播放完毕，返回空闲状态
                        ctx.state = STATE_IDLE;
                    }
                }
                break;
            }

        case STATE_DELAY_BETWEEN:
            {
                if (elapsed >= ctx.delay_counter)
                {
                    // 间隔结束，播放下一次提示音
                    buzzer.start(ctx.current_cmd.tone, ctx.current_cmd.duration);
                    ctx.state = STATE_PLAYING;
                }
                else
                {
                    ctx.delay_counter -= elapsed;
                }
                break;
            }

        default:
            ctx.state = STATE_IDLE;
            break;
        }

        last_wake_time = current_time;
        osDelay(player.active ? MUSIC_PERIOD_MS : TASK_PERIOD_MS);
    }
}
