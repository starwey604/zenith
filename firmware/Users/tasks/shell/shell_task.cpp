// Shell 任务主循环 + 命令表。
// 底盘命令见 cmds_chassis.cpp，系统/硬件命令见 cmds_system.cpp，机械臂命令见 cmds_arm.cpp。

#include "shell_task.hpp"
#include "cmds_arm.hpp"
#include "cmds_chassis.hpp"
#include "cmds_system.hpp"

#include "cmsis_os2.h"
#include "logging.h"
#include "usart.h"
#include <windshell.hpp>

namespace
{
    void hw_uart_print(const std::string_view str)
    {
        log_raw(str.data(), static_cast<int>(str.size()));
    }

    // ---- 命令表（按功能分组） -----------------------------------------------
    // 底盘 / 系统 / 机械臂命令
    using namespace shell_arm;
    using namespace shell_chassis;
    using namespace shell_system;

    constexpr windshell::Command CMD_TABLE[] = {
        // 系统 / 硬件
        windshell::make_command<cmd_sys_info>   ("info",         "info"),
        windshell::make_command<cmd_imu>         ("imu",          "imu"),
        windshell::make_command<cmd_can_diag>    ("can_diag",     "can_diag"),
        windshell::make_command<cmd_can_rate>    ("can_rate",     "can_rate  (reset counters, measure 1 s)"),
        windshell::make_command<cmd_power_status>("power_status", "power_status"),
        windshell::make_command<cmd_send_buzzer> ("buzzer",       "buzzer <tone> <times> <duration_ms>"),
        windshell::make_command<cmd_flash_test>  ("flash_test",   "flash_test (erases sector 0x007FE000)"),
        windshell::make_command<cmd_kv_set>      ("kv_set",       "kv_set <key> <value>"),
        windshell::make_command<cmd_kv_get>      ("kv_get",       "kv_get <key>"),
        windshell::make_command<cmd_kv_del>      ("kv_del",       "kv_del <key>"),
        // LED
        windshell::make_command<cmd_led>         ("led",          "led <r 0-255> <g> <b>"),
        windshell::make_command<cmd_led_auto>    ("led_auto",     "led_auto"),
        windshell::make_command<cmd_led_rgb>     ("led_rgb",      "led_rgb <r 0-255> <g> <b>"),
        windshell::make_command<cmd_led_on>      ("led_on",       "led_on"),
        windshell::make_command<cmd_led_off>     ("led_off",      "led_off"),
        // 遥控
        windshell::make_command<cmd_rc>          ("rc",           "rc  (show VT03/VT13 remote link state)"),
        // 底盘状态 / 诊断
        windshell::make_command<cmd_chassis>     ("chassis",      "chassis"),
        windshell::make_command<cmd_selftest>    ("selftest",     "selftest"),
        // 电机基准测试
        windshell::make_command<cmd_motor>       ("motor",        "motor <esc 1-4> <milliamps>"),
        windshell::make_command<cmd_motor_vel>   ("motor_vel",    "motor_vel <esc 1-4> <millirad/s>"),
        windshell::make_command<cmd_bmotor>      ("bmotor",       "bmotor <esc 1-4> <milliamps> (reverse)"),
        windshell::make_command<cmd_bmotor_vel>  ("bmotor_vel",   "bmotor_vel <esc 1-4> <millirad/s> (reverse)"),
        windshell::make_command<cmd_motor_stop>  ("motor_stop",   "motor_stop"),
        windshell::make_command<cmd_drive>       ("drive",        "drive <vx_mm_s> <vy_mm_s> <wz_mrad_s>"),
        // 安全
        windshell::make_command<cmd_stop>        ("stop",         "stop (emergency stop)"),
        windshell::make_command<cmd_estop>        ("estop",        "estop"),
        windshell::make_command<cmd_resume>       ("resume",       "resume"),
        // PID / 限幅
        windshell::make_command<cmd_pid>          ("pid",          "pid <esc 0-4> <kp> <ki> <kd>"),
        windshell::make_command<cmd_speed_pid>    ("speed_pid",    "speed_pid <esc 0-4> <kp> <ki> <kd>"),
        windshell::make_command<cmd_current_pid>  ("current_pid",  "current_pid <esc 0-4> <kp> <ki> <kd>"),
        windshell::make_command<cmd_cascade>      ("cascade",      "cascade speed current|speed speed"),
        windshell::make_command<cmd_speed_limits> ("speed_limits", "speed_limits <esc 0-4> <integral> <max_a>"),
        // 航向补偿
        windshell::make_command<cmd_yaw>          ("yaw",          "yaw  (show heading compensation state)"),
        windshell::make_command<cmd_yaw_switch>   ("yaw_switch",   "yaw on|off"),
        windshell::make_command<cmd_yaw_pid>      ("yaw_pid",      "yaw_pid <kp> <kd>"),
        windshell::make_command<cmd_yaw_limit>    ("yaw_limit",    "yaw_limit <max_rad_s> <deadband_rad_s>"),
        // 特殊动作
        windshell::make_command<cmd_onwall>       ("onwall",       "onwall [deg] [time_s]"),
        windshell::make_command<cmd_wheelhold>    ("wheelhold",    "wheelhold on|off"),
        windshell::make_command<cmd_poshold>      ("poshold",      "poshold on|off  (hold position when sticks centred)"),
        windshell::make_command<cmd_yaw_follow>   ("yaw_follow",   "yaw_follow on|off  (heading hold follows the S switch)"),
        // 小陀螺波形
        windshell::make_command<cmd_spin>         ("spin",         "spin  (show spin waveform state)"),
        windshell::make_command<cmd_spin_wave>    ("spin_wave",    "spin_wave const|sine|bias"),
        windshell::make_command<cmd_spin_rate>    ("spin_rate",    "spin_rate <rad_per_s>"),
        windshell::make_command<cmd_spin_sine>    ("spin_sine",    "spin_sine <amp_rad_s> <freq_hz>"),
        // ---- 机械臂组在此行下方追加 cmd 条目 ----
        windshell::make_command<cmd_arm_status>     ("arm_status",     "arm_status"),
        windshell::make_command<cmd_arm_enable>     ("arm_enable",     "arm_enable"),
        windshell::make_command<cmd_arm_disable>    ("arm_disable",    "arm_disable"),
        windshell::make_command<cmd_arm_clear>      ("arm_clear",      "arm_clear"),
        windshell::make_command<cmd_arm_zero>       ("arm_zero",       "arm_zero (disabled only)"),
        windshell::make_command<cmd_arm_limit>      ("arm_limit",      "arm_limit <min_rad> <max_rad>"),
        windshell::make_command<cmd_arm_posvel>     ("arm_posvel",     "arm_posvel <pos_rad> <vel_rad_s>"),
        windshell::make_command<cmd_arm_mit>        ("arm_mit",        "arm_mit <pos> <vel> <kp> <kd> <t_ff>"),
        windshell::make_command<cmd_arm_damp>       ("arm_damp",       "arm_damp <kd>"),
        windshell::make_command<cmd_arm_torque>     ("arm_torque",     "arm_torque <t_ff_nm>"),
        windshell::make_command<cmd_arm_grav_bench> ("arm_grav_bench", "arm_grav_bench (DWT gravity timing)"),
        windshell::make_command<cmd_arm_grav_cfg>   ("arm_grav_cfg",   "arm_grav_cfg <0:single|1:casadi> <mass|jidx> <com_m> <zero_off> <dir +1|-1>"),
        windshell::make_command<cmd_arm_grav_imu>   ("arm_grav_imu",   "arm_grav_imu <0|1>"),
        windshell::make_command<cmd_arm_friction>   ("arm_friction",   "arm_friction <tc0_nm> <viscous_b>"),
        windshell::make_command<cmd_arm_drag>       ("arm_drag",       "arm_drag <kd> <scale>"),
        windshell::make_command<cmd_arm_track_start>("arm_track_start","arm_track_start <order 3|5> <kp> <kd>"),
        windshell::make_command<cmd_arm_sim_cc>     ("arm_sim_cc",     "arm_sim_cc <0:off|1:sine|2:step> <amp_rad> <freq_hz>"),
        windshell::make_command<cmd_arm_save>       ("arm_save",       "arm_save (persist tuned arm params to Flash)"),
        windshell::make_command<cmd_arm_load>       ("arm_load",       "arm_load (reload saved arm params from Flash)"),
    };

    alignas(32) windshell::DmaRingBuffer<256> g_rb __attribute__((section(".RAM_D2")));
    windshell::Shell shell(CMD_TABLE, hw_uart_print);

    struct InputBatch
    {
        char   data[g_rb.size()];
        size_t size;

        void feed(std::string_view span)
        {
            size += span.copy(data + size, span.size());
        }
    };
} // anonymous namespace

extern "C" void StartShellTask(void*)
{
    auto& uart = ZENITH_DEBUG_UART;
    g_rb.reset();
    if (HAL_UART_Receive_DMA(&uart, g_rb.data(), g_rb.size()) != HAL_OK)
    {
        log_err("WindShell: UART RX DMA init failed");
        osThreadExit();
    }

    static InputBatch batch;
    shell.show_prompt();
    for (;;)
    {
        const auto ndtr = __HAL_DMA_GET_COUNTER(uart.hdmarx);
        batch.size = 0;
        const auto result = g_rb.sync_and_feed(batch, ndtr);
        if (result.status == windshell::DmaSyncStatus::invalid_ndtr)
        {
            log_err("WindShell: invalid UART RX DMA count");
            osThreadExit();
        }
        shell.feed(std::string_view(batch.data, result.bytes_fed));
        osDelay(1);
    }
}
