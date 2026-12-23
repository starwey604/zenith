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
}

void melody::setRemoteLoss(bool lost)
{
    remote_loss.store(lost);
}

void melody::request(Request value)
{
    pending.store(value);
}

// Task states
enum BuzzerTaskState
{
    STATE_IDLE, // Waiting for next command
    STATE_PLAYING, // Currently playing a tone
    STATE_DELAY_BETWEEN // Delay between tones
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
    // Initialize Buzzer with TIM12 and selected channel
    auto buzzer = Buzzer(&htim12, TIM_CHANNEL_2);

    BuzzerTaskContext ctx{};
    melody::Player player{};
    melody::Automatic automatic{};
    ctx.state = STATE_IDLE;
    ctx.times_remaining = 0;
    ctx.delay_counter = 0;

    uint32_t last_wake_time = osKernelGetTickCount();

    /* Infinite loop */
    for (;;)
    {
        constexpr uint32_t TASK_PERIOD_MS = 50, MUSIC_PERIOD_MS = 5;
        const auto music = automatic.select(pending.exchange(melody::Request::None),
                                            remote_loss.load(), chassis_cmd::alarmSound(), player.current);
        const uint32_t current_time = osKernelGetTickCount();
        const uint32_t elapsed = current_time - last_wake_time;

        // Update buzzer timing
        if (elapsed > 0)
        {
            buzzer.update(elapsed);
        }

        switch (ctx.state)
        {
        case STATE_IDLE:
            {
                // Try to receive a command from queue (non-blocking)
                const osStatus_t status = cmd::get(ctx.current_cmd, 0);
                // Music never occupies an alarm queue slot. Any queued tone cancels it.
                player.tick(buzzer, current_time, music, status != osErrorResource);
                if (status == osOK)
                {
                    // command received
                    ctx.times_remaining = ctx.current_cmd.times;
                    if (ctx.times_remaining == 0)
                    {
                        ctx.times_remaining = 1;
                    }

                    // Start first tone
                    buzzer.start(ctx.current_cmd.tone, ctx.current_cmd.duration);

                    ctx.state = STATE_PLAYING;
                }
                break;
            }

        case STATE_PLAYING:
            {
                // Check if current tone has finished
                if (!buzzer.isRunning())
                {
                    ctx.times_remaining--;

                    if (ctx.times_remaining > 0)
                    {
                        // Play tone again after a short delay (e.g., 100ms)
                        ctx.delay_counter = 100; // 100ms delay between tones
                        ctx.state = STATE_DELAY_BETWEEN;
                    }
                    else
                    {
                        // All tones played, go back to idle
                        ctx.state = STATE_IDLE;
                    }
                }
                break;
            }

        case STATE_DELAY_BETWEEN:
            {
                if (elapsed >= ctx.delay_counter)
                {
                    // Delay finished, play next tone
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
