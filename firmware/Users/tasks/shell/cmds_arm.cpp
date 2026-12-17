#include "cmds_arm.hpp"

#include "arm_task.hpp"
#include "casadi_zenith_arm.h"
#include "logging.h"
#include "main.h"
#include "state.hpp"

#include <cinttypes>
#include <cmath>

namespace shell_arm
{
    void cmd_arm_status()
    {
        const auto t = arm::getTelemetry();
        const auto s = state::get<ArmState>();
        log_inf("[Arm] online=%d enabled=%d switching=%d mode=%s alert=%s",
                t.online ? 1 : 0, t.enabled ? 1 : 0, t.mode_switching ? 1 : 0,
                arm::modeStr(t.control_mode), arm::alertStr(t.last_alert));
        log_inf("[Arm] pos=%.4f rad  vel=%.4f rad/s  tor=%.4f N*m  dm_status=0x%X (%s)",
                t.position_rad, t.speed_rad_s, t.torque_nm,
                static_cast<unsigned>(t.raw_status), arm::dmStatusStr(t.raw_status));
        log_inf("[Arm] target: p=%.3f v=%.3f kp=%.2f kd=%.2f t_ff=%.3f  limit=[%.2f, %.2f]",
                t.target_pos_rad, t.target_vel_rad_s, t.target_kp, t.target_kd, t.target_torque_nm,
                t.soft_min_rad, t.soft_max_rad);
        log_inf("[Arm] grav=%s(j=%u imu=%d m=%.3f l=%.3f dir=%.0f scale=%.2f dkd=%.2f tc0=%.3f ramp=%.2f) tau_g=%.3f wall=%.3f fric=%.3f",
                arm::gravModelStr(t.grav_model), static_cast<unsigned>(t.urdf_joint_idx),
                t.use_imu_gravity ? 1 : 0, t.grav_mass_kg, t.grav_com_m, t.grav_dir_sign,
                t.grav_scale, t.drag_kd, t.fric_tc0, t.grav_ramp,
                t.gravity_tau_nm, t.wall_tau_nm, t.friction_tau_nm);
        log_inf("[Arm] track: hermite=%u sim=%u cc_ok=%" PRIu32 " cc_bad=%" PRIu32 " decel=%d to=%d",
                static_cast<unsigned>(t.hermite_order), static_cast<unsigned>(t.sim_wave),
                t.cc_rx_ok, t.cc_rx_bad, t.cc_decelerating ? 1 : 0, t.cc_timed_out ? 1 : 0);
        log_inf("[Arm] rx=%" PRIu32 " loop=%" PRIu32 " ArmState0=(p=%.4f v=%.4f st=0x%X mask=0x%X)",
                t.rx_count, t.loop_count, s.position_rad[0], s.speed_rad_s[0],
                static_cast<unsigned>(s.status[0]), static_cast<unsigned>(s.online_mask));
    }

