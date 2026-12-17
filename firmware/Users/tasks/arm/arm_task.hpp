#pragma once

#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

void StartArmTask(void* argument);

#ifdef __cplusplus
}

#include <type_traits>

namespace arm
{
    // Matches the reviewed state diagram in the A3/A4 plan.
    enum class ControlMode : uint8_t
    {
        Disabled = 0,      // L4 / idle safe state (250 Hz disable polling)
        ReadyHold = 1,     // Enabled in MIT zero-torque hold
        PosVel = 2,        // POS_VEL bounded positioning
        MitDirect = 3,     // Direct MIT bench command
        GravityComp = 4,   // A3 gravity-compensated zero-G drag / hover
        CustomTrack = 5,   // A4 30-50 Hz -> 250 Hz Hermite tracking + gravity FF
        SafeDampHold = 6,  // L3 soft stop: damped gravity-compensated hold (never free-falls)
        FaultDisabled = 7, // L4 hardware-fatal / CAN-offline latched disabled
    };

    enum class GravityModelKind : uint8_t
    {
        SinglePendulum = 0, // tau_g = m * g * l * cos(dir * q + zero_off)
        Casadi6Dof = 1,     // 6-DoF CasADi URDF gravity kernel compute_gravity_easy()
    };

    enum class SimWaveKind : uint8_t
    {
        Off = 0,
        Sine = 1,
        Step = 2,
    };

    // Tiered protection events (L1..L4). Only L4 Offline / MotorError emit disable().
    enum class AlertCode : uint8_t
    {
        None = 0,
        L1ParamRejected = 1,  // Rejected out-of-range/NaN/CRC command (kept current state)
        L2SoftLimitWall = 2,  // Soft limit reached -> elastic wall or SafeDampHold (no free-fall)
        L3StreamTimeout = 3,  // Custom-controller stream lost -> SafeDampHold (no free-fall)
        L4Offline = 4,        // CAN offline > 200 ms -> FaultDisabled
        L4MotorError = 5,     // DmStatus hardware fault -> FaultDisabled
    };

    enum class CommandKind : uint8_t
    {
        None = 0,
        Enable = 1,
        Disable = 2,
        ClearError = 3,
        SetZero = 4,
        SetPosVel = 5,
        SetMit = 6,
        SetSoftLimit = 7,
        StartGravityDrag = 8,
        ConfigGravity = 9,
        SetImuGravity = 10,
        SetFriction = 11,
        StartCustomTrack = 12,
        ConfigSimController = 13,
        ApplyPersisted = 14,
    };

    // Bench & loaded-arm safety boundaries for DM4340 (J4340Model: +/-12.5 rad, +/-10 rad/s, +/-28 N*m).
    struct SafetyLimits
    {
        static constexpr float kDefaultSoftPosMin = -3.14f;
        static constexpr float kDefaultSoftPosMax = 3.14f;
        static constexpr float kHardPosBound = 12.0f;
        static constexpr float kMaxPosVelSpeed = 3.0f;
        static constexpr float kMaxMitVel = 5.0f;
        static constexpr float kMaxMitKp = 30.0f;
        static constexpr float kMaxMitKd = 3.0f;
        static constexpr float kMaxMitTorque = 3.0f;      // Direct MIT bench command limit
        static constexpr float kMaxGravityTorque = 12.0f; // A3 gravity + wall feedforward limit
        static constexpr float kMaxGravityScale = 1.5f;
        static constexpr float kMaxFrictionTc = 0.8f;
        static constexpr float kMaxFrictionB = 0.5f;
        static constexpr float kSafeHoldKd = 0.8f;        // L3 SafeDampHold damping (N*m*s/rad)
        static constexpr float kSoftWallKp = 12.0f;       // L2 elastic soft-limit wall stiffness
        static constexpr float kSoftWallKd = 0.6f;        // L2 elastic soft-limit wall damping
        static constexpr float kSoftWallMaxTorque = 4.0f; // L2 elastic wall torque clamp
        static constexpr uint32_t kOnlineTimeoutMs = 200U;
        static constexpr uint32_t kGravityRampMs = 200U;
    };

