#include "ui_dashboard.hpp"
#include "ui_mode.hpp"

#include "cmsis_os2.h"
#include "FreeRTOS.h"
#include "task.h"
#include "logging.h"
#include "state.hpp"
#include "supercap.hpp"
#include "ui_draw.hpp"

#include <atomic>
#include <cstdint>

namespace ui_dashboard
{
    namespace
    {
        constexpr std::uint32_t kSampleTicks = 2;
        constexpr std::uint32_t kRedrawMs = 2100;
        constexpr unsigned kTestAttempts = 3;
        StaticTask_t task_control{};
        alignas(portBYTE_ALIGNMENT) StackType_t task_stack[768]{};
        std::atomic_flag starting = ATOMIC_FLAG_INIT;

        enum Row : std::uint8_t {
            Title, Cap, Motor, Mode, Buffer, Status, Yaw, Pitch, Roll, Chassis, kLineCount
        };
        struct TextStyle {
            char name[4];
            std::uint8_t layer;
            std::uint16_t x, y, max_width;
            std::uint8_t font, stroke;
            ui::Color color;
        };

        // Text starts at the upper left of each slot on the 1920 x 1080 HUD.
        // Reuse the original names and layers when moving existing labels.
        constexpr TextStyle kRows[] = {
            {"hdr", 0,  560, 158, 210, 32, 4, ui::kWhite},
            {"cap", 1,  560, 103, 450, 27, 3, ui::kGreen},
            {"pow", 2, 1040, 103, 410, 30, 3, ui::kYellow},
            {"mod", 3, 1040, 158, 410, 29, 3, ui::kCyan},
            {"buf", 4,  560,  48, 450, 27, 3, ui::kWhite},
            {"saf", 5,  790, 158, 220, 30, 3, ui::kGreen},
            {"imu", 6, 1560, 616, 320, 34, 4, ui::kCyan},
            {"pit", 7, 1560, 556, 320, 34, 4, ui::kCyan},
            {"rol", 8, 1560, 496, 320, 34, 4, ui::kCyan},
            {"chs", 2, 1040,  48, 410, 30, 3, ui::kYellow},
        };
        static_assert(sizeof(kRows) / sizeof(kRows[0]) == kLineCount);

        std::atomic<bool> g_enabled{true};
        std::atomic<bool> test_requested{false};
        std::atomic<osThreadId_t> task_id{nullptr};
        std::atomic<std::uint32_t> sample_hz{}, cpu_permille{};

        // Only uiThread modifies the snapshot and pending rows. Coalesce
        // changes in place so the UART never drains a backlog of stale data.
        struct Display {
            SuperCapState cap{};
            RefereeState ref{};
            std::int32_t angles[3]{};
            bool climbing{}, fault{}, keyboard{}, spinning{};
            GearDisplay gear{};
            std::uint8_t limit_w{};
            bool have_limit{};
        };
        Display current{};
        bool pending[kLineCount]{};
        bool add[kLineCount]{};
        std::uint8_t g_next{0};
        std::uint32_t last_redraw{}, last_send{}, last_abort{};

        void redraw(std::uint32_t now)
        {
            for (std::uint8_t i = 0; i < kLineCount; ++i)
                pending[i] = add[i] = true;
            last_redraw = now;
            g_next = 0;
        }

        constexpr std::int32_t kMissing = 1000001;

        // Track only visible tenths so IMU noise cannot monopolize the TX slots.
        std::int32_t tenths(float value)
        {
            if (!(value > -100000.0f && value < 100000.0f))
                return kMissing;
            return static_cast<std::int32_t>(value * 10.0f + (value < 0.0f ? -0.5f : 0.5f));
        }

