#include "arm_task.hpp"

#include "CustomControllerCodec.hpp"
#include "FreeRTOS.h"
#include "FrictionCompensator.hpp"
#include "HermiteInterpolator.hpp"
#include "casadi_zenith_arm.h"
#include "cmd_queue.hpp"
#include "cmsis_os2.h"
#include "dm_motor.hpp"
#include "fdcan.h"
#include "kvdb_service.h"
#include "logging.h"
#include "state.hpp"
#include "task.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace
{
    constexpr uint16_t kJointCanId = 0x01U;
    constexpr uint16_t kJointMasterId = 0x11U;
    constexpr uint32_t kControlPeriodMs = 4U; // 250 Hz for 6-axis 1 Mbps Classic CAN budget.
    constexpr float kControlDtSec = 0.004f;
    constexpr float kGravityNominal = 9.80665f;
    constexpr uint8_t kModeSwitchSettleCycles = 2U;
    constexpr uint32_t kSimPacketPeriodCycles = 8U; // 250 Hz / 8 = 31.25 Hz (~30 Hz VTM limit)
    constexpr float kTwoPi = 6.28318530718f;

    // Rotation from DM-MC02 IMU body frame to arm base_link frame (identity by default;
    // update during full-vehicle mounting calibration when MC02 is tilted/rotated).
    constexpr std::array<float, 9> kRImuToBase = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f,
    };

    constexpr std::array<uint8_t, 8> kEnableFrame = {0xFF, 0xFF, 0xFF, 0xFF,
                                                     0xFF, 0xFF, 0xFF, 0xFC};
    constexpr std::array<uint8_t, 8> kDisableFrame = {0xFF, 0xFF, 0xFF, 0xFF,
                                                      0xFF, 0xFF, 0xFF, 0xFD};

    uint16_t modeCmdId(const motor::DmMode dm_mode)
    {
        switch (dm_mode)
        {
        case motor::DmMode::POSVEL: return static_cast<uint16_t>((kJointCanId + 0x100U) & 0x7FFU);
        case motor::DmMode::VEL:    return static_cast<uint16_t>((kJointCanId + 0x200U) & 0x7FFU);
        case motor::DmMode::HYBRID: return static_cast<uint16_t>((kJointCanId + 0x300U) & 0x7FFU);
        case motor::DmMode::MIT:
        default:                    return kJointCanId;
        }
    }

    bool sendModeEnable(motor::DmMotor& joint, const motor::DmMode dm_mode)
    {
        if (dm_mode == motor::DmMode::MIT)
        {
            return joint.enable();
        }
        return motor::MotorBase::sendClassicFrame(&hfdcan1, modeCmdId(dm_mode),
                                                  kEnableFrame.data(), kEnableFrame.size());
    }

    bool sendModeDisable(motor::DmMotor& joint, const motor::DmMode dm_mode)
    {
        if (dm_mode == motor::DmMode::MIT)
        {
            return joint.disable();
        }
        return motor::MotorBase::sendClassicFrame(&hfdcan1, modeCmdId(dm_mode),
                                                  kDisableFrame.data(), kDisableFrame.size());
    }

    struct PendingAlert
    {
        uint32_t seq;
        arm::AlertCode alert;
        uint16_t motor_status;
        float pos_rad;
        float soft_min_rad;
        float soft_max_rad;
    };
    static_assert(std::is_trivially_copyable_v<PendingAlert>);

    std::atomic<uint32_t> g_cmd_seq{0};
    std::atomic<uint32_t> g_alert_seq{0};

    bool isFinite(const float x)
    {
        return std::isfinite(x);
    }

    bool isMotorFaultStatus(const uint16_t raw_status)
    {
        // DmStatus: 0 = Disabled, 1 = Enabled; any other code (encoder/voltage/current/temp/comm/overload) is a fault.
        return raw_status != static_cast<uint16_t>(motor::DmStatus::Disabled) &&
               raw_status != static_cast<uint16_t>(motor::DmStatus::Enabled);
    }

    void postAlert(const arm::AlertCode alert, const uint16_t motor_status,
                   const float pos_rad, const float soft_min, const float soft_max)
    {
        const uint32_t seq = g_alert_seq.fetch_add(1U, std::memory_order_acq_rel) + 1U;
        state::write(PendingAlert{
            .seq = seq,
            .alert = alert,
            .motor_status = motor_status,
            .pos_rad = pos_rad,
            .soft_min_rad = soft_min,
            .soft_max_rad = soft_max,
        });

        // Tiered non-blocking buzzer cues: L1=1 short beep, L2/L3=2 beeps, L4 fatal=3 urgent beeps.
        BuzzerCmd beep{};
        switch (alert)
        {
        case arm::AlertCode::L1ParamRejected:
            beep = {.tone = 5U, .times = 1U, .duration = 80U};
            break;
        case arm::AlertCode::L2SoftLimitWall:
        case arm::AlertCode::L3StreamTimeout:
            beep = {.tone = 6U, .times = 2U, .duration = 100U};
            break;
        case arm::AlertCode::L4Offline:
        case arm::AlertCode::L4MotorError:
            beep = {.tone = 7U, .times = 3U, .duration = 120U};
            break;
        case arm::AlertCode::None:
            return;
        }
        (void)cmd::push(beep, 0U, 0U);
    }

    // Low-priority logger + boot-time FlashDB parameter autoloader so the 250 Hz
    // realtime arm loop never blocks on UART DMA or Flash mutexes.
    void alertLoggerTask(void*)
    {
        uint32_t last_seen = 0U;
        bool autoload_done = false;
        uint32_t autoload_wait_ticks = 0U;
        for (;;)
        {
            if (!autoload_done)
            {
                if (kvdb_service_is_ready())
                {
                    (void)arm::loadParamsFromFlash(false);
                    autoload_done = true;
                }
                else if (++autoload_wait_ticks >= 100U) // Give up after 5 s
                {
                    autoload_done = true;
                }
            }

            const auto alert = state::get<PendingAlert>();
            if (alert.seq != last_seen)
            {
                last_seen = alert.seq;
                switch (alert.alert)
                {
                case arm::AlertCode::L1ParamRejected:
                    log_wrn("[Arm L1] Invalid/out-of-range command rejected (kept safe state)");
                    break;
                case arm::AlertCode::L2SoftLimitWall:
                    log_wrn("[Arm L2] Soft limit [%.3f, %.3f] reached at pos=%.3f -> elastic wall / SafeDampHold",
                            alert.soft_min_rad, alert.soft_max_rad, alert.pos_rad);
                    break;
                case arm::AlertCode::L3StreamTimeout:
                    log_wrn("[Arm L3] Custom controller stream lost -> SafeDampHold (gravity+damping)");
                    break;
                case arm::AlertCode::L4Offline:
                    log_err("[Arm L4 FATAL] CAN offline (>%lu ms) -> FaultDisabled",
                            static_cast<unsigned long>(arm::SafetyLimits::kOnlineTimeoutMs));
                    break;
                case arm::AlertCode::L4MotorError:
                    log_err("[Arm L4 FATAL] DmStatus=0x%X (%s) -> FaultDisabled",
                            static_cast<unsigned>(alert.motor_status),
                            arm::dmStatusStr(alert.motor_status));
                    break;
                case arm::AlertCode::None:
                    break;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }

    void startAlertLogger()
    {
        static StackType_t stack[512];
        static StaticTask_t tcb;
        static std::atomic_flag started{};
        if (!started.test_and_set())
        {
            xTaskCreateStatic(alertLoggerTask, "ArmAlert", std::size(stack), nullptr,
                              tskIDLE_PRIORITY + 1, stack, &tcb);
        }
    }

    // Compute base-frame gravity vector g_base[3] (m/s^2) from ImuState quaternion (Mahony convention).
    void computeBaseGravity(const bool use_imu, float g_base[3])
    {
        if (!use_imu)
        {
            g_base[0] = 0.0f;
            g_base[1] = 0.0f;
            g_base[2] = -kGravityNominal;
            return;
        }
        const auto imu = state::get<ImuState>();
        const float q0 = imu.quat.w;
        const float q1 = imu.quat.x;
        const float q2 = imu.quat.y;
        const float q3 = imu.quat.z;
        const float n2 = q0 * q0 + q1 * q1 + q2 * q2 + q3 * q3;
        if (!isFinite(n2) || n2 < 0.25f)
        {
            g_base[0] = 0.0f;
            g_base[1] = 0.0f;
            g_base[2] = -kGravityNominal;
            return;
        }
        const float inv_n2 = 1.0f / n2;
        // World +Z unit vector expressed in IMU body frame (matches Mahony.hpp).
        const float ux = 2.0f * (q1 * q3 - q0 * q2) * inv_n2;
        const float uy = 2.0f * (q0 * q1 + q2 * q3) * inv_n2;
        const float uz = (q0 * q0 - q1 * q1 - q2 * q2 + q3 * q3) * inv_n2;
        const float gx_imu = -kGravityNominal * ux;
        const float gy_imu = -kGravityNominal * uy;
        const float gz_imu = -kGravityNominal * uz;

        g_base[0] = kRImuToBase[0] * gx_imu + kRImuToBase[1] * gy_imu + kRImuToBase[2] * gz_imu;
        g_base[1] = kRImuToBase[3] * gx_imu + kRImuToBase[4] * gy_imu + kRImuToBase[5] * gz_imu;
        g_base[2] = kRImuToBase[6] * gx_imu + kRImuToBase[7] * gy_imu + kRImuToBase[8] * gz_imu;
    }

    // L2 elastic soft-limit wall: gently pushes the arm back inside [soft_min, soft_max]
    // without ever cutting power mid-air.
    float computeSoftWallTorque(const float q, const float dq,
                                const float soft_min, const float soft_max)
    {
        float tau = 0.0f;
        if (q < soft_min)
        {
            const float pen = soft_min - q;
            const float damp = (dq < 0.0f) ? (-arm::SafetyLimits::kSoftWallKd * dq) : 0.0f;
            tau = arm::SafetyLimits::kSoftWallKp * pen + damp;
        }
        else if (q > soft_max)
        {
            const float pen = soft_max - q; // negative
            const float damp = (dq > 0.0f) ? (-arm::SafetyLimits::kSoftWallKd * dq) : 0.0f;
            tau = arm::SafetyLimits::kSoftWallKp * pen + damp;
        }
        return std::clamp(tau, -arm::SafetyLimits::kSoftWallMaxTorque,
                          arm::SafetyLimits::kSoftWallMaxTorque);
    }

    enum class SwitchStep : uint8_t
    {
        Idle = 0,
        DisableFirst,
        WriteMode,
        WaitSettle,
        EnableMotor,
    };

    struct JointController
    {
        bool enabled{false};
        arm::ControlMode mode{arm::ControlMode::Disabled};
        motor::DmMode active_dm_mode{motor::DmMode::MIT};
        bool dm_mode_synced{false};

        float target_pos{0.0f};
        float target_vel{0.0f};
        float target_kp{0.0f};
        float target_kd{0.0f};
        float target_tff{0.0f};

        float soft_min{arm::SafetyLimits::kDefaultSoftPosMin};
        float soft_max{arm::SafetyLimits::kDefaultSoftPosMax};

        // A3 gravity & friction parameters
        arm::GravityModelKind grav_model{arm::GravityModelKind::SinglePendulum};
        uint8_t urdf_joint_idx{1U}; // Default to URDF joint_2 (main shoulder pitch) when using CasADi on 1 joint
        float grav_mass_kg{0.0f};   // 0 kg by default on unloaded bench motor
        float grav_com_m{0.20f};
        float grav_zero_off_rad{0.0f};
        float grav_dir_sign{1.0f};
        float grav_scale{1.0f};
        float grav_ramp{0.0f};      // 0..1 smooth 200 ms ramp on GravityComp entry
        float drag_kd{0.3f};
        bool use_imu_gravity{false};
        FrictionCompensator friction{FrictionConfig{.tc0 = 0.0f, .f_L = 0.0f, .B = 0.0f, .alpha = 5.0f}};

        float last_grav_tau{0.0f};
        float last_wall_tau{0.0f};
        float last_fric_tau{0.0f};

        // A4 custom-controller tracking & built-in 30 Hz simulator
        algo::HermiteInterpolator<ZENITH_ARM_NQ> interp{};
        float track_kp{8.0f};
        float track_kd{0.6f};
        uint32_t last_cc_rx_count{0U};
        uint32_t cc_rx_ok{0U};
        uint32_t cc_rx_bad{0U};
        uint32_t last_cc_pkt_ms{0U};
        bool cc_decelerating{false};
        bool cc_timed_out{false};

        arm::SimWaveKind sim_wave{arm::SimWaveKind::Off};
        float sim_amp_rad{0.8f};
        float sim_freq_hz{0.5f};
        uint32_t sim_tick{0U};
        uint8_t sim_seq{0U};

        // Protection state
        arm::AlertCode last_alert{arm::AlertCode::None};
        uint16_t fault_motor_status{0U};
        bool motor_fault_reported{false};
        bool soft_limit_alerted{false};
        bool stream_timeout_alerted{false};

        // Non-blocking CAN mode-switch FSM
        SwitchStep switch_step{SwitchStep::Idle};
        motor::DmMode pending_dm_mode{motor::DmMode::MIT};
        arm::ControlMode pending_ctrl_mode{arm::ControlMode::Disabled};
        bool enable_after_switch{false};
        uint8_t settle_ticks{0U};
        bool pending_clear_error{false};
        bool pending_set_zero{false};

        void syncInterpolatorLimits()
        {
            auto cfg = interp.config();
            cfg.q_min.fill(soft_min);
            cfg.q_max.fill(soft_max);
            cfg.v_max.fill(arm::SafetyLimits::kMaxPosVelSpeed);
            cfg.a_max.fill(15.0f);
            interp.configure(cfg);
        }

        void zeroTargets(const float hold_pos)
        {
            target_pos = hold_pos;
            target_vel = 0.0f;
            target_kp = 0.0f;
            target_kd = 0.0f;
            target_tff = 0.0f;
        }

        void enterDisabled(const float hold_pos, const arm::ControlMode target_mode)
        {
            const bool need_return_mit = (active_dm_mode != motor::DmMode::MIT) || !dm_mode_synced;
            enabled = false;
            mode = target_mode;
            grav_ramp = 0.0f;
            sim_wave = arm::SimWaveKind::Off;
            zeroTargets(hold_pos);
            if (need_return_mit)
            {
                pending_dm_mode = motor::DmMode::MIT;
                pending_ctrl_mode = target_mode;
                enable_after_switch = false;
                switch_step = SwitchStep::DisableFirst;
                settle_ticks = 0U;
            }
            else
            {
                switch_step = SwitchStep::Idle;
            }
        }

        void enterSafeDampHold(const float pos_rad, const arm::AlertCode reason)
        {
            const bool already_holding = (mode == arm::ControlMode::SafeDampHold);
            target_pos = std::clamp(pos_rad, soft_min, soft_max);
            target_vel = 0.0f;
            target_kp = 0.0f;
            target_kd = arm::SafetyLimits::kSafeHoldKd;
            target_tff = 0.0f;
            grav_ramp = 1.0f;
            last_alert = reason;
            beginModeSwitch(motor::DmMode::MIT, arm::ControlMode::SafeDampHold);
            if (!already_holding && reason != arm::AlertCode::None)
            {
                postAlert(reason, 0U, pos_rad, soft_min, soft_max);
            }
        }

        void tripL4Fatal(const arm::AlertCode code, const uint16_t motor_st, const float pos_rad)
        {
            const bool is_new = (mode != arm::ControlMode::FaultDisabled) ||
                                (last_alert != code) ||
                                (code == arm::AlertCode::L4MotorError && fault_motor_status != motor_st) ||
                                enabled;
            enterDisabled(pos_rad, arm::ControlMode::FaultDisabled);
            last_alert = code;
            fault_motor_status = motor_st;
            if (is_new)
            {
                postAlert(code, motor_st, pos_rad, soft_min, soft_max);
            }
        }

        void beginModeSwitch(const motor::DmMode dm_mode, const arm::ControlMode ctrl_mode)
        {
            pending_dm_mode = dm_mode;
            pending_ctrl_mode = ctrl_mode;
            enable_after_switch = true;
            if (dm_mode_synced && active_dm_mode == dm_mode)
            {
                if (enabled)
                {
                    mode = ctrl_mode;
                    switch_step = SwitchStep::Idle;
                    return;
                }
                mode = arm::ControlMode::Disabled;
                switch_step = SwitchStep::EnableMotor;
                settle_ticks = 0U;
                return;
            }
            enabled = false;
            mode = arm::ControlMode::Disabled;
            switch_step = SwitchStep::DisableFirst;
            settle_ticks = 0U;
        }

        float computeGravityTorque(const float pos_rad) const
        {
            if (grav_model == arm::GravityModelKind::SinglePendulum)
            {
                if (grav_mass_kg <= 0.0f || grav_com_m <= 0.0f)
                {
                    return 0.0f;
                }
                const float theta = grav_dir_sign * pos_rad + grav_zero_off_rad;
                return grav_dir_sign * grav_mass_kg * kGravityNominal * grav_com_m * std::cos(theta);
            }

            float q_urdf[ZENITH_ARM_NQ]{};
            const uint8_t idx = (urdf_joint_idx < ZENITH_ARM_NQ) ? urdf_joint_idx : 1U;
            q_urdf[idx] = grav_dir_sign * pos_rad + grav_zero_off_rad;
            float g_base[3]{};
            computeBaseGravity(use_imu_gravity, g_base);
            float tau_urdf[ZENITH_ARM_NTAU]{};
            if (compute_gravity_easy(q_urdf, g_base, tau_urdf) != 0)
            {
                return 0.0f;
            }
            const float raw = tau_urdf[idx];
            return isFinite(raw) ? (grav_dir_sign * raw) : 0.0f;
        }
    };
} // namespace

namespace arm
{
    void submitCommand(const SingleJointCommand& cmd)
    {
        SingleJointCommand stamped = cmd;
        stamped.seq = g_cmd_seq.fetch_add(1U, std::memory_order_acq_rel) + 1U;
        state::write(stamped);
    }

    SingleJointTelemetry getTelemetry()
    {
        return state::get<SingleJointTelemetry>();
    }

    bool saveParamsToFlash()
    {
        if (!kvdb_service_is_ready())
        {
            log_err("[Arm] FlashDB not ready; cannot save");
            return false;
        }
        const auto t = getTelemetry();
        PersistedParams p{};
        p.magic = PersistedParams::kMagic;
        p.version = PersistedParams::kVersion;
        p.grav_model = static_cast<uint8_t>(t.grav_model);
        p.urdf_joint_idx = t.urdf_joint_idx;
        p.use_imu_gravity = t.use_imu_gravity ? 1U : 0U;
        p.hermite_order = (t.hermite_order == 3U) ? 3U : 5U;
        p.soft_min_rad = t.soft_min_rad;
        p.soft_max_rad = t.soft_max_rad;
        p.grav_mass_kg = t.grav_mass_kg;
        p.grav_com_m = t.grav_com_m;
        p.grav_zero_off_rad = t.grav_zero_off_rad;
        p.grav_dir_sign = (t.grav_dir_sign < 0.0f) ? -1.0f : 1.0f;
        p.grav_scale = t.grav_scale;
        p.drag_kd = t.drag_kd;
        p.fric_tc0 = t.fric_tc0;
        p.fric_b = t.fric_b;
        p.track_kp = t.track_kp;
        p.track_kd = t.track_kd;

        fdb_blob blob{};
        const fdb_err_t err = fdb_kv_set_blob(
            kvdb_service_get(), PersistedParams::kKvKey,
            fdb_blob_make(&blob, &p, sizeof(p)));
        if (err != FDB_NO_ERR)
        {
            log_err("[Arm] FlashDB save failed (err=%d)", static_cast<int>(err));
            return false;
        }
        log_inf("[Arm] Saved to Flash: model=%s m=%.3f l=%.3f dir=%.0f scale=%.2f kd=%.2f tc0=%.3f lim=[%.2f,%.2f]",
                gravModelStr(t.grav_model), p.grav_mass_kg, p.grav_com_m, p.grav_dir_sign,
                p.grav_scale, p.drag_kd, p.fric_tc0, p.soft_min_rad, p.soft_max_rad);
        return true;
    }

    bool loadParamsFromFlash(const bool quiet)
    {
        if (!kvdb_service_is_ready())
        {
            if (!quiet) log_wrn("[Arm] FlashDB not ready; using defaults");
            return false;
        }
        PersistedParams p{};
        fdb_blob blob{};
        const size_t got = fdb_kv_get_blob(
            kvdb_service_get(), PersistedParams::kKvKey,
            fdb_blob_make(&blob, &p, sizeof(p)));
        if (got != sizeof(p) || p.magic != PersistedParams::kMagic || p.version != PersistedParams::kVersion)
        {
            if (!quiet) log_inf("[Arm] No saved Flash params found; using defaults");
            return false;
        }
        const bool valid =
            (p.grav_model <= 1U) && (p.urdf_joint_idx < ZENITH_ARM_NQ) &&
            (p.hermite_order == 3U || p.hermite_order == 5U) &&
            isFinite(p.soft_min_rad) && isFinite(p.soft_max_rad) &&
            p.soft_min_rad < p.soft_max_rad &&
            p.soft_min_rad >= -SafetyLimits::kHardPosBound &&
            p.soft_max_rad <= SafetyLimits::kHardPosBound &&
            isFinite(p.grav_mass_kg) && p.grav_mass_kg >= 0.0f && p.grav_mass_kg <= 10.0f &&
            isFinite(p.grav_com_m) && p.grav_com_m >= 0.0f && p.grav_com_m <= 1.0f &&
            isFinite(p.grav_zero_off_rad) &&
            (p.grav_dir_sign == 1.0f || p.grav_dir_sign == -1.0f) &&
            isFinite(p.grav_scale) && p.grav_scale >= 0.0f && p.grav_scale <= SafetyLimits::kMaxGravityScale &&
            isFinite(p.drag_kd) && p.drag_kd >= 0.0f && p.drag_kd <= SafetyLimits::kMaxMitKd &&
            isFinite(p.fric_tc0) && p.fric_tc0 >= 0.0f && p.fric_tc0 <= SafetyLimits::kMaxFrictionTc &&
            isFinite(p.fric_b) && p.fric_b >= 0.0f && p.fric_b <= SafetyLimits::kMaxFrictionB &&
            isFinite(p.track_kp) && p.track_kp >= 0.0f && p.track_kp <= SafetyLimits::kMaxMitKp &&
            isFinite(p.track_kd) && p.track_kd >= 0.0f && p.track_kd <= SafetyLimits::kMaxMitKd;
        if (!valid)
        {
            if (!quiet) log_wrn("[Arm] Saved Flash params failed validation; ignoring");
            return false;
        }

        SingleJointCommand cmd{};
        cmd.kind = CommandKind::ApplyPersisted;
        cmd.soft_min_rad = p.soft_min_rad;
        cmd.soft_max_rad = p.soft_max_rad;
        cmd.grav_model = static_cast<GravityModelKind>(p.grav_model);
        cmd.urdf_joint_idx = p.urdf_joint_idx;
        cmd.grav_mass_kg = p.grav_mass_kg;
        cmd.grav_com_m = p.grav_com_m;
        cmd.grav_zero_off_rad = p.grav_zero_off_rad;
        cmd.grav_dir_sign = p.grav_dir_sign;
        cmd.grav_scale = p.grav_scale;
        cmd.kd = p.drag_kd;
        cmd.use_imu_gravity = (p.use_imu_gravity != 0U);
        cmd.fric_tc0 = p.fric_tc0;
        cmd.fric_b = p.fric_b;
        cmd.kp = p.track_kp;
        cmd.v_des = p.track_kd; // carry track_kd cleanly
        cmd.hermite_order = p.hermite_order;
        submitCommand(cmd);

        if (!quiet)
        {
            log_inf("[Arm] Loaded Flash params: model=%s m=%.3f l=%.3f dir=%.0f scale=%.2f kd=%.2f tc0=%.3f lim=[%.2f,%.2f]",
                    gravModelStr(cmd.grav_model), p.grav_mass_kg, p.grav_com_m, p.grav_dir_sign,
                    p.grav_scale, p.drag_kd, p.fric_tc0, p.soft_min_rad, p.soft_max_rad);
        }
        return true;
    }

    const char* modeStr(const ControlMode mode)
    {
        switch (mode)
        {
        case ControlMode::Disabled:      return "DISABLED";
        case ControlMode::ReadyHold:     return "READY_HOLD";
        case ControlMode::PosVel:        return "POS_VEL";
        case ControlMode::MitDirect:     return "MIT";
        case ControlMode::GravityComp:   return "GRAVITY_COMP";
        case ControlMode::CustomTrack:   return "CUSTOM_TRACK";
        case ControlMode::SafeDampHold:  return "SAFE_DAMP_HOLD";
        case ControlMode::FaultDisabled: return "FAULT_DISABLED";
        default:                         return "UNKNOWN";
        }
    }

    const char* alertStr(const AlertCode alert)
    {
        switch (alert)
        {
        case AlertCode::None:            return "NONE";
        case AlertCode::L1ParamRejected: return "L1_PARAM_REJECTED";
        case AlertCode::L2SoftLimitWall: return "L2_SOFT_LIMIT_WALL";
        case AlertCode::L3StreamTimeout: return "L3_STREAM_TIMEOUT";
        case AlertCode::L4Offline:       return "L4_OFFLINE";
        case AlertCode::L4MotorError:    return "L4_MOTOR_ERROR";
        default:                         return "UNKNOWN";
        }
    }

    const char* gravModelStr(const GravityModelKind kind)
    {
        switch (kind)
        {
        case GravityModelKind::SinglePendulum: return "SINGLE";
        case GravityModelKind::Casadi6Dof:     return "CASADI_6DOF";
        default:                               return "UNKNOWN";
        }
    }

    const char* dmStatusStr(const uint16_t raw_status)
    {
        switch (raw_status)
        {
        case static_cast<uint16_t>(motor::DmStatus::Disabled):     return "Disabled";
        case static_cast<uint16_t>(motor::DmStatus::Enabled):      return "Enabled";
        case 0x2U:                                                 return "Motor Enc Uncal";
        case 0x3U:                                                 return "Output Enc Uncal";
        case 0x5U:
        case 0x7U:                                                 return "Encoder Error";
        case static_cast<uint16_t>(motor::DmStatus::OverVoltage):  return "Over Voltage";
        case static_cast<uint16_t>(motor::DmStatus::UnderVoltage): return "Under Voltage";
        case static_cast<uint16_t>(motor::DmStatus::OverCurrent):  return "Over Current";
        case static_cast<uint16_t>(motor::DmStatus::MosOverTemp):  return "MOS Over Temp";
        case static_cast<uint16_t>(motor::DmStatus::CoilOverTemp): return "Coil Over Temp";
        case static_cast<uint16_t>(motor::DmStatus::CommLost):     return "Comm Lost";
        case static_cast<uint16_t>(motor::DmStatus::Overload):     return "Overload";
        default:                                                   return "Unknown";
        }
    }
} // namespace arm

extern "C" void StartArmTask(void*)
{
    static motor::DmMotor joint(&hfdcan1, {.can_id = kJointCanId, .master_id = kJointMasterId});
    // Current bench motor is DM4340 (V4 STD firmware); swap back to J4310Model when using DM4310.
    joint.setModel(
        motor::J4340Model::P_MIN, motor::J4340Model::P_MAX,
        motor::J4340Model::V_MIN, motor::J4340Model::V_MAX,
        motor::J4340Model::T_MIN, motor::J4340Model::T_MAX,
        motor::J4340Model::KP_MIN, motor::J4340Model::KP_MAX,
        motor::J4340Model::KD_MIN, motor::J4340Model::KD_MAX);

    if (!motor::MotorBase::initBus(&hfdcan1))
    {
        log_err("Arm: FDCAN1 init failed");
        osThreadExit();
    }

    startAlertLogger();

    JointController ctrl{};
    ctrl.syncInterpolatorLimits();
    ctrl.enterDisabled(0.0f, arm::ControlMode::Disabled);

    uint32_t last_cmd_seq = 0U;
    uint32_t loop_count = 0U;
    uint32_t next_tick = osKernelGetTickCount();

    for (;;)
    {
        const auto fb = joint.feedback();
        const bool online = joint.isOnline(arm::SafetyLimits::kOnlineTimeoutMs);
        const uint16_t raw_status = fb.raw_status;
        const uint32_t now_ms = HAL_GetTick();

        // 1. Consume latest WindShell command with explicit transition guards.
        const auto cmd = state::get<arm::SingleJointCommand>();
        if (cmd.seq != last_cmd_seq)
        {
            last_cmd_seq = cmd.seq;
            switch (cmd.kind)
            {
            case arm::CommandKind::Disable:
                // L4 explicit operator disable/E-Stop is always allowed.
                ctrl.enterDisabled(fb.position_rad, arm::ControlMode::Disabled);
                ctrl.last_alert = arm::AlertCode::None;
                ctrl.fault_motor_status = 0U;
                ctrl.soft_limit_alerted = false;
                ctrl.stream_timeout_alerted = false;
                break;

            case arm::CommandKind::ClearError:
                // Guard: arm_clear returns to Disabled (never auto-enables).
                ctrl.enterDisabled(fb.position_rad, arm::ControlMode::Disabled);
                ctrl.last_alert = arm::AlertCode::None;
                ctrl.fault_motor_status = 0U;
                ctrl.motor_fault_reported = false;
                ctrl.soft_limit_alerted = false;
                ctrl.stream_timeout_alerted = false;
                ctrl.pending_clear_error = true;
                break;

            case arm::CommandKind::SetZero:
                if (!ctrl.enabled && !ctrl.enable_after_switch && online)
                {
                    ctrl.pending_set_zero = true;
                }
                break;

            case arm::CommandKind::SetSoftLimit:
                if (isFinite(cmd.soft_min_rad) && isFinite(cmd.soft_max_rad) &&
                    cmd.soft_min_rad < cmd.soft_max_rad &&
                    cmd.soft_min_rad >= -arm::SafetyLimits::kHardPosBound &&
                    cmd.soft_max_rad <= arm::SafetyLimits::kHardPosBound)
                {
                    ctrl.soft_min = cmd.soft_min_rad;
                    ctrl.soft_max = cmd.soft_max_rad;
                    ctrl.syncInterpolatorLimits();
                }
                else
                {
                    // L1 reject invalid limit without cutting power.
                    ctrl.last_alert = arm::AlertCode::L1ParamRejected;
                    postAlert(arm::AlertCode::L1ParamRejected, 0U, fb.position_rad, ctrl.soft_min, ctrl.soft_max);
                }
                break;

            case arm::CommandKind::Enable:
                if (ctrl.mode == arm::ControlMode::FaultDisabled)
                {
                    // Guard: must run arm_clear before re-enabling after a fatal fault.
                    ctrl.last_alert = arm::AlertCode::L1ParamRejected;
                    postAlert(arm::AlertCode::L1ParamRejected, raw_status, fb.position_rad, ctrl.soft_min, ctrl.soft_max);
                }
                else if (!online)
                {
                    ctrl.tripL4Fatal(arm::AlertCode::L4Offline, raw_status, fb.position_rad);
                }
                else if (isMotorFaultStatus(raw_status))
                {
                    ctrl.tripL4Fatal(arm::AlertCode::L4MotorError, raw_status, fb.position_rad);
                }
                else if (std::fabs(fb.position_rad) > arm::SafetyLimits::kHardPosBound)
                {
                    ctrl.last_alert = arm::AlertCode::L1ParamRejected;
                    postAlert(arm::AlertCode::L1ParamRejected, raw_status, fb.position_rad, ctrl.soft_min, ctrl.soft_max);
                }
                else
                {
                    ctrl.last_alert = arm::AlertCode::None;
                    ctrl.fault_motor_status = 0U;
                    ctrl.soft_limit_alerted = false;
                    ctrl.stream_timeout_alerted = false;
                    ctrl.zeroTargets(fb.position_rad);
                    ctrl.beginModeSwitch(motor::DmMode::MIT, arm::ControlMode::ReadyHold);
                }
                break;

            case arm::CommandKind::SetPosVel:
            {
                const bool valid = isFinite(cmd.p_des) && isFinite(cmd.v_des) &&
                                   cmd.p_des >= ctrl.soft_min && cmd.p_des <= ctrl.soft_max &&
                                   cmd.v_des > 0.0f && cmd.v_des <= arm::SafetyLimits::kMaxPosVelSpeed;
                if (!valid)
                {
                    // L1 reject dirty command, keep current safe state (never drop power).
                    ctrl.last_alert = arm::AlertCode::L1ParamRejected;
                    postAlert(arm::AlertCode::L1ParamRejected, 0U, fb.position_rad, ctrl.soft_min, ctrl.soft_max);
                    break;
                }
                if (!ctrl.enabled && !ctrl.enable_after_switch)
                {
                    break;
                }
                ctrl.target_pos = cmd.p_des;
                ctrl.target_vel = cmd.v_des;
                ctrl.target_kp = 0.0f;
                ctrl.target_kd = 0.0f;
                ctrl.target_tff = 0.0f;
                ctrl.beginModeSwitch(motor::DmMode::POSVEL, arm::ControlMode::PosVel);
                break;
            }

            case arm::CommandKind::SetMit:
            {
                const bool pos_ok = (cmd.kp == 0.0f)
                                        ? isFinite(cmd.p_des)
                                        : (isFinite(cmd.p_des) &&
                                           cmd.p_des >= ctrl.soft_min && cmd.p_des <= ctrl.soft_max);
                const bool valid = pos_ok &&
                                   isFinite(cmd.v_des) && isFinite(cmd.kp) &&
                                   isFinite(cmd.kd) && isFinite(cmd.t_ff) &&
                                   std::fabs(cmd.v_des) <= arm::SafetyLimits::kMaxMitVel &&
                                   cmd.kp >= 0.0f && cmd.kp <= arm::SafetyLimits::kMaxMitKp &&
                                   cmd.kd >= 0.0f && cmd.kd <= arm::SafetyLimits::kMaxMitKd &&
                                   std::fabs(cmd.t_ff) <= arm::SafetyLimits::kMaxMitTorque;
                if (!valid)
                {
                    // L1 reject dirty command without dropping a loaded arm.
                    ctrl.last_alert = arm::AlertCode::L1ParamRejected;
                    postAlert(arm::AlertCode::L1ParamRejected, 0U, fb.position_rad, ctrl.soft_min, ctrl.soft_max);
                    break;
                }
                if (!ctrl.enabled && !ctrl.enable_after_switch)
                {
                    break;
                }
                ctrl.target_pos = std::clamp(cmd.p_des, ctrl.soft_min, ctrl.soft_max);
                ctrl.target_vel = cmd.v_des;
                ctrl.target_kp = cmd.kp;
                ctrl.target_kd = cmd.kd;
                ctrl.target_tff = cmd.t_ff;
                ctrl.beginModeSwitch(motor::DmMode::MIT, arm::ControlMode::MitDirect);
                break;
            }

            case arm::CommandKind::ConfigGravity:
            {
                const bool valid = isFinite(cmd.grav_mass_kg) && isFinite(cmd.grav_com_m) &&
                                   isFinite(cmd.grav_zero_off_rad) && isFinite(cmd.grav_dir_sign) &&
                                   cmd.grav_mass_kg >= 0.0f && cmd.grav_mass_kg <= 10.0f &&
                                   cmd.grav_com_m >= 0.0f && cmd.grav_com_m <= 1.0f &&
                                   (cmd.grav_dir_sign == 1.0f || cmd.grav_dir_sign == -1.0f) &&
                                   cmd.urdf_joint_idx < ZENITH_ARM_NQ;
                if (!valid)
                {
                    ctrl.last_alert = arm::AlertCode::L1ParamRejected;
                    postAlert(arm::AlertCode::L1ParamRejected, 0U, fb.position_rad, ctrl.soft_min, ctrl.soft_max);
                    break;
                }
                ctrl.grav_model = cmd.grav_model;
                ctrl.urdf_joint_idx = cmd.urdf_joint_idx;
                ctrl.grav_mass_kg = cmd.grav_mass_kg;
                ctrl.grav_com_m = cmd.grav_com_m;
                ctrl.grav_zero_off_rad = cmd.grav_zero_off_rad;
                ctrl.grav_dir_sign = cmd.grav_dir_sign;
                break;
            }

            case arm::CommandKind::SetImuGravity:
                ctrl.use_imu_gravity = cmd.use_imu_gravity;
                break;

            case arm::CommandKind::SetFriction:
                if (isFinite(cmd.fric_tc0) && isFinite(cmd.fric_b) &&
                    cmd.fric_tc0 >= 0.0f && cmd.fric_tc0 <= arm::SafetyLimits::kMaxFrictionTc &&
                    cmd.fric_b >= 0.0f && cmd.fric_b <= arm::SafetyLimits::kMaxFrictionB)
                {
                    FrictionConfig fc = ctrl.friction.getConfig();
                    fc.tc0 = cmd.fric_tc0;
                    fc.B = cmd.fric_b;
                    ctrl.friction.setConfig(fc);
                }
                else
                {
                    ctrl.last_alert = arm::AlertCode::L1ParamRejected;
                    postAlert(arm::AlertCode::L1ParamRejected, 0U, fb.position_rad, ctrl.soft_min, ctrl.soft_max);
                }
                break;

            case arm::CommandKind::StartGravityDrag:
            {
                const bool valid = isFinite(cmd.kd) && isFinite(cmd.grav_scale) &&
                                   cmd.kd >= 0.0f && cmd.kd <= arm::SafetyLimits::kMaxMitKd &&
                                   cmd.grav_scale >= 0.0f && cmd.grav_scale <= arm::SafetyLimits::kMaxGravityScale;
                if (!valid)
                {
                    ctrl.last_alert = arm::AlertCode::L1ParamRejected;
                    postAlert(arm::AlertCode::L1ParamRejected, 0U, fb.position_rad, ctrl.soft_min, ctrl.soft_max);
                    break;
                }
                if (!ctrl.enabled && !ctrl.enable_after_switch)
                {
                    break;
                }
                ctrl.drag_kd = cmd.kd;
                ctrl.grav_scale = cmd.grav_scale;
                if (ctrl.mode != arm::ControlMode::GravityComp && ctrl.mode != arm::ControlMode::SafeDampHold)
                {
                    ctrl.grav_ramp = 0.0f; // 200 ms bumpless torque ramp on entry
                }
                ctrl.soft_limit_alerted = false;
                ctrl.beginModeSwitch(motor::DmMode::MIT, arm::ControlMode::GravityComp);
                break;
            }

            case arm::CommandKind::StartCustomTrack:
            {
                const bool valid = isFinite(cmd.kp) && isFinite(cmd.kd) &&
                                   cmd.kp >= 0.0f && cmd.kp <= arm::SafetyLimits::kMaxMitKp &&
                                   cmd.kd >= 0.0f && cmd.kd <= arm::SafetyLimits::kMaxMitKd &&
                                   (cmd.hermite_order == 3U || cmd.hermite_order == 5U);
                if (!valid)
                {
                    ctrl.last_alert = arm::AlertCode::L1ParamRejected;
                    postAlert(arm::AlertCode::L1ParamRejected, 0U, fb.position_rad, ctrl.soft_min, ctrl.soft_max);
                    break;
                }
                if (!ctrl.enabled && !ctrl.enable_after_switch)
                {
                    break;
                }
                ctrl.track_kp = cmd.kp;
                ctrl.track_kd = cmd.kd;
                ctrl.interp.setOrder(cmd.hermite_order == 3U
                                         ? algo::HermiteOrder::Cubic
                                         : algo::HermiteOrder::Quintic);
                // Mandatory guard: reset interpolator to current actual state so entry never jerks.
                std::array<float, ZENITH_ARM_NQ> q_now{};
                std::array<float, ZENITH_ARM_NQ> dq_now{};
                q_now[0] = fb.position_rad;
                dq_now[0] = fb.speed_rad_s;
                ctrl.interp.reset(q_now, dq_now);
                ctrl.last_cc_rx_count = state::get<CustomControllerState>().rx_count;
                ctrl.last_cc_pkt_ms = now_ms;
                ctrl.cc_decelerating = false;
                ctrl.cc_timed_out = false;
                ctrl.stream_timeout_alerted = false;
                ctrl.beginModeSwitch(motor::DmMode::MIT, arm::ControlMode::CustomTrack);
                break;
            }

            case arm::CommandKind::ConfigSimController:
            {
                const bool valid = isFinite(cmd.sim_amp_rad) && isFinite(cmd.sim_freq_hz) &&
                                   cmd.sim_amp_rad >= 0.0f && cmd.sim_amp_rad <= 2.5f &&
                                   cmd.sim_freq_hz >= 0.0f && cmd.sim_freq_hz <= 3.0f;
                if (!valid)
                {
                    ctrl.last_alert = arm::AlertCode::L1ParamRejected;
                    postAlert(arm::AlertCode::L1ParamRejected, 0U, fb.position_rad, ctrl.soft_min, ctrl.soft_max);
                    break;
                }
                ctrl.sim_wave = cmd.sim_wave;
                ctrl.sim_amp_rad = cmd.sim_amp_rad;
                ctrl.sim_freq_hz = cmd.sim_freq_hz;
                ctrl.sim_tick = 0U;
                break;
            }

            case arm::CommandKind::ApplyPersisted:
            {
                // Apply validated Flash params without ever changing enabled/disabled state.
                ctrl.soft_min = cmd.soft_min_rad;
                ctrl.soft_max = cmd.soft_max_rad;
                ctrl.syncInterpolatorLimits();
                ctrl.grav_model = cmd.grav_model;
                ctrl.urdf_joint_idx = cmd.urdf_joint_idx;
                ctrl.grav_mass_kg = cmd.grav_mass_kg;
                ctrl.grav_com_m = cmd.grav_com_m;
                ctrl.grav_zero_off_rad = cmd.grav_zero_off_rad;
                ctrl.grav_dir_sign = cmd.grav_dir_sign;
                ctrl.grav_scale = cmd.grav_scale;
                ctrl.drag_kd = cmd.kd;
                ctrl.use_imu_gravity = cmd.use_imu_gravity;
                FrictionConfig fc = ctrl.friction.getConfig();
                fc.tc0 = cmd.fric_tc0;
                fc.B = cmd.fric_b;
                ctrl.friction.setConfig(fc);
                ctrl.track_kp = cmd.kp;
                ctrl.track_kd = cmd.v_des;
                ctrl.interp.setOrder(cmd.hermite_order == 3U
                                         ? algo::HermiteOrder::Cubic
                                         : algo::HermiteOrder::Quintic);
                break;
            }

            case arm::CommandKind::None:
                break;
            }
        }

        // 2. Tiered safety supervision.
        const bool active = ctrl.enabled || (ctrl.switch_step != SwitchStep::Idle && ctrl.enable_after_switch);

        // L4 Hardware-fatal motor status check -> FaultDisabled.
        if (online && isMotorFaultStatus(raw_status))
        {
            if (active || !ctrl.motor_fault_reported)
            {
                ctrl.motor_fault_reported = true;
                ctrl.tripL4Fatal(arm::AlertCode::L4MotorError, raw_status, fb.position_rad);
            }
        }
        else if (online && !isMotorFaultStatus(raw_status))
        {
            ctrl.motor_fault_reported = false;
        }

        // L4 CAN offline check -> FaultDisabled.
        if (active && !online)
        {
            ctrl.tripL4Fatal(arm::AlertCode::L4Offline, raw_status, fb.position_rad);
        }

        // L2 Soft-limit check: NEVER drop power! In PosVel/MitDirect transition to SafeDampHold;
        // in GravityComp/CustomTrack/SafeDampHold apply elastic wall torque continuously.
        if (ctrl.enabled && online)
        {
            const bool out_of_soft = (fb.position_rad < ctrl.soft_min || fb.position_rad > ctrl.soft_max);
            if (out_of_soft)
            {
                if (ctrl.mode == arm::ControlMode::PosVel || ctrl.mode == arm::ControlMode::MitDirect)
                {
                    ctrl.enterSafeDampHold(fb.position_rad, arm::AlertCode::L2SoftLimitWall);
                    ctrl.soft_limit_alerted = true;
                }
                else if (!ctrl.soft_limit_alerted)
                {
                    ctrl.soft_limit_alerted = true;
                    ctrl.last_alert = arm::AlertCode::L2SoftLimitWall;
                    postAlert(arm::AlertCode::L2SoftLimitWall, 0U, fb.position_rad, ctrl.soft_min, ctrl.soft_max);
                }
            }
            else
            {
                ctrl.soft_limit_alerted = false;
            }
        }

        // 3. Emit exactly one CAN frame per 4 ms cycle (250 Hz steady bus cadence).
        ctrl.last_grav_tau = 0.0f;
        ctrl.last_wall_tau = 0.0f;
        ctrl.last_fric_tau = 0.0f;

        if (ctrl.pending_clear_error)
        {
            ctrl.pending_clear_error = false;
            (void)joint.clearError();
        }
        else if (ctrl.pending_set_zero)
        {
            ctrl.pending_set_zero = false;
            (void)joint.setZeroPoint();
        }
        else if (ctrl.switch_step != SwitchStep::Idle)
        {
            switch (ctrl.switch_step)
            {
            case SwitchStep::DisableFirst:
                (void)sendModeDisable(joint, ctrl.active_dm_mode);
                ctrl.switch_step = SwitchStep::WriteMode;
                break;
            case SwitchStep::WriteMode:
                (void)joint.switchControlMode(ctrl.pending_dm_mode);
                ctrl.active_dm_mode = ctrl.pending_dm_mode;
                ctrl.dm_mode_synced = true;
                ctrl.settle_ticks = kModeSwitchSettleCycles;
                ctrl.switch_step = SwitchStep::WaitSettle;
                break;
            case SwitchStep::WaitSettle:
                (void)sendModeDisable(joint, ctrl.active_dm_mode);
                if (ctrl.settle_ticks > 1U)
                {
                    --ctrl.settle_ticks;
                }
                else if (ctrl.enable_after_switch)
                {
                    ctrl.switch_step = SwitchStep::EnableMotor;
                }
                else
                {
                    ctrl.switch_step = SwitchStep::Idle;
                }
                break;
            case SwitchStep::EnableMotor:
                (void)sendModeEnable(joint, ctrl.active_dm_mode);
                ctrl.enabled = true;
                ctrl.mode = ctrl.pending_ctrl_mode;
                ctrl.enable_after_switch = false;
                ctrl.switch_step = SwitchStep::Idle;
                break;
            case SwitchStep::Idle:
                break;
            }
        }
        else if (ctrl.enabled)
        {
            if (ctrl.mode == arm::ControlMode::PosVel)
            {
                const float p = std::clamp(ctrl.target_pos, ctrl.soft_min, ctrl.soft_max);
                const float v = std::clamp(ctrl.target_vel, 0.0f, arm::SafetyLimits::kMaxPosVelSpeed);
                (void)joint.sendPosVelFrame(p, v);
            }
            else if (ctrl.mode == arm::ControlMode::ReadyHold ||
                     ctrl.mode == arm::ControlMode::MitDirect)
            {
                const float p = std::clamp(ctrl.target_pos, ctrl.soft_min, ctrl.soft_max);
                const float v = std::clamp(ctrl.target_vel,
                                           -arm::SafetyLimits::kMaxMitVel,
                                           arm::SafetyLimits::kMaxMitVel);
                const float kp = std::clamp(ctrl.target_kp, 0.0f, arm::SafetyLimits::kMaxMitKp);
                const float kd = std::clamp(ctrl.target_kd, 0.0f, arm::SafetyLimits::kMaxMitKd);
                const float tff = std::clamp(ctrl.target_tff,
                                             -arm::SafetyLimits::kMaxMitTorque,
                                             arm::SafetyLimits::kMaxMitTorque);
                (void)joint.sendMitFrame(p, v, kp, kd, tff);
            }
            else if (ctrl.mode == arm::ControlMode::GravityComp ||
                     ctrl.mode == arm::ControlMode::SafeDampHold)
            {
                constexpr float kRampStep = static_cast<float>(kControlPeriodMs) /
                                            static_cast<float>(arm::SafetyLimits::kGravityRampMs);
                ctrl.grav_ramp = std::min(1.0f, ctrl.grav_ramp + kRampStep);

                const float tau_g = ctrl.computeGravityTorque(fb.position_rad) *
                                    ctrl.grav_scale * ctrl.grav_ramp;
                const float tau_fric = ctrl.friction.calculate(fb.speed_rad_s, tau_g);
                const float tau_wall = computeSoftWallTorque(fb.position_rad, fb.speed_rad_s,
                                                             ctrl.soft_min, ctrl.soft_max);
                const float kd = (ctrl.mode == arm::ControlMode::SafeDampHold)
                                     ? arm::SafetyLimits::kSafeHoldKd
                                     : ctrl.drag_kd;
                const float tau_total = std::clamp(tau_g + tau_fric + tau_wall,
                                                   -arm::SafetyLimits::kMaxGravityTorque,
                                                   arm::SafetyLimits::kMaxGravityTorque);

                ctrl.last_grav_tau = tau_g;
                ctrl.last_fric_tau = tau_fric;
                ctrl.last_wall_tau = tau_wall;
                ctrl.target_pos = fb.position_rad;
                ctrl.target_vel = 0.0f;
                ctrl.target_kp = 0.0f;
                ctrl.target_kd = kd;
                ctrl.target_tff = tau_total;
                (void)joint.sendMitFrame(fb.position_rad, 0.0f, 0.0f, kd, tau_total);
            }
            else if (ctrl.mode == arm::ControlMode::CustomTrack)
            {
                // Feed either built-in 30 Hz simulator (for bench validation) or VTM CustomControllerState.
                bool has_new_payload = false;
                std::array<uint8_t, algo::CustomControllerCodec::kPayloadSize> payload{};
                float pkt_dt_s = 1.0f / 30.0f;

                if (ctrl.sim_wave != arm::SimWaveKind::Off)
                {
                    if ((ctrl.sim_tick % kSimPacketPeriodCycles) == 0U)
                    {
                        const float t_sim = static_cast<float>(ctrl.sim_tick) * kControlDtSec;
                        float q_sim = 0.0f;
                        if (ctrl.sim_wave == arm::SimWaveKind::Sine)
                        {
                            q_sim = ctrl.sim_amp_rad * std::sin(kTwoPi * ctrl.sim_freq_hz * t_sim);
                        }
                        else if (ctrl.sim_wave == arm::SimWaveKind::Step)
                        {
                            const float phase = std::fmod(t_sim * ctrl.sim_freq_hz, 1.0f);
                            q_sim = (phase < 0.5f) ? ctrl.sim_amp_rad : -ctrl.sim_amp_rad;
                        }
                        algo::CustomControllerCodec::Frame sim_frame{};
                        sim_frame.seq = ctrl.sim_seq++;
                        sim_frame.flags = algo::CustomControllerCodec::kFlagEnable;
                        sim_frame.q_target[0] = q_sim;
                        payload = algo::CustomControllerCodec::encode(sim_frame);
                        pkt_dt_s = static_cast<float>(kSimPacketPeriodCycles) * kControlDtSec;
                        has_new_payload = true;
                    }
                    ++ctrl.sim_tick;
                }
                else
                {
                    const auto cc = state::get<CustomControllerState>();
                    if (cc.online && cc.rx_count != ctrl.last_cc_rx_count)
                    {
                        ctrl.last_cc_rx_count = cc.rx_count;
                        payload = cc.payload;
                        pkt_dt_s = static_cast<float>(now_ms - ctrl.last_cc_pkt_ms) * 1e-3f;
                        has_new_payload = true;
                    }
                }

                if (has_new_payload)
                {
                    std::array<float, ZENITH_ARM_NQ> q_min_arr{};
                    std::array<float, ZENITH_ARM_NQ> q_max_arr{};
                    q_min_arr.fill(ctrl.soft_min);
                    q_max_arr.fill(ctrl.soft_max);
                    algo::CustomControllerCodec::Frame decoded{};
                    const auto st = algo::CustomControllerCodec::decode(payload, q_min_arr, q_max_arr, decoded);
                    if (st == algo::CustomControllerCodec::DecodeStatus::Ok)
                    {
                        ++ctrl.cc_rx_ok;
                        ctrl.last_cc_pkt_ms = now_ms;
                        if (decoded.estopRequested())
                        {
                            // Explicit remote E-Stop -> L4 disabled.
                            ctrl.enterDisabled(fb.position_rad, arm::ControlMode::Disabled);
                            (void)sendModeDisable(joint, ctrl.active_dm_mode);
                            goto publish_state;
                        }
                        if (decoded.dragOnlyRequested())
                        {
                            ctrl.enterSafeDampHold(fb.position_rad, arm::AlertCode::None);
                        }
                        else
                        {
                            (void)ctrl.interp.pushTarget(decoded.q_target, pkt_dt_s);
                        }
                    }
                    else
                    {
                        // L1 reject corrupt/NaN payload, keep smooth interpolation/braking running.
                        ++ctrl.cc_rx_bad;
                        ctrl.last_alert = arm::AlertCode::L1ParamRejected;
                    }
                }

                const auto samp = ctrl.interp.sample(kControlDtSec);
                ctrl.cc_decelerating = samp.decelerating;
                ctrl.cc_timed_out = samp.timed_out;

                if (samp.timed_out && !ctrl.stream_timeout_alerted)
                {
                    // L3 stream timeout -> smoothly enter SafeDampHold (gravity + damping, never free-fall).
                    ctrl.stream_timeout_alerted = true;
                    ctrl.enterSafeDampHold(fb.position_rad, arm::AlertCode::L3StreamTimeout);
                }

                const float tau_g = ctrl.computeGravityTorque(fb.position_rad) * ctrl.grav_scale;
                const float tau_wall = computeSoftWallTorque(fb.position_rad, fb.speed_rad_s,
                                                             ctrl.soft_min, ctrl.soft_max);
                const float tau_ff = std::clamp(tau_g + tau_wall,
                                                -arm::SafetyLimits::kMaxGravityTorque,
                                                arm::SafetyLimits::kMaxGravityTorque);

                ctrl.last_grav_tau = tau_g;
                ctrl.last_wall_tau = tau_wall;
                ctrl.target_pos = samp.q_ref[0];
                ctrl.target_vel = samp.dq_ref[0];
                ctrl.target_kp = (ctrl.mode == arm::ControlMode::SafeDampHold) ? 0.0f : ctrl.track_kp;
                ctrl.target_kd = (ctrl.mode == arm::ControlMode::SafeDampHold)
                                     ? arm::SafetyLimits::kSafeHoldKd
                                     : ctrl.track_kd;
                ctrl.target_tff = tau_ff;
                (void)joint.sendMitFrame(ctrl.target_pos, ctrl.target_vel,
                                         ctrl.target_kp, ctrl.target_kd, tau_ff);
            }
            else
            {
                (void)sendModeDisable(joint, ctrl.active_dm_mode);
            }
        }
        else
        {
            // Keep polling at 250 Hz in safe disabled state so feedback/online state stay live
            // and reconnecting CAN/power never causes an unexpected jerk.
            (void)sendModeDisable(joint, ctrl.active_dm_mode);
        }

    publish_state:
        // 4. Publish shared ArmState and detailed telemetry.
        ++loop_count;

        ArmState snapshot{};
        snapshot.position_rad[0] = fb.position_rad;
        snapshot.speed_rad_s[0] = fb.speed_rad_s;
        snapshot.status[0] = raw_status;
        snapshot.online_mask = online ? 1U : 0U;
        snapshot.timestamp_ms = now_ms;
        state::write(snapshot);

        arm::SingleJointTelemetry tel{};
        tel.position_rad = fb.position_rad;
        tel.speed_rad_s = fb.speed_rad_s;
        tel.torque_nm = fb.torque_nm;
        tel.target_pos_rad = ctrl.target_pos;
        tel.target_vel_rad_s = ctrl.target_vel;
        tel.target_kp = ctrl.target_kp;
        tel.target_kd = ctrl.target_kd;
        tel.target_torque_nm = ctrl.target_tff;
        tel.gravity_tau_nm = ctrl.last_grav_tau;
        tel.wall_tau_nm = ctrl.last_wall_tau;
        tel.friction_tau_nm = ctrl.last_fric_tau;
        tel.soft_min_rad = ctrl.soft_min;
        tel.soft_max_rad = ctrl.soft_max;
        tel.grav_scale = ctrl.grav_scale;
        tel.grav_ramp = ctrl.grav_ramp;
        tel.grav_mass_kg = ctrl.grav_mass_kg;
        tel.grav_com_m = ctrl.grav_com_m;
        tel.grav_zero_off_rad = ctrl.grav_zero_off_rad;
        tel.grav_dir_sign = ctrl.grav_dir_sign;
        tel.drag_kd = ctrl.drag_kd;
        tel.fric_tc0 = ctrl.friction.getConfig().tc0;
        tel.fric_b = ctrl.friction.getConfig().B;
        tel.track_kp = ctrl.track_kp;
        tel.track_kd = ctrl.track_kd;
        tel.rx_count = fb.rx_count;
        tel.loop_count = loop_count;
        tel.cc_rx_ok = ctrl.cc_rx_ok;
        tel.cc_rx_bad = ctrl.cc_rx_bad;
        tel.last_rx_ms = joint.updatedAtMs();
        tel.timestamp_ms = now_ms;
        tel.raw_status = raw_status;
        tel.fault_motor_status = ctrl.fault_motor_status;
        tel.control_mode = ctrl.mode;
        tel.grav_model = ctrl.grav_model;
        tel.last_alert = ctrl.last_alert;
        tel.sim_wave = ctrl.sim_wave;
        tel.hermite_order = static_cast<uint8_t>(ctrl.interp.config().order);
        tel.urdf_joint_idx = ctrl.urdf_joint_idx;
        tel.enabled = ctrl.enabled;
        tel.online = online;
        tel.mode_switching = (ctrl.switch_step != SwitchStep::Idle);
        tel.use_imu_gravity = ctrl.use_imu_gravity;
        tel.cc_decelerating = ctrl.cc_decelerating;
        tel.cc_timed_out = ctrl.cc_timed_out;
        state::write(tel);

        // 5. Strict 4 ms (250 Hz) pacing without catch-up burst.
        next_tick += kControlPeriodMs;
        const uint32_t now_tick = osKernelGetTickCount();
        if (static_cast<int32_t>(now_tick - next_tick) > 0)
        {
            next_tick = now_tick;
        }
        osDelayUntil(next_tick);
    }
}
