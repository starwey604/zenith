#include "shell_task.hpp"

#include "arm_task.hpp"
#include "casadi_zenith_arm.h"
#include "cmd_queue.hpp"
#include "cmsis_os2.h"
#include "fdcan.h"
#include "flash.hpp"
#include "kvdb_service.h"
#include "logging.h"
#include "motor_base.hpp"
#include "power.hpp"
#include "state.hpp"
#include "usart.h"

#include <cinttypes>
#include <cmath>
#include <cstring>
#include <windshell.hpp>

namespace
{
    void hw_uart_print(const std::string_view str)
    {
        log_raw(str.data(), static_cast<int>(str.size()));
    }

    void cmd_send_buzzer(int tone, int times, int duration)
    {
        if (tone < 1 || tone > 7)
        {
            log_inf("[Buzzer] tone must be 1~7");
            return;
        }
        if (times < 1 || times > 15 || duration < 1 || duration > 511)
        {
            log_inf("[Buzzer] times must be 1..15 and duration 1..511 ms");
            return;
        }

        const auto status = cmd::push(BuzzerCmd{
            .tone = static_cast<uint16_t>(tone), .times = static_cast<uint16_t>(times),
            .duration = static_cast<uint16_t>(duration)
        });
        if (status == osOK)
            log_inf("[Buzzer] queued");
        else
            log_err("[Buzzer] queue error: %d", status);
    }

    void cmd_sys_info()
    {
        log_inf("Zenith Firmware on DM-MC02 (STM32H723VGT6)");
    }

    constexpr uint32_t FLASH_TEST_ADDR = 0x007FE000;

    void cmd_flash_test()
    {
        log_inf("--- W25Q64 Flash Test ---");

        flash::Status st = flash::init();
        if (st != flash::Status::OK)
        {
            log_err("Init FAIL (%d)", static_cast<int>(st));
            return;
        }
        log_inf("[1/5] Init OK");

        flash::ID id{};
        if (flash::read_id(id) != flash::Status::OK)
        {
            log_err("Read flash ID failed");
            return;
        }
        log_inf("      ID: %02X %02X %02X", id.manufacturer_id, id.memory_type, id.capacity);

        if (flash::erase_sector_4k(FLASH_TEST_ADDR) != flash::Status::OK)
        {
            log_err("[2/5] Erase FAIL");
            return;
        }
        log_inf("[2/5] Erase sector @ 0x%08lX OK", static_cast<unsigned long>(FLASH_TEST_ADDR));

        {
            uint8_t rd[32] = {};
            bool all_ff = flash::read(FLASH_TEST_ADDR, rd, sizeof(rd)) == flash::Status::OK;
            for (unsigned i = 0; i < sizeof(rd); ++i)
            {
                if (rd[i] != 0xFF) { all_ff = false; break; }
            }
            log_inf("[3/5] Read after erase: %s", all_ff ? "OK" : "FAIL (not all 0xFF)");
        }

        {
            static uint8_t wr[256];
            static uint8_t rd[256];
            for (unsigned i = 0; i < sizeof(wr); ++i)
                wr[i] = static_cast<uint8_t>(i & 0xFF);

            if (flash::write(FLASH_TEST_ADDR, wr, sizeof(wr)) != flash::Status::OK)
            {
                log_err("[4/5] Write FAIL");
                return;
            }
            const bool match = flash::read(FLASH_TEST_ADDR, rd, sizeof(rd)) == flash::Status::OK &&
                               std::memcmp(wr, rd, sizeof(wr)) == 0;
            log_inf("[4/5] Write 256 bytes: %s", match ? "OK" : "FAIL (mismatch)");
        }

        {
            if (flash::erase_sector_4k(FLASH_TEST_ADDR) != flash::Status::OK)
            {
                log_err("[5/5] Erase FAIL");
                return;
            }

            constexpr uint32_t xaddr = FLASH_TEST_ADDR + 200;
            uint8_t wr[128];
            uint8_t rd[128] = {};
            for (unsigned i = 0; i < sizeof(wr); ++i)
                wr[i] = static_cast<uint8_t>(0xA5);

            if (flash::write(xaddr, wr, sizeof(wr)) != flash::Status::OK)
            {
                log_err("[5/5] Write FAIL");
                return;
            }
            const bool match = flash::read(xaddr, rd, sizeof(rd)) == flash::Status::OK &&
                               std::memcmp(wr, rd, sizeof(wr)) == 0;
            log_inf("[5/5] Cross-page write: %s", match ? "OK" : "FAIL (mismatch)");
        }

        log_inf("--- Test Complete ---");
    }