        void sample(const RefereeState& ref)
        {
            const auto cap = state::get<SuperCapState>();
            const auto imu = state::get<ImuState>();
            const auto ch = state::get<ChassisState>();
            const bool climbing = ch.island_active;
            const auto gear = gearDisplay(ch.fault_active, ch.test_unlimited, ch.fast_gear, ch.protection_gear);
            const auto& old = current.cap;
            pending[Cap] |= old.tx_enable != cap.tx_enable || old.online != cap.online || old.available != cap.available ||
                            old.energy_pct != cap.energy_pct || old.vbat_v != cap.vbat_v;
            pending[Motor] |= old.online != cap.online || old.motor_power_w != cap.motor_power_w;
            pending[Chassis] |= old.online != cap.online || old.chassis_power_w != cap.chassis_power_w;
            pending[Mode] |= current.keyboard != ch.keyboard_mode || current.spinning != ch.spin_mode ||
                             current.climbing != climbing || current.gear != gear;
            // Only sample DATA[2] when a new 0x001 frame has entered the CAN TX queue.
            if (cap.tx_count != old.tx_count)
            {
                pending[Buffer] |= !current.have_limit || current.limit_w != cap.tx_power_limit_w;
                current.limit_w = cap.tx_power_limit_w;
                current.have_limit = true;
            }
            pending[Buffer] |= current.ref.buffer_energy_j != ref.buffer_energy_j ||
                               (current.ref.power_heat_frames == 0) != (ref.power_heat_frames == 0) ||
                               (current.ref.power_heat_age_ms >= 1000) != (ref.power_heat_age_ms >= 1000);
            pending[Status] |= old.tx_enable != cap.tx_enable || old.low_energy != cap.low_energy ||
                          old.low_buffer != cap.low_buffer || old.energy_hold != cap.energy_hold ||
                          (old.energy_pct > 100) != (cap.energy_pct > 100) || old.online != cap.online || old.available != cap.available ||
                          current.fault != ch.fault_active;
            const auto& q = imu.quat;
            const bool ready = q.w*q.w + q.x*q.x + q.y*q.y + q.z*q.z > 0.5f;
            constexpr float deg = 57.29578f;
            const auto& a = imu.euler_angle;
            const float radians[] = {a.yaw, a.pitch, a.roll};
            for (unsigned i = 0; i < 3; ++i)
            {
                const auto angle = ready ? tenths(radians[i] * deg) : kMissing;
                pending[Yaw + i] |= current.angles[i] != angle;
                current.angles[i] = angle;
            }
            current.cap = cap;
            current.ref = ref;
            current.keyboard = ch.keyboard_mode;
            current.spinning = ch.spin_mode;
            current.climbing = climbing;
            current.gear = gear;
            current.fault = ch.fault_active;
        }

        // ---- 无 printf 的定点格式化（避免在实时任务里拉入浮点 printf）----
        char* appendStr(char* p, const char* s)
        {
            while (*s != '\0')
                *p++ = *s++;
            return p;
        }

        char* appendUInt(char* p, std::uint32_t v)
        {
            char tmp[10];
            std::uint8_t n = 0;
            if (v == 0U)
            {
                *p++ = '0';
                return p;
            }
            while (v != 0U && n < sizeof(tmp))
            {
                tmp[n++] = static_cast<char>('0' + (v % 10U));
                v /= 10U;
            }
            while (n != 0U)
                *p++ = tmp[--n];
            return p;
        }

        char* appendFixed1(char* p, std::int32_t scaled)
        {
            if (scaled == kMissing)
                return appendStr(p, "--");
            if (scaled < 0)
            {
                *p++ = '-';
                scaled = -scaled;
            }
            p = appendUInt(p, scaled / 10U);
            *p++ = '.';
            *p++ = static_cast<char>('0' + (scaled % 10U));
            return p;
        }

        void refreshLine(std::uint8_t index)
        {
            const auto& row = kRows[index];
            auto color = row.color;
            const auto& cap = current.cap;
            char buf[48];
            char* p = buf;
            switch (index)
            {
            case Title:
                p = appendStr(p, "ZENITH");
                break;
            case Cap:
                if (!cap.online || !cap.tx_enable || !cap.available) color = ui::kOrange;
                p = appendStr(p, !cap.online ? "CAP OFF " : !cap.tx_enable ? "CAP DIS " : (cap.available ? "CAP ON " : "CAP NA "));
                p = cap.online ? appendUInt(p, cap.energy_pct) : appendStr(p, "--");
                p = appendStr(p, "% ");
                p = appendFixed1(p, cap.online ? tenths(cap.vbat_v) : kMissing);
                *p++ = 'V';
                break;
            case Motor:
            case Chassis:
                p = appendStr(p, index == Motor ? "MOTOR   " : "CHASSIS ");
                p = cap.online ? appendUInt(p, index == Motor ? cap.motor_power_w : cap.chassis_power_w)
                               : appendStr(p, "--");
                *p++ = 'W';
                break;
            case Mode:
                p = appendStr(p, modePrefix(current.keyboard, current.spinning, current.climbing));
                p = appendStr(p, gearText(current.gear));
                color = current.gear == GearDisplay::Normal ? ui::kGreen :
                        current.gear == GearDisplay::Boost ? ui::kYellow : ui::kOrange;
                break;
            case Buffer:
            {
                const auto& ref = current.ref;
                p = appendStr(p, "BUF ");
                p = ref.power_heat_frames && ref.power_heat_age_ms < 1000U
                    ? appendUInt(p, ref.buffer_energy_j) : appendStr(p, "--");
                p = appendStr(p, "J  LIMIT ");
                p = current.have_limit ? appendUInt(p, current.limit_w) : appendStr(p, "--");
                *p++ = 'W';
                break;
            }
            case Status:
                if (const auto* reason = protectionLabel(cap, current.fault))
                {
                    color = ui::kOrange;
                    p = appendStr(p, reason);
                }
                else
                    p = appendStr(p, "OK");
                break;
            case Yaw:
            case Pitch:
            case Roll:
                *p++ = "YPR"[index - Yaw];
                p = appendStr(p, ": ");
                p = appendFixed1(p, current.angles[index - Yaw]);
                break;
            default:
                return;
            }
            *p = '\0';

            // Shrink long values instead of overlapping the next column.
            auto font = row.font;
            const auto length = static_cast<std::uint32_t>(p - buf);
            if (length * font > row.max_width)
                font = static_cast<std::uint8_t>(row.max_width / length);
            const auto operate = add[index] ? ui::kAdd : ui::kModify;
            if (ui::drawText(row.layer, color, row.name, row.x, row.y, font, buf, operate, row.stroke))
            {
                // A client may ignore ADD for an existing row. Follow it with one
                // rate-limited MODIFY so a missed limit change cannot persist.
                pending[index] = index == Buffer && add[index];
                add[index] = false;
            }
        }
    } // namespace

