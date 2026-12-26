#pragma once

#include <cstdint>
#include <algorithm>

namespace supercap::safety {

// 只有最新且可用的反馈才能解除低能量切断状态。
inline constexpr std::uint8_t kCutoffPct = 5;
inline constexpr std::uint8_t kRestartPct = 10;
constexpr bool nextHold(bool held, std::uint8_t pct, bool available)
{
    if (!available || pct > 100U) return held;
    return pct <= kCutoffPct || (held && pct < kRestartPct);
}

// 每个数据源单独锁存。缺少采样时，既不触发也不解除阈值保护。
inline constexpr unsigned kLowPct = 15, kRecoverPct = 20;
inline constexpr float kLowBufferJ = 30.f, kRecoverBufferJ = 40.f;
// 判断可用性时需考虑本地使能指令。储备不足时仅锁定加速档。
constexpr bool noAssist(bool online, bool available, unsigned pct)
{
    return !online || !available || pct > 100U;
}
struct Protection {
    bool low_energy{}, low_buffer{};
    bool unavailable{true};

    constexpr void update(bool usable, unsigned pct, float buffer_j)
    {
        unavailable = !usable || pct > 100;
        if (!unavailable) low_energy = low_energy ? pct <= kRecoverPct : pct < kLowPct;
        if (buffer_j >= 0.f) low_buffer = low_buffer ? buffer_j <= kRecoverBufferJ : buffer_j < kLowBufferJ;
    }

    constexpr bool locked() const { return unavailable || low_energy || low_buffer; }
};

enum class GearRequest : std::uint8_t { None, Normal, Fast, ForceFast, Stopped };

constexpr GearRequest resolveGear(bool fast, bool locked, GearRequest request)
{
    if (locked) return fast ? GearRequest::Normal : GearRequest::None;
    return request;
}

struct Input {
    float referee_limit_w{50.0f};
    bool referee_online{false};
    bool cap_online{false};
    bool cap_available{false};
    std::uint8_t energy_pct{0};
    float buffer_energy_j{0.0f};
    bool buffer_valid{false};
    bool fault_safe{false};
    bool energy_hold{false};
    bool low_energy{}, low_buffer{}, manual{};
    // 仅供测试。cap_gear_force 允许 300 W 预设跳过保护降额
    // 和常规的 255 W 手动上限，fault_safe 仍具有更高优先级。
    bool test_bypass{};
    float manual_w{};
};

struct Decision {
    float referee_limit_w{50.0f};
    float target_w{0.0f};
    float boost_w{0.0f};
    bool conservative{true};
    bool discharge_allowed{false};
    bool protected_limit{false};
    bool sprint_derate{false};
};

inline float slew(float previous, const Decision& d, float step)
{
    if (d.target_w <= 0.f) return 0.f;
    if (d.protected_limit && previous > d.target_w) return d.target_w;
    return previous + std::clamp(d.target_w - previous, -step, step);
}

// 安全策略不保存状态。变化率限制和 500 Hz 电机功率限制仍由
// chassis_task 执行，本模块只计算安全边界并决定工作模式。
[[nodiscard]] Decision evaluate(const Input& input, float requested_boost_w);

} // 命名空间 supercap::safety