    fdb_kvdb_t lookup_db(std::string_view key, char (&key_buf)[FDB_KV_NAME_MAX])
    {
        if (!kvdb_service_is_ready())
        {
            log_err("KVDB not initialized");
            return nullptr;
        }
        if (key.size() >= sizeof(key_buf))
        {
            log_err("KV key too long");
            return nullptr;
        }
        key.copy(key_buf, key.size());
        key_buf[key.size()] = '\0';
        return kvdb_service_get();
    }

    void cmd_kv_set(std::string_view key, std::string_view value)
    {
        char key_buf[FDB_KV_NAME_MAX];
        auto db = lookup_db(key, key_buf);
        if (!db) return;

        char val_buf[windshell::DefaultShellConfig::max_line_length + 1];
        value.copy(val_buf, value.size());
        val_buf[value.size()] = '\0';
        fdb_err_t err = fdb_kv_set(db, key_buf, val_buf);
        if (err == FDB_NO_ERR)
            log_inf("KV set OK : '%s' = '%s'", key_buf, val_buf);
        else
            log_err("KV set FAIL: %d", static_cast<int>(err));
    }

    void cmd_kv_get(std::string_view key)
    {
        char key_buf[FDB_KV_NAME_MAX];
        auto db = lookup_db(key, key_buf);
        if (!db) return;

        char val_buf[256];
        fdb_blob blob{};
        const size_t len = fdb_kv_get_blob(db, key_buf,
                                           fdb_blob_make(&blob, val_buf, sizeof(val_buf) - 1));
        if (len > 0) {
            val_buf[len] = '\0';
            log_inf("KV get: '%s' = '%s'", key_buf, val_buf);
        } else {
            log_inf("KV get: '%s' not found", key_buf);
        }
    }

    void cmd_kv_del(std::string_view key)
    {
        char key_buf[FDB_KV_NAME_MAX];
        auto db = lookup_db(key, key_buf);
        if (!db) return;

        fdb_err_t err = fdb_kv_del(db, key_buf);
        if (err == FDB_NO_ERR)
            log_inf("KV del OK : '%s'", key_buf);
        else
            log_err("KV del FAIL: %d", static_cast<int>(err));
    }

    void cmd_imu()
    {
        const auto s = state::get<ImuState>();
        log_inf("accel (m/s^2): %.3f %.3f %.3f", s.accel.x, s.accel.y, s.accel.z);
        log_inf("gyro (rad/s): %.3f %.3f %.3f", s.gyro.x, s.gyro.y, s.gyro.z);
        log_inf("quat (w x y z): %.4f %.4f %.4f %.4f", s.quat.w, s.quat.x, s.quat.y, s.quat.z);
        log_inf("euler (pitch roll yaw, rad): %.3f %.3f %.3f",
                s.euler_angle.pitch, s.euler_angle.roll, s.euler_angle.yaw);
    }

    void cmd_can_diag()
    {
        FDCAN_HandleTypeDef* buses[] = {&hfdcan1, &hfdcan2, &hfdcan3};
        unsigned number = 0;
        for (auto* bus : buses)
        {
            const auto d = motor::MotorBase::snapshotCanBusDiag(bus);
            log_inf("FDCAN%u registered=%" PRIu32 " tx_ok=%" PRIu32 " tx_fail=%" PRIu32
                    " rx_irq=%" PRIu32 " rx_msg=%" PRIu32 " rx_unknown=%" PRIu32
                    " rx_lost=%" PRIu32 " lec=%" PRIu32 " bus_off=%" PRIu32
                    " tec=%" PRIu32 " rec=%" PRIu32,
                    ++number, motor::MotorBase::registeredCount(bus), d.tx_ok, d.tx_fail,
                    d.rx_irq, d.rx_msg, d.rx_unknown, d.rx_fifo0_lost_evt, d.lec, d.bus_off,
                    d.tx_error_cnt, d.rx_error_cnt);
        }
    }

    void cmd_power_status()
    {
        log_inf("PMOS enable: 24V_1=%d 24V_2=%d 5V=%d",
                power::is24v1Enabled(), power::is24v2Enabled(), power::is5vEnabled());
    }

