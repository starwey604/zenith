#pragma once

#include "island_motor_def.hpp"

namespace island
{
    struct Health
    {
        bool online;
        bool drive_fault;
        bool mos_hot;
        bool rotor_hot;

        constexpr bool fault() const { return drive_fault || mos_hot || rotor_hot; }
    };

    // Only a fresh sample can establish a link. Old data must never revive on tick wrap.
    constexpr Health assess(const island_def::Config& config, bool previously_online,
                            bool new_sample, std::uint32_t age_ms, motor::DmStatus status,
                            std::uint8_t mos_c, std::uint8_t rotor_c)
    {
        if ((!new_sample && !previously_online) || age_ms >= island_def::kOfflineTimeoutMs)
            return {};

        using motor::DmStatus;
        return {
            true,
            status != DmStatus::Enabled && status != DmStatus::Disabled,
            status == DmStatus::MosOverTemp ||
                (config.mos_limit_c && mos_c >= *config.mos_limit_c),
            status == DmStatus::CoilOverTemp ||
                (config.rotor_limit_c && rotor_c >= *config.rotor_limit_c)
        };
    }
}
