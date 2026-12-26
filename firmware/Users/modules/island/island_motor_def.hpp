#pragma once

#include "dm_feedback.hpp"
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace island_def
{
    enum class Model { DM4310, DM_J6248P_2EC };
    enum class Feedback { Unknown, Periodic, Reply };
    constexpr std::uint32_t kBusBitrate = 1'000'000;
    constexpr std::uint32_t kPlannedCommandHz = 250; // 仅用于 P2 阶段。P1 阶段禁止发送。
    constexpr std::uint32_t kOfflineTimeoutMs = 150; // 仅用于接收诊断。
    constexpr std::size_t kCount = 4;

    struct Config
    {
        Model model;
        std::uint16_t can_id;
        std::optional<std::uint16_t> master_id{}; // 数值为零和未设置含义不同。
        motor::DmMode mode{motor::DmMode::Unknown};
        std::uint32_t bitrate{};
        Feedback feedback{Feedback::Unknown};
        std::optional<std::uint32_t> watchdog_ms{};
        float p_max{}, v_max{}, t_max{}; // 已确认的对称范围，单位依次为 rad、rad/s 和 N·m。
        bool classic_status_verified{}; // 按各电机的固件版本核对帧布局和温度单位。
        const char* firmware_version{};
        std::optional<std::int8_t> direction{}; // 标定后的机构方向符号。P1 阶段上报电机坐标。
        // 可选的本地预警，与驱动器上报的过温故障相互独立。
        std::optional<std::uint8_t> mos_limit_c{};
        std::optional<std::uint8_t> rotor_limit_c{};
    };

    // 索引依次对应右履带、左履带、左支腿、右支腿。
    // 仅填写逐台回读的结果，禁止推测主机 ID 或扭矩范围。
    using Configs = std::array<Config, kCount>;
    inline constexpr Configs kMotors{{
        {Model::DM4310, 0x05},
        {Model::DM4310, 0x06},
        {Model::DM_J6248P_2EC, 0x07},
        {Model::DM_J6248P_2EC, 0x08},
    }};

    constexpr unsigned commandId(const Config& c)
    {
        switch (c.mode)
        {
            case motor::DmMode::MIT:    return c.can_id;
            case motor::DmMode::POSVEL: return c.can_id + 0x100U;
            case motor::DmMode::VEL:    return c.can_id + 0x200U;
            case motor::DmMode::HYBRID: return c.can_id + 0x300U;
            default: return 0x800U;
        }
    }

    constexpr bool reserved(unsigned id)
    {
        return id >= 0x7FFU || id == 0x001U || id == 0x100U || id == 0x1FFU ||
               (id >= 0x200U && id <= 0x204U);
    }

    enum class Result : std::uint8_t
    {
        Pending, Listening, Conflict, BadConfig, RegistrationFailed
    };

    inline bool validRange(float max, int bits)
    {
        // 检查 dmFromRaw 中最大的中间值。零表示待确认。
        return max >= 0 && std::isfinite((max + max) * ((1 << bits) - 1));
    }

    inline Result validate(const Configs& motors, std::size_t index)
    {
        const auto& c = motors[index];
        using motor::DmMode;
        if (!c.can_id || c.can_id > 0x0FU || reserved(c.can_id) ||
            (c.mode != DmMode::Unknown && reserved(commandId(c))) ||
            (c.master_id && reserved(*c.master_id)))
            return Result::Conflict;

        // 无论采用哪种控制模式，都须为管理命令预留基础 ID。
        for (const auto& other : motors)
        {
            if (c.master_id && (*c.master_id == other.can_id ||
                                *c.master_id == commandId(other)))
                return Result::Conflict;
            if (&other == &c) continue;
            if (c.can_id == other.can_id ||
                (c.master_id && c.master_id == other.master_id) ||
                (other.master_id && (*other.master_id == c.can_id ||
                                     *other.master_id == commandId(c))) ||
                (c.mode != DmMode::Unknown && commandId(c) == commandId(other)))
                return Result::Conflict;
        }
        if ((c.direction && *c.direction != 1 && *c.direction != -1) ||
            (c.bitrate && c.bitrate != kBusBitrate) ||
            (c.feedback != Feedback::Unknown && c.feedback != Feedback::Periodic &&
             c.feedback != Feedback::Reply) ||
            !validRange(c.p_max, motor::kDmPositionBits) ||
            !validRange(c.v_max, motor::kDmVelocityBits) ||
            !validRange(c.t_max, motor::kDmTorqueBits))
            return Result::BadConfig;
        if (!c.master_id || c.mode == DmMode::Unknown || !c.bitrate ||
            c.feedback == Feedback::Unknown || !c.watchdog_ms ||
            !c.p_max || !c.v_max || !c.t_max || !c.classic_status_verified)
            return Result::Pending;
        return Result::Listening;
    }
}