    void cmd_arm_status()
    {
        const auto t = arm::getTelemetry();
        const auto s = state::get<ArmState>();
        log_inf("[Arm] online=%d enabled=%d switching=%d mode=%s fault=%s",
                t.online ? 1 : 0, t.enabled ? 1 : 0, t.mode_switching ? 1 : 0,
                arm::modeStr(t.control_mode), arm::faultStr(t.fault));
        log_inf("[Arm] pos=%.4f rad  vel=%.4f rad/s  tor=%.4f N*m  dm_status=0x%X (%s)",
                t.position_rad, t.speed_rad_s, t.torque_nm,
                static_cast<unsigned>(t.raw_status), arm::dmStatusStr(t.raw_status));
        log_inf("[Arm] target: p=%.3f v=%.3f kp=%.2f kd=%.2f t_ff=%.3f  limit=[%.2f, %.2f]",
                t.target_pos_rad, t.target_vel_rad_s, t.target_kp, t.target_kd, t.target_torque_nm,
                t.soft_min_rad, t.soft_max_rad);
        log_inf("[Arm] rx=%" PRIu32 " loop=%" PRIu32 " ArmState0=(p=%.4f v=%.4f st=0x%X mask=0x%X)",
                t.rx_count, t.loop_count, s.position_rad[0], s.speed_rad_s[0],
                static_cast<unsigned>(s.status[0]), static_cast<unsigned>(s.online_mask));
    }

    void cmd_arm_enable()
    {
        const auto t = arm::getTelemetry();
        if (!t.online)
        {
            log_err("[Arm] Motor offline; cannot enable");
            return;
        }
        if (t.position_rad < t.soft_min_rad || t.position_rad > t.soft_max_rad)
        {
            log_err("[Arm] Position %.3f rad outside soft limit [%.3f, %.3f]; move inside or adjust limit first",
                    t.position_rad, t.soft_min_rad, t.soft_max_rad);
            return;
        }
        arm::SingleJointCommand cmd{};
        cmd.kind = arm::CommandKind::Enable;
        arm::submitCommand(cmd);
        log_inf("[Arm] Enable requested (zero-torque MIT hold)");
    }

    void cmd_arm_disable()
    {
        arm::SingleJointCommand cmd{};
        cmd.kind = arm::CommandKind::Disable;
        arm::submitCommand(cmd);
        log_inf("[Arm] Disabled");
    }

    void cmd_arm_clear()
    {
        arm::SingleJointCommand cmd{};
        cmd.kind = arm::CommandKind::ClearError;
        arm::submitCommand(cmd);
        log_inf("[Arm] Clear error requested (motor stays disabled)");
    }

    void cmd_arm_zero()
    {
        const auto t = arm::getTelemetry();
        if (t.enabled || t.mode_switching)
        {
            log_err("[Arm] Disable motor first before setting zero");
            return;
        }
        if (!t.online)
        {
            log_err("[Arm] Motor offline; cannot set zero");
            return;
        }
        arm::SingleJointCommand cmd{};
        cmd.kind = arm::CommandKind::SetZero;
        arm::submitCommand(cmd);
        log_inf("[Arm] Zero point calibration command sent");
    }

    void cmd_arm_limit(float min_rad, float max_rad)
    {
        if (!std::isfinite(min_rad) || !std::isfinite(max_rad) || min_rad >= max_rad ||
            min_rad < -arm::SafetyLimits::kHardPosBound ||
            max_rad > arm::SafetyLimits::kHardPosBound)
        {
            log_err("[Arm] Invalid soft limit; require -%.1f <= min < max <= %.1f rad",
                    arm::SafetyLimits::kHardPosBound, arm::SafetyLimits::kHardPosBound);
            return;
        }
        arm::SingleJointCommand cmd{};
        cmd.kind = arm::CommandKind::SetSoftLimit;
        cmd.soft_min_rad = min_rad;
        cmd.soft_max_rad = max_rad;
        arm::submitCommand(cmd);
        log_inf("[Arm] Soft limit set to [%.3f, %.3f] rad", min_rad, max_rad);
    }