    void cmd_arm_enable()
    {
        const auto t = arm::getTelemetry();
        if (t.control_mode == arm::ControlMode::FaultDisabled)
        {
            log_err("[Arm] Latched in FAULT_DISABLED; inspect cause and run arm_clear first");
            return;
        }
        if (!t.online)
        {
            log_err("[Arm] Motor offline; cannot enable");
            return;
        }
        arm::SingleJointCommand cmd{};
        cmd.kind = arm::CommandKind::Enable;
        arm::submitCommand(cmd);
        log_inf("[Arm] Enable requested (zero-torque ReadyHold)");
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
            log_err("[Arm L1] Invalid soft limit; require -%.1f <= min < max <= %.1f rad",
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
        arm::SingleJointCommand cmd{};
        cmd.kind = arm::CommandKind::SetPosVel;
        cmd.p_des = pos_rad;
        cmd.v_des = vel_rad_s;
        arm::submitCommand(cmd);
        if (!std::isfinite(pos_rad) || !std::isfinite(vel_rad_s) ||
            pos_rad < t.soft_min_rad || pos_rad > t.soft_max_rad ||
            vel_rad_s <= 0.0f || vel_rad_s > arm::SafetyLimits::kMaxPosVelSpeed)
        {
            log_wrn("[Arm L1] POS_VEL out of bounds (pos in [%.2f, %.2f], 0 < vel <= %.2f) -> rejected (kept safe state)",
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
            log_wrn("[Arm L1] MIT out of bounds (pos in [%.2f, %.2f], |v|<=%.1f, kp<=%.1f, kd<=%.1f, |t|<=%.1f) -> rejected",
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
        CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
        DWT->CYCCNT = 0U;
        DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

        const float g_nom[3] = {0.0f, 0.0f, -9.80665f};
        const float q_zero[ZENITH_ARM_NQ] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        const float q_reach[ZENITH_ARM_NQ] = {0.0f, 0.2f, 2.8f, 0.0f, 1.57f, 0.0f};
        float tau_zero[ZENITH_ARM_NTAU]{};
        float tau_reach[ZENITH_ARM_NTAU]{};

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

    void cmd_arm_grav_cfg(int model, float mass_or_jidx, float com_m, float zero_off_rad, int dir_sign)
    {
        if ((model != 0 && model != 1) || (dir_sign != 1 && dir_sign != -1))
        {
            log_err("[Arm] Usage: arm_grav_cfg <0=single|1=casadi> <mass_kg|jidx 0..5> <com_m> <zero_off_rad> <dir +1|-1>");
            return;
        }
        arm::SingleJointCommand cmd{};
        cmd.kind = arm::CommandKind::ConfigGravity;
        cmd.grav_model = (model == 0) ? arm::GravityModelKind::SinglePendulum : arm::GravityModelKind::Casadi6Dof;
        if (model == 0)
        {
            cmd.grav_mass_kg = mass_or_jidx;
            cmd.urdf_joint_idx = 1U;
        }
        else
        {
            const int jidx = static_cast<int>(mass_or_jidx);
            if (jidx < 0 || jidx >= ZENITH_ARM_NQ)
            {
                log_err("[Arm L1] urdf_joint_idx must be 0..5");
                return;
            }
            cmd.urdf_joint_idx = static_cast<uint8_t>(jidx);
            cmd.grav_mass_kg = 0.0f;
        }
        cmd.grav_com_m = com_m;
        cmd.grav_zero_off_rad = zero_off_rad;
        cmd.grav_dir_sign = static_cast<float>(dir_sign);
        arm::submitCommand(cmd);
        log_inf("[Arm] Gravity config updated: model=%s mass/j=%.3f com=%.3f zero=%.3f dir=%d",
                arm::gravModelStr(cmd.grav_model), mass_or_jidx, com_m, zero_off_rad, dir_sign);
    }

    void cmd_arm_grav_imu(int enable)
    {
        arm::SingleJointCommand cmd{};
        cmd.kind = arm::CommandKind::SetImuGravity;
        cmd.use_imu_gravity = (enable != 0);
        arm::submitCommand(cmd);
        log_inf("[Arm] IMU tilted-gravity rotation: %s", cmd.use_imu_gravity ? "ON" : "OFF");
    }

    void cmd_arm_friction(float tc0, float viscous_b)
    {
        arm::SingleJointCommand cmd{};
        cmd.kind = arm::CommandKind::SetFriction;
        cmd.fric_tc0 = tc0;
        cmd.fric_b = viscous_b;
        arm::submitCommand(cmd);
        log_inf("[Arm] Friction compensator requested: tc0=%.4f N*m, B=%.4f N*m*s/rad", tc0, viscous_b);
    }

    void cmd_arm_drag(float kd, float scale)
    {
        const auto t = arm::getTelemetry();
        if (!t.enabled && !t.mode_switching)
        {
            log_err("[Arm] Motor disabled; run arm_enable first");
            return;
        }
        arm::SingleJointCommand cmd{};
        cmd.kind = arm::CommandKind::StartGravityDrag;
        cmd.kd = kd;
        cmd.grav_scale = scale;
        arm::submitCommand(cmd);
        log_inf("[Arm] GravityComp drag requested: kd=%.2f scale=%.2f (200 ms smooth ramp)", kd, scale);
    }

    void cmd_arm_track_start(int order, float kp, float kd)
    {
        const auto t = arm::getTelemetry();
        if (!t.enabled && !t.mode_switching)
        {
            log_err("[Arm] Motor disabled; run arm_enable first");
            return;
        }
        if (order != 3 && order != 5)
        {
            log_err("[Arm L1] Hermite order must be 3 (Cubic) or 5 (Quintic)");
            return;
        }
        arm::SingleJointCommand cmd{};
        cmd.kind = arm::CommandKind::StartCustomTrack;
        cmd.hermite_order = static_cast<uint8_t>(order);
        cmd.kp = kp;
        cmd.kd = kd;
        arm::submitCommand(cmd);
        log_inf("[Arm] CustomTrack requested: Hermite=%d kp=%.2f kd=%.2f (bumpless reset)", order, kp, kd);
    }

    void cmd_arm_sim_cc(int wave, float amp_rad, float freq_hz)
    {
        if (wave < 0 || wave > 2)
        {
            log_err("[Arm L1] wave must be 0(off), 1(sine), or 2(step)");
            return;
        }
        arm::SingleJointCommand cmd{};
        cmd.kind = arm::CommandKind::ConfigSimController;
        cmd.sim_wave = static_cast<arm::SimWaveKind>(wave);
        cmd.sim_amp_rad = amp_rad;
        cmd.sim_freq_hz = freq_hz;
        arm::submitCommand(cmd);
        log_inf("[Arm] 30 Hz simulated custom-controller: wave=%d amp=%.3f rad freq=%.2f Hz",
                wave, amp_rad, freq_hz);
    }

    void cmd_arm_save()
    {
        (void)arm::saveParamsToFlash();
    }

    void cmd_arm_load()
    {
        (void)arm::loadParamsFromFlash(false);
    }
} // namespace shell_arm