    struct SingleJointCommand
    {
        uint32_t seq;
        CommandKind kind;
        float p_des;
        float v_des;
        float kp;
        float kd;
        float t_ff;
        float soft_min_rad;
        float soft_max_rad;
        // A3 gravity / friction configuration
        GravityModelKind grav_model;
        uint8_t urdf_joint_idx;
        float grav_mass_kg;
        float grav_com_m;
        float grav_zero_off_rad;
        float grav_dir_sign;
        float grav_scale;
        bool use_imu_gravity;
        float fric_tc0;
        float fric_b;
        // A4 custom-controller tracking & 30 Hz simulator
        uint8_t hermite_order; // 3 = Cubic, 5 = Quintic
        SimWaveKind sim_wave;
        float sim_amp_rad;
        float sim_freq_hz;
    };
    static_assert(std::is_trivially_copyable_v<SingleJointCommand>);

    struct SingleJointTelemetry
    {
        float position_rad;
        float speed_rad_s;
        float torque_nm;
        float target_pos_rad;
        float target_vel_rad_s;
        float target_kp;
        float target_kd;
        float target_torque_nm;
        float gravity_tau_nm;
        float wall_tau_nm;
        float friction_tau_nm;
        float soft_min_rad;
        float soft_max_rad;
        float grav_scale;
        float grav_ramp;
        float grav_mass_kg;
        float grav_com_m;
        float grav_zero_off_rad;
        float grav_dir_sign;
        float drag_kd;
        float fric_tc0;
        float fric_b;
        float track_kp;
        float track_kd;
        uint32_t rx_count;
        uint32_t loop_count;
        uint32_t cc_rx_ok;
        uint32_t cc_rx_bad;
        uint32_t last_rx_ms;
        uint32_t timestamp_ms;
        uint16_t raw_status;
        uint16_t fault_motor_status;
        ControlMode control_mode;
        GravityModelKind grav_model;
        AlertCode last_alert;
        SimWaveKind sim_wave;
        uint8_t hermite_order;
        uint8_t urdf_joint_idx;
        bool enabled;
        bool online;
        bool mode_switching;
        bool use_imu_gravity;
        bool cc_decelerating;
        bool cc_timed_out;
    };
    static_assert(std::is_trivially_copyable_v<SingleJointTelemetry>);

    struct PersistedParams
    {
        static constexpr uint32_t kMagic = 0x41524D31U; // "ARM1"
        static constexpr uint16_t kVersion = 1U;
        static constexpr const char* kKvKey = "arm_j0_cfg";

        uint32_t magic{kMagic};
        uint16_t version{kVersion};
        uint8_t grav_model{static_cast<uint8_t>(GravityModelKind::SinglePendulum)};
        uint8_t urdf_joint_idx{1U};
        uint8_t use_imu_gravity{0U};
        uint8_t hermite_order{5U};
        uint16_t reserved{0U};
        float soft_min_rad{SafetyLimits::kDefaultSoftPosMin};
        float soft_max_rad{SafetyLimits::kDefaultSoftPosMax};
        float grav_mass_kg{0.0f};
        float grav_com_m{0.20f};
        float grav_zero_off_rad{0.0f};
        float grav_dir_sign{1.0f};
        float grav_scale{1.0f};
        float drag_kd{0.3f};
        float fric_tc0{0.0f};
        float fric_b{0.0f};
        float track_kp{8.0f};
        float track_kd{0.6f};
    };
    static_assert(std::is_trivially_copyable_v<PersistedParams>);

    void submitCommand(const SingleJointCommand& cmd);
    SingleJointTelemetry getTelemetry();
    bool saveParamsToFlash();
    bool loadParamsFromFlash(bool quiet = false);

    const char* modeStr(ControlMode mode);
    const char* alertStr(AlertCode alert);
    const char* gravModelStr(GravityModelKind kind);
    const char* dmStatusStr(uint16_t raw_status);
} // namespace arm
#endif
