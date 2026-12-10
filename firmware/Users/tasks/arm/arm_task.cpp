#include "arm_task.hpp"

#include "FreeRTOS.h"
#include "cmd_queue.hpp"
#include "cmsis_os2.h"
#include "dm_motor.hpp"
#include "fdcan.h"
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
    constexpr uint8_t kModeSwitchSettleCycles = 2U;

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
        arm::FaultCode fault;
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

    void postAlert(const arm::FaultCode fault, const uint16_t motor_status,
                   const float pos_rad, const float soft_min, const float soft_max)
    {
        const uint32_t seq = g_alert_seq.fetch_add(1U, std::memory_order_acq_rel) + 1U;
        state::write(PendingAlert{
            .seq = seq,
            .fault = fault,
            .motor_status = motor_status,
            .pos_rad = pos_rad,
            .soft_min_rad = soft_min,
            .soft_max_rad = soft_max,
        });

        // Non-blocking alarm beep via buzzer queue.
        (void)cmd::push(BuzzerCmd{.tone = 7U, .times = 3U, .duration = 120U}, 0U, 0U);
    }

    // Low-priority logger task so the 250 Hz realtime arm loop never blocks on UART DMA.
    void alertLoggerTask(void*)
    {
        uint32_t last_seen = 0U;
        for (;;)
        {
            const auto alert = state::get<PendingAlert>();
            if (alert.seq != last_seen)
            {
                last_seen = alert.seq;
                switch (alert.fault)
                {
                case arm::FaultCode::Offline:
                    log_err("[Arm FAULT] Motor offline (>%lu ms) -> auto disabled",
                            static_cast<unsigned long>(arm::SafetyLimits::kOnlineTimeoutMs));
                    break;
                case arm::FaultCode::MotorError:
                    log_err("[Arm FAULT] DmStatus=0x%X (%s) -> auto disabled",
                            static_cast<unsigned>(alert.motor_status),
                            arm::dmStatusStr(alert.motor_status));
                    break;
                case arm::FaultCode::SoftLimit:
                    log_err("[Arm FAULT] Soft limit hit: pos=%.3f rad not in [%.3f, %.3f] -> auto disabled",
                            alert.pos_rad, alert.soft_min_rad, alert.soft_max_rad);
                    break;
                case arm::FaultCode::ParamOutOfRange:
                    log_err("[Arm FAULT] Command parameter out of safety bounds -> auto disabled");
                    break;
                case arm::FaultCode::None:
                    break;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }

    void startAlertLogger()
    {
        static StackType_t stack[384];
        static StaticTask_t tcb;
        static std::atomic_flag started{};
        if (!started.test_and_set())
        {
            xTaskCreateStatic(alertLoggerTask, "ArmAlert", std::size(stack), nullptr,
                              tskIDLE_PRIORITY + 1, stack, &tcb);
        }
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
        arm::ControlMode mode{arm::ControlMode::Idle};
        motor::DmMode active_dm_mode{motor::DmMode::MIT};
        bool dm_mode_synced{false};

        float target_pos{0.0f};
        float target_vel{0.0f};
        float target_kp{0.0f};
        float target_kd{0.0f};
        float target_tff{0.0f};

        float soft_min{arm::SafetyLimits::kDefaultSoftPosMin};
        float soft_max{arm::SafetyLimits::kDefaultSoftPosMax};

        arm::FaultCode fault{arm::FaultCode::None};
        uint16_t fault_motor_status{0U};
        bool motor_fault_reported{false};

        SwitchStep switch_step{SwitchStep::Idle};
        motor::DmMode pending_dm_mode{motor::DmMode::MIT};
        arm::ControlMode pending_ctrl_mode{arm::ControlMode::Idle};
        bool enable_after_switch{false};
        uint8_t settle_ticks{0U};
        bool pending_clear_error{false};
        bool pending_set_zero{false};

        void zeroTargets(const float hold_pos)
        {
            target_pos = hold_pos;
            target_vel = 0.0f;
            target_kp = 0.0f;
            target_kd = 0.0f;
            target_tff = 0.0f;
        }

        void enterDisabled(const float hold_pos)
        {
            const bool need_return_mit = (active_dm_mode != motor::DmMode::MIT) || !dm_mode_synced;
            enabled = false;
            mode = arm::ControlMode::Idle;
            zeroTargets(hold_pos);
            if (need_return_mit)
            {
                pending_dm_mode = motor::DmMode::MIT;
                pending_ctrl_mode = arm::ControlMode::Idle;
                enable_after_switch = false;
                switch_step = SwitchStep::DisableFirst;
                settle_ticks = 0U;
            }
            else
            {
                switch_step = SwitchStep::Idle;
            }
        }

        void tripFault(const arm::FaultCode code, const uint16_t motor_st, const float pos_rad)
        {
            const bool is_new = (fault != code) ||
                                (code == arm::FaultCode::MotorError && fault_motor_status != motor_st) ||
                                enabled;
            enterDisabled(pos_rad);
            fault = code;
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
                mode = arm::ControlMode::Idle;
                switch_step = SwitchStep::EnableMotor;
                settle_ticks = 0U;
                return;
            }
            enabled = false;
            mode = arm::ControlMode::Idle;
            switch_step = SwitchStep::DisableFirst;
            settle_ticks = 0U;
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

    const char* modeStr(const ControlMode mode)
    {
        switch (mode)
        {
        case ControlMode::Idle:   return "IDLE";
        case ControlMode::PosVel: return "POS_VEL";
        case ControlMode::Mit:    return "MIT";
        default:                  return "UNKNOWN";
        }
    }

    const char* faultStr(const FaultCode fault)
    {
        switch (fault)
        {
        case FaultCode::None:            return "NONE";
        case FaultCode::Offline:         return "OFFLINE";
        case FaultCode::MotorError:      return "MOTOR_ERROR";
        case FaultCode::SoftLimit:       return "SOFT_LIMIT";
        case FaultCode::ParamOutOfRange: return "PARAM_OUT_OF_RANGE";
        default:                         return "UNKNOWN";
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
    // Sync motor into safe MIT disabled state on startup regardless of previous mode.
    ctrl.enterDisabled(0.0f);

    uint32_t last_cmd_seq = 0U;
    uint32_t loop_count = 0U;
    uint32_t next_tick = osKernelGetTickCount();

    for (;;)
    {
        const auto fb = joint.feedback();
        const bool online = joint.isOnline(arm::SafetyLimits::kOnlineTimeoutMs);
        const uint16_t raw_status = fb.raw_status;

        // 1. Consume latest WindShell command (if any).
        const auto cmd = state::get<arm::SingleJointCommand>();
        if (cmd.seq != last_cmd_seq)
        {
            last_cmd_seq = cmd.seq;
            switch (cmd.kind)
            {
            case arm::CommandKind::Disable:
                ctrl.enterDisabled(fb.position_rad);
                ctrl.fault = arm::FaultCode::None;
                ctrl.fault_motor_status = 0U;
                break;

            case arm::CommandKind::ClearError:
                ctrl.enterDisabled(fb.position_rad);
                ctrl.fault = arm::FaultCode::None;
                ctrl.fault_motor_status = 0U;
                ctrl.motor_fault_reported = false;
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
                }
                else if (ctrl.enabled || ctrl.enable_after_switch)
                {
                    ctrl.tripFault(arm::FaultCode::ParamOutOfRange, raw_status, fb.position_rad);
                }
                break;

            case arm::CommandKind::Enable:
                if (!online)
                {
                    ctrl.tripFault(arm::FaultCode::Offline, raw_status, fb.position_rad);
                }
                else if (isMotorFaultStatus(raw_status))
                {
                    ctrl.tripFault(arm::FaultCode::MotorError, raw_status, fb.position_rad);
                }
                else if (fb.position_rad < ctrl.soft_min || fb.position_rad > ctrl.soft_max)
                {
                    ctrl.tripFault(arm::FaultCode::SoftLimit, raw_status, fb.position_rad);
                }
                else
                {
                    ctrl.fault = arm::FaultCode::None;
                    ctrl.fault_motor_status = 0U;
                    // Hold zero torque/gain upon enable so the shaft never jerks.
                    ctrl.zeroTargets(fb.position_rad);
                    ctrl.beginModeSwitch(motor::DmMode::MIT, arm::ControlMode::Mit);
                }
                break;

            case arm::CommandKind::SetPosVel:
            {
                const bool valid = isFinite(cmd.p_des) && isFinite(cmd.v_des) &&
                                   cmd.p_des >= ctrl.soft_min && cmd.p_des <= ctrl.soft_max &&
                                   cmd.v_des > 0.0f && cmd.v_des <= arm::SafetyLimits::kMaxPosVelSpeed;
                if (!valid)
                {
                    if (ctrl.enabled || ctrl.enable_after_switch)
                    {
                        ctrl.tripFault(arm::FaultCode::ParamOutOfRange, raw_status, fb.position_rad);
                    }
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
                    if (ctrl.enabled || ctrl.enable_after_switch)
                    {
                        ctrl.tripFault(arm::FaultCode::ParamOutOfRange, raw_status, fb.position_rad);
                    }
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
                ctrl.beginModeSwitch(motor::DmMode::MIT, arm::ControlMode::Mit);
                break;
            }

            case arm::CommandKind::None:
                break;
            }
        }

        // 2. Runtime safety supervision (active whenever enabled or switching into an enabled mode).
        const bool active = ctrl.enabled || (ctrl.switch_step != SwitchStep::Idle && ctrl.enable_after_switch);
        if (online && isMotorFaultStatus(raw_status))
        {
            if (active || !ctrl.motor_fault_reported)
            {
                ctrl.motor_fault_reported = true;
                ctrl.tripFault(arm::FaultCode::MotorError, raw_status, fb.position_rad);
            }
        }
        else if (online && !isMotorFaultStatus(raw_status))
        {
            ctrl.motor_fault_reported = false;
        }

        if (active && !online)
        {
            ctrl.tripFault(arm::FaultCode::Offline, raw_status, fb.position_rad);
        }
        else if (active && online &&
                 (fb.position_rad < ctrl.soft_min || fb.position_rad > ctrl.soft_max))
        {
            ctrl.tripFault(arm::FaultCode::SoftLimit, raw_status, fb.position_rad);
        }

        // 3. Emit exactly one CAN frame per 4 ms cycle (250 Hz steady bus cadence).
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
            else if (ctrl.mode == arm::ControlMode::Mit)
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

        // 4. Publish shared ArmState and detailed single-joint telemetry.
        ++loop_count;
        const uint32_t now_ms = HAL_GetTick();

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
        tel.soft_min_rad = ctrl.soft_min;
        tel.soft_max_rad = ctrl.soft_max;
        tel.rx_count = fb.rx_count;
        tel.loop_count = loop_count;
        tel.last_rx_ms = joint.updatedAtMs();
        tel.timestamp_ms = now_ms;
        tel.raw_status = raw_status;
        tel.fault_motor_status = ctrl.fault_motor_status;
        tel.control_mode = ctrl.mode;
        tel.fault = ctrl.fault;
        tel.enabled = ctrl.enabled;
        tel.online = online;
        tel.mode_switching = (ctrl.switch_step != SwitchStep::Idle);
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