    void cmd_arm_posvel(float pos_rad, float vel_rad_s)
    {
        const auto t = arm::getTelemetry();
        if (!t.enabled && !t.mode_switching)
        {
            log_err("[Arm] Motor disabled; run arm_enable first");
            return;
        }
        const bool valid = std::isfinite(pos_rad) && std::isfinite(vel_rad_s) &&
                           pos_rad >= t.soft_min_rad && pos_rad <= t.soft_max_rad &&
                           vel_rad_s > 0.0f && vel_rad_s <= arm::SafetyLimits::kMaxPosVelSpeed;
        arm::SingleJointCommand cmd{};
        cmd.kind = arm::CommandKind::SetPosVel;
        cmd.p_des = pos_rad;
        cmd.v_des = vel_rad_s;
        arm::submitCommand(cmd);
        if (!valid)
        {
            log_err("[Arm] POS_VEL out of bounds (pos in [%.2f, %.2f], 0 < vel <= %.2f) -> safety disable",
                    t.soft_min_rad, t.soft_max_rad, arm::SafetyLimits::kMaxPosVelSpeed);
            return;
        }
        log_inf("[Arm] POS_VEL p=%.3f rad v=%.3f rad/s", pos_rad, vel_rad_s);
    }

    void cmd_arm_mit(float pos_rad, float vel_rad_s, float kp, float kd, float t_ff)
    {
        const auto t = arm::getTelemetry();
        if (!t.enabled && !t.mode_switching)
        {
            log_err("[Arm] Motor disabled; run arm_enable first");
            return;
        }
        const bool pos_ok = (kp == 0.0f)
                                ? std::isfinite(pos_rad)
                                : (std::isfinite(pos_rad) &&
                                   pos_rad >= t.soft_min_rad && pos_rad <= t.soft_max_rad);
        const bool valid = pos_ok &&
                           std::isfinite(vel_rad_s) && std::isfinite(kp) &&
                           std::isfinite(kd) && std::isfinite(t_ff) &&
                           std::fabs(vel_rad_s) <= arm::SafetyLimits::kMaxMitVel &&
                           kp >= 0.0f && kp <= arm::SafetyLimits::kMaxMitKp &&
                           kd >= 0.0f && kd <= arm::SafetyLimits::kMaxMitKd &&
                           std::fabs(t_ff) <= arm::SafetyLimits::kMaxMitTorque;
        arm::SingleJointCommand cmd{};
        cmd.kind = arm::CommandKind::SetMit;
        cmd.p_des = pos_rad;
        cmd.v_des = vel_rad_s;
        cmd.kp = kp;
        cmd.kd = kd;
        cmd.t_ff = t_ff;
        arm::submitCommand(cmd);
        if (!valid)
        {
            log_err("[Arm] MIT out of bounds (pos in [%.2f, %.2f], |v|<=%.1f, kp<=%.1f, kd<=%.1f, |t|<=%.1f) -> safety disable",
                    t.soft_min_rad, t.soft_max_rad, arm::SafetyLimits::kMaxMitVel,
                    arm::SafetyLimits::kMaxMitKp, arm::SafetyLimits::kMaxMitKd,
                    arm::SafetyLimits::kMaxMitTorque);
            return;
        }
        log_inf("[Arm] MIT p=%.3f v=%.3f kp=%.2f kd=%.2f t_ff=%.3f",
                pos_rad, vel_rad_s, kp, kd, t_ff);
    }

    void cmd_arm_damp(float kd)
    {
        cmd_arm_mit(0.0f, 0.0f, 0.0f, kd, 0.0f);
    }

    void cmd_arm_torque(float t_ff)
    {
        cmd_arm_mit(0.0f, 0.0f, 0.0f, 0.0f, t_ff);
    }