    void init()
    {
        redraw(HAL_GetTick());
    }

    namespace
    {
        void uiThread(void*)
        {
            auto next = osKernelGetTickCount();
            auto window = next;
            const auto self = static_cast<TaskHandle_t>(osThreadGetId());
            std::uint32_t cycles = ulTaskGetRunTimeCounter(self);
            std::uint32_t samples = 0;
            for (;;)
            {
                tick(HAL_GetTick());
                ++samples;
                const auto now = osKernelGetTickCount();
                if (now - window >= 1000U)
                {
                    const auto total = ulTaskGetRunTimeCounter(self);
                    sample_hz.store(samples * 1000U / (now - window));
                    cpu_permille.store((total - cycles) / (SystemCoreClock / 1000U));
                    cycles = total;
                    samples = 0;
                    window = now;
                }
                next += kSampleTicks;
                if (static_cast<std::int32_t>(now - next) >= 0) next = now + kSampleTicks;
                osDelayUntil(next);
            }
        }
    }

    bool startTask()
    {
        if (task_id.load()) return true;
        if (starting.test_and_set()) return false;
        if (task_id.load())
        {
            starting.clear();
            return true;
        }
        const osThreadAttr_t attr = {
            .name = "uiTask",
            .cb_mem = &task_control,
            .cb_size = sizeof(task_control),
            .stack_mem = task_stack,
            .stack_size = sizeof(task_stack),
            .priority = (osPriority_t) osPriorityLow,
        };
        const osThreadId_t id = osThreadNew(uiThread, nullptr, &attr);
        if (id == nullptr)
        {
            starting.clear();
            log_err("[ui] task create failed");
            return false;
        }
        task_id.store(id);
        starting.clear();
        log_inf("[ui] dashboard: 500 Hz sampling, DMA up to 20 Hz");
        return true;
    }

    void tick(std::uint32_t now)
    {
        referee_ui::serviceTx();
        static unsigned attempts_left = 0;
        if (test_requested.exchange(false)) attempts_left = kTestAttempts;
        if (!enabled() && !attempts_left)
        {
            current.ref.online = false;
            return;
        }
        const auto ref = state::get<RefereeState>();
        if (!ref.online || !referee_ui::isHeavyRobot(ref.robot_id))
        {
            current.ref.online = false;
            return;
        }
        const auto aborts = ui::stats().aborts;
        if (!current.ref.online || current.ref.robot_id != ref.robot_id ||
            now - last_redraw >= kRedrawMs || aborts != last_abort)
            redraw(now);
        last_abort = aborts;
        sample(ref);
        if (now - last_send < referee_ui::kMinIntervalMs) return;
        if (attempts_left)
        {
            if (ui::drawText(9, ui::kYellow, "tst", 200, 700, 80, "ZENITH UI"))
                attempts_left = 0;
            else if (--attempts_left == 0)
                log_err("[ui] test frame rejected after retries");
            last_send = now;
            return;
        }
        for (std::uint8_t n = 0; n < kLineCount; ++n)
        {
            const auto index = g_next;
            g_next = (g_next + 1U) % kLineCount;
            if (!pending[index]) continue;
            refreshLine(index);
            last_send = now;
            break;
        }
    }

    void selfTest()
    {
        test_requested.store(true, std::memory_order_relaxed);
    }

    void setEnabled(bool on)
    {
        g_enabled.store(on, std::memory_order_relaxed);
    }

    bool enabled()
    {
        return g_enabled.load(std::memory_order_relaxed);
    }

    std::uint32_t sentFrames()
    {
        return ui::stats().completed;
    }

    std::uint32_t droppedFrames()
    {
        const auto s = ui::stats();
        return s.fail + s.aborts;
    }

    TaskStats taskStats()
    {
        const auto id = task_id.load();
        return {sample_hz.load(), cpu_permille.load(), id ? osThreadGetStackSpace(id) : 0U};
    }
} // namespace ui_dashboard
