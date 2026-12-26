#pragma once

#include <cstdint>

namespace motor
{
    inline constexpr int kDmPositionBits = 16;
    inline constexpr int kDmVelocityBits = 12;
    inline constexpr int kDmTorqueBits = 12;

    enum class DmStatus : std::uint16_t
    {
        Disabled = 0,
        Enabled = 1,
        OverVoltage = 8,
        UnderVoltage = 9,
        OverCurrent = 0xA,
        MosOverTemp = 0xB,
        CoilOverTemp = 0xC,
        CommLost = 0xD,
        Overload = 0xE,
    };

    inline const char* dmStatusName(DmStatus status)
    {
        switch (status) {
        case DmStatus::Disabled:     return "Disabled";
        case DmStatus::Enabled:      return "Enabled";
        case DmStatus::OverVoltage:  return "Over Voltage";
        case DmStatus::UnderVoltage: return "Under Voltage";
        case DmStatus::OverCurrent:  return "Over Current";
        case DmStatus::MosOverTemp:  return "MOS Over Temp";
        case DmStatus::CoilOverTemp: return "Coil Over Temp";
        case DmStatus::CommLost:     return "Comm Lost";
        case DmStatus::Overload:     return "Overload";
        default:                     return "Unknown";
        }
    }

    enum class DmMode : std::uint8_t
    {
        Unknown = 0,
        MIT = 1,
        POSVEL = 2,
        VEL = 3,
        HYBRID = 4,
    };

    // Classic DM status frame (four-bit node ID, 16/12/12 feedback).
    struct DmRawFeedback
    {
        std::uint16_t position, velocity, torque;
        std::uint8_t node, status, mos_c, rotor_c;
    };

    inline DmRawFeedback unpackDmFeedback(const std::uint8_t* data)
    {
        return {
            static_cast<std::uint16_t>((data[1] << 8) | data[2]),
            static_cast<std::uint16_t>((data[3] << 4) | (data[4] >> 4)),
            static_cast<std::uint16_t>(((data[4] & 0x0FU) << 8) | data[5]),
            static_cast<std::uint8_t>(data[0] & 0x0FU),
            static_cast<std::uint8_t>(data[0] >> 4), data[6], data[7]
        };
    }

    constexpr float dmFromRaw(int value, int bits, float min, float max)
    {
        return static_cast<float>(value) * (max - min) /
               static_cast<float>((1 << bits) - 1) + min;
    }
}