    void cmd_arm_grav_bench()
    {
        // Enable DWT cycle counter for sub-microsecond timing on STM32H7.
        CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
        DWT->CYCCNT = 0U;
        DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

        const float g_nom[3] = {0.0f, 0.0f, -9.80665f};
        const float q_zero[ZENITH_ARM_NQ] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        const float q_reach[ZENITH_ARM_NQ] = {0.0f, 0.2f, 2.8f, 0.0f, 1.57f, 0.0f};
        float tau_zero[ZENITH_ARM_NTAU]{};
        float tau_reach[ZENITH_ARM_NTAU]{};

        // Measure single-call latency (cold/single) and 1000-call steady average.
        const uint32_t t0 = DWT->CYCCNT;
        (void)compute_gravity_easy(q_zero, g_nom, tau_zero);
        const uint32_t single_cycles = DWT->CYCCNT - t0;

        (void)compute_gravity_easy(q_reach, g_nom, tau_reach);

        constexpr uint32_t kIters = 1000U;
        volatile float sink = 0.0f;
        float q_iter[ZENITH_ARM_NQ] = {0.4f, 0.7f, 1.6f, 0.3f, 1.1f, -0.5f};
        float tau_iter[ZENITH_ARM_NTAU]{};
        const uint32_t t_start = DWT->CYCCNT;
        for (uint32_t i = 0; i < kIters; ++i)
        {
            q_iter[1] = 0.7f + 0.0005f * static_cast<float>(i);
            (void)compute_gravity_easy(q_iter, g_nom, tau_iter);
            sink += tau_iter[1];
        }
        const uint32_t batch_cycles = DWT->CYCCNT - t_start;
        (void)sink;

        const float cpu_mhz = static_cast<float>(SystemCoreClock) * 1e-6f;
        const float single_us = static_cast<float>(single_cycles) / cpu_mhz;
        const float avg_cycles = static_cast<float>(batch_cycles) / static_cast<float>(kIters);
        const float avg_us = avg_cycles / cpu_mhz;

        log_inf("[GravBench] SYSCLK=%.1f MHz  single=%" PRIu32 " cyc (%.2f us)  avg1000=%.1f cyc (%.2f us)",
                cpu_mhz, single_cycles, single_us, avg_cycles, avg_us);
        log_inf("[GravBench] zero  tau=[%.4f, %.4f, %.4f, %.4f, %.4f, %.4f] N*m",
                tau_zero[0], tau_zero[1], tau_zero[2], tau_zero[3], tau_zero[4], tau_zero[5]);
        log_inf("[GravBench] reach tau=[%.4f, %.4f, %.4f, %.4f, %.4f, %.4f] N*m",
                tau_reach[0], tau_reach[1], tau_reach[2], tau_reach[3], tau_reach[4], tau_reach[5]);
    }

    constexpr windshell::Command CMD_TABLE[] = {
        windshell::make_command<cmd_sys_info>("info", "info"),
        windshell::make_command<cmd_imu>("imu", "imu"),
        windshell::make_command<cmd_can_diag>("can_diag", "can_diag"),
        windshell::make_command<cmd_power_status>("power_status", "power_status"),
        windshell::make_command<cmd_arm_status>("arm_status", "arm_status"),
        windshell::make_command<cmd_arm_enable>("arm_enable", "arm_enable"),
        windshell::make_command<cmd_arm_disable>("arm_disable", "arm_disable"),
        windshell::make_command<cmd_arm_clear>("arm_clear", "arm_clear"),
        windshell::make_command<cmd_arm_zero>("arm_zero", "arm_zero (disabled only)"),
        windshell::make_command<cmd_arm_limit>("arm_limit", "arm_limit <min_rad> <max_rad>"),
        windshell::make_command<cmd_arm_posvel>("arm_posvel", "arm_posvel <pos_rad> <vel_rad_s>"),
        windshell::make_command<cmd_arm_mit>("arm_mit", "arm_mit <pos> <vel> <kp> <kd> <t_ff>"),
        windshell::make_command<cmd_arm_damp>("arm_damp", "arm_damp <kd>"),
        windshell::make_command<cmd_arm_torque>("arm_torque", "arm_torque <t_ff_nm>"),
        windshell::make_command<cmd_arm_grav_bench>("arm_grav_bench", "arm_grav_bench (DWT gravity timing)"),
        windshell::make_command<cmd_send_buzzer>("buzzer", "buzzer <tone> <times> <duration_ms>"),
        windshell::make_command<cmd_flash_test>("flash_test", "flash_test (erases sector 0x007FE000)"),
        windshell::make_command<cmd_kv_set>("kv_set", "kv_set <key> <value>"),
        windshell::make_command<cmd_kv_get>("kv_get", "kv_get <key>"),
        windshell::make_command<cmd_kv_del>("kv_del", "kv_del <key>"),
    };

    alignas(32) windshell::DmaRingBuffer<256> g_rb __attribute__((section(".RAM_D2")));
    windshell::Shell shell(CMD_TABLE, hw_uart_print);

    // Copy both DMA spans before invoking handlers: UART echo and flash writes can block.
    struct InputBatch
    {
        char data[g_rb.size()];
        size_t size;

        void feed(std::string_view span)
        {
            size += span.copy(data + size, span.size());
        }
    };
}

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
