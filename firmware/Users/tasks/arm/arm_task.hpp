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
    enum class ControlMode : uint8_t
    {
        Idle = 0,
        PosVel = 1,
        Mit = 2,
    };

    enum class FaultCode : uint8_t
    {
        None = 0,
        Offline = 1,
        MotorError = 2,
        SoftLimit = 3,
        ParamOutOfRange = 4,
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
    };

    // Bench safety limits for single-joint DM4340 (J4340Model: +/-12.5 rad, +/-10 rad/s, +/-28 N*m).
    struct SafetyLimits
    {
        static constexpr float kDefaultSoftPosMin = -3.14f;
        static constexpr float kDefaultSoftPosMax = 3.14f;
        static constexpr float kHardPosBound = 12.0f;
        static constexpr float kMaxPosVelSpeed = 3.0f;
        static constexpr float kMaxMitVel = 5.0f;
        static constexpr float kMaxMitKp = 30.0f;
        static constexpr float kMaxMitKd = 3.0f;
        static constexpr float kMaxMitTorque = 3.0f;
        static constexpr uint32_t kOnlineTimeoutMs = 200U;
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
        float soft_min_rad;
        float soft_max_rad;
        uint32_t rx_count;
        uint32_t loop_count;
        uint32_t last_rx_ms;
        uint32_t timestamp_ms;
        uint16_t raw_status;
        uint16_t fault_motor_status;
        ControlMode control_mode;
        FaultCode fault;
        bool enabled;
        bool online;
        bool mode_switching;
    };
    static_assert(std::is_trivially_copyable_v<SingleJointTelemetry>);

    void submitCommand(const SingleJointCommand& cmd);
    SingleJointTelemetry getTelemetry();

    const char* modeStr(ControlMode mode);
    const char* faultStr(FaultCode fault);
    const char* dmStatusStr(uint16_t raw_status);
} // namespace arm
#endif
