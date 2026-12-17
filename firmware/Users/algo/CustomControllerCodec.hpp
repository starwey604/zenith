#ifndef ZENITH_CUSTOM_CONTROLLER_CODEC_HPP
#define ZENITH_CUSTOM_CONTROLLER_CODEC_HPP

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace algo
{
    // Draft v1 30-byte payload layout for RoboMaster VTM CustomControllerData (0x0302, <=30 Hz).
    // Byte 0:      magic (0xA5)
    // Byte 1:      low nibble = protocol version (0x1); high nibble = flags
    //              bit4=enable, bit5=drag_only, bit6=gripper_close, bit7=estop
    // Byte 2:      seq (rolling 0..255)
    // Byte 3:      gripper_u8 (0..255 -> 0.0..1.0)
    // Byte 4..27:  q_target[6] (6 x IEEE-754 little-endian float, rad)
    // Byte 28..29: crc16-ccitt (little-endian uint16_t over bytes 0..27)
    struct CustomControllerCodec
    {
        static constexpr size_t kPayloadSize = 30U;
        static constexpr size_t kJointCount = 6U;
        static constexpr uint8_t kMagic = 0xA5U;
        static constexpr uint8_t kVersion = 0x01U;

        static constexpr uint8_t kFlagEnable = 0x10U;
        static constexpr uint8_t kFlagDragOnly = 0x20U;
        static constexpr uint8_t kFlagGripperClose = 0x40U;
        static constexpr uint8_t kFlagEstop = 0x80U;

        enum class DecodeStatus : uint8_t
        {
            Ok = 0,
            BadMagic = 1,
            BadVersion = 2,
            BadCrc = 3,
            NonFiniteTarget = 4,
        };

        struct Frame
        {
            uint8_t seq{};
            uint8_t flags{};
            float gripper_norm{};
            std::array<float, kJointCount> q_target{};
            uint8_t clamped_mask{};

            [[nodiscard]] bool enableRequested() const noexcept { return (flags & kFlagEnable) != 0U; }
            [[nodiscard]] bool dragOnlyRequested() const noexcept { return (flags & kFlagDragOnly) != 0U; }
            [[nodiscard]] bool gripperCloseRequested() const noexcept { return (flags & kFlagGripperClose) != 0U; }
            [[nodiscard]] bool estopRequested() const noexcept { return (flags & kFlagEstop) != 0U; }
        };

        static constexpr uint16_t crc16Ccitt(const uint8_t* data, const size_t len) noexcept
        {
            uint16_t crc = 0xFFFFU;
            for (size_t i = 0; i < len; ++i)
            {
                crc ^= static_cast<uint16_t>(data[i]) << 8U;
                for (int bit = 0; bit < 8; ++bit)
                {
                    if ((crc & 0x8000U) != 0U)
                    {
                        crc = static_cast<uint16_t>((crc << 1U) ^ 0x1021U);
                    }
                    else
                    {
                        crc = static_cast<uint16_t>(crc << 1U);
                    }
                }
            }
            return crc;
        }

        static std::array<uint8_t, kPayloadSize> encode(const Frame& frame) noexcept
        {
            std::array<uint8_t, kPayloadSize> out{};
            out[0] = kMagic;
            out[1] = static_cast<uint8_t>((frame.flags & 0xF0U) | (kVersion & 0x0FU));
            out[2] = frame.seq;
            const float g_clamped = std::clamp(frame.gripper_norm, 0.0f, 1.0f);
            out[3] = static_cast<uint8_t>(g_clamped * 255.0f + 0.5f);

            for (size_t i = 0; i < kJointCount; ++i)
            {
                const float q = frame.q_target[i];
                std::memcpy(&out[4U + i * 4U], &q, sizeof(float));
            }

            const uint16_t crc = crc16Ccitt(out.data(), 28U);
            out[28] = static_cast<uint8_t>(crc & 0xFFU);
            out[29] = static_cast<uint8_t>((crc >> 8U) & 0xFFU);
            return out;
        }

        static DecodeStatus decode(const std::array<uint8_t, kPayloadSize>& raw,
                                   const std::array<float, kJointCount>& q_min,
                                   const std::array<float, kJointCount>& q_max,
                                   Frame& out) noexcept
        {
            if (raw[0] != kMagic)
            {
                return DecodeStatus::BadMagic;
            }
            if ((raw[1] & 0x0FU) != kVersion)
            {
                return DecodeStatus::BadVersion;
            }
            const uint16_t expected_crc = crc16Ccitt(raw.data(), 28U);
            const uint16_t wire_crc =
                static_cast<uint16_t>(raw[28]) | (static_cast<uint16_t>(raw[29]) << 8U);
            if (expected_crc != wire_crc)
            {
                return DecodeStatus::BadCrc;
            }

            Frame parsed{};
            parsed.flags = static_cast<uint8_t>(raw[1] & 0xF0U);
            parsed.seq = raw[2];
            parsed.gripper_norm = static_cast<float>(raw[3]) / 255.0f;

            for (size_t i = 0; i < kJointCount; ++i)
            {
                float q = 0.0f;
                std::memcpy(&q, &raw[4U + i * 4U], sizeof(float));
                if (!std::isfinite(q))
                {
                    return DecodeStatus::NonFiniteTarget;
                }
                const float clamped = std::clamp(q, q_min[i], q_max[i]);
                if (clamped != q)
                {
                    parsed.clamped_mask |= static_cast<uint8_t>(1U << i);
                }
                parsed.q_target[i] = clamped;
            }

            out = parsed;
            return DecodeStatus::Ok;
        }

        static const char* statusStr(const DecodeStatus st) noexcept
        {
            switch (st)
            {
            case DecodeStatus::Ok:              return "OK";
            case DecodeStatus::BadMagic:        return "BAD_MAGIC";
            case DecodeStatus::BadVersion:      return "BAD_VERSION";
            case DecodeStatus::BadCrc:          return "BAD_CRC";
            case DecodeStatus::NonFiniteTarget: return "NON_FINITE";
            default:                            return "UNKNOWN";
            }
        }
    };
} // namespace algo

#endif // ZENITH_CUSTOM_CONTROLLER_CODEC_HPP
