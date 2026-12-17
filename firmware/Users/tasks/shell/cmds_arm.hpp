#pragma once

namespace shell_arm
{
    void cmd_arm_status();
    void cmd_arm_enable();
    void cmd_arm_disable();
    void cmd_arm_clear();
    void cmd_arm_zero();
    void cmd_arm_limit(float min_rad, float max_rad);
    void cmd_arm_posvel(float pos_rad, float vel_rad_s);
    void cmd_arm_mit(float pos_rad, float vel_rad_s, float kp, float kd, float t_ff);
    void cmd_arm_damp(float kd);
    void cmd_arm_torque(float t_ff);
    void cmd_arm_grav_bench();
    void cmd_arm_grav_cfg(int model, float mass_or_jidx, float com_m, float zero_off_rad, int dir_sign);
    void cmd_arm_grav_imu(int enable);
    void cmd_arm_friction(float tc0, float viscous_b);
    void cmd_arm_drag(float kd, float scale);
    void cmd_arm_track_start(int order, float kp, float kd);
    void cmd_arm_sim_cc(int wave, float amp_rad, float freq_hz);
    void cmd_arm_save();
    void cmd_arm_load();
} // namespace shell_arm
