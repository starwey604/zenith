#include "supercap_safety.hpp"

#include <algorithm>
#include <cmath>

namespace supercap::safety {
namespace {
// 本队底盘功率上限 50 W（裁判测试模式可能下发 80 W，这里不采纳）
constexpr float kDefaultRefereeLimitW = 50.0f;
constexpr float kMinRefereeLimitW = 30.0f;
constexpr float kMaxRefereeLimitW = 255.0f;
constexpr float kOfflineMarginW = 10.0f;
// 无超电辅助时的强制上限。实测功率 = 模型预测 + 模型误差 + 电路基底。
// 轻载误差约 +2 W，高电流/堵转约 +8~10 W。
// 上限设 40 W（预留 10 W 裕量），保证最坏情况下裁判实测 ≤ 50 W。
constexpr float kNoAssistCeilingW = 40.0f;
constexpr float kNoAssistLowBufferCeilingW = 35.0f;

constexpr float kBufferScale = 0.80f;
// cap_power accepts 0..500 W; only the TEST bypass may use values above 255 W.
constexpr float kMaxTestTargetW = 500.0f;

}

static constexpr Decision decide(const Input& input, const float requested_boost_w) {
    Decision out{};
    const float raw_ref = std::isfinite(input.referee_limit_w)
                              ? input.referee_limit_w
                              : kDefaultRefereeLimitW;
    out.referee_limit_w = std::clamp(raw_ref, kMinRefereeLimitW,
                                     kMaxRefereeLimitW);
    const float boost = std::isfinite(requested_boost_w)
                            ? std::clamp(requested_boost_w, 0.0f, 300.0f)
                            : 0.0f;

    if (input.fault_safe) {
        out.target_w = 0.0f;
        return out;
    }

    // The manual target must never become the fallback referee limit.
    const float margin = input.referee_online ? 0.f : kOfflineMarginW;
    const float base = std::max(kMinRefereeLimitW, out.referee_limit_w - margin);
    const bool low_buffer = input.low_buffer ||
                            (input.buffer_valid && input.buffer_energy_j < kLowBufferJ);
    // cap_available includes the local enable switch and the board's availability flag.
    const bool no_assist = noAssist(input.cap_online, input.cap_available, input.energy_pct);
    const bool protect = input.energy_hold ||
                         input.low_energy || input.energy_pct < kLowPct ||
                         low_buffer;
    const float manual_max = input.test_bypass ? kMaxTestTargetW : kMaxRefereeLimitW;
    const float manual = std::isfinite(input.manual_w)
        ? std::clamp(input.manual_w, 0.f, manual_max) : 0.f;
    if (no_assist || (protect && !input.test_bypass))
    {
        out.protected_limit = true;
        // 电容无法助力（掉线 / 不可用 / 低能量 / 低缓冲）时，起步 30→35 W 与
        // 反向 28→35 W 瞬态削峰必须全程参与；之前只在低缓冲时启用，
        // 超电掉线但缓冲未低时不削峰，是反向/堵转超功率的漏点之一。
        out.sprint_derate = true;
        out.target_w = low_buffer ? base * kBufferScale : base;
        // Cap the local budget after derating. Keep the referee limit and DATA[2] intact.
        if (no_assist)
        {
            const float ceiling = low_buffer ? kNoAssistLowBufferCeilingW : kNoAssistCeilingW;
            out.target_w = std::min(out.target_w, ceiling);
        }
        if (input.manual) out.target_w = std::min(out.target_w, manual);
        return out;
    }

    out.boost_w = input.manual ? 0.f : boost;
    out.target_w = input.manual ? std::max(0.f, manual - margin) : base + boost;
    out.conservative = out.target_w <= base;
    out.discharge_allowed = out.target_w > 0.f;
    return out;
}
// Exercise the complete cutoff/recharge sequence at compile time.
static constexpr bool checkRecovery()
{
    Input in{};
    in.cap_online = in.cap_available = true;
    for (const auto pct : {5, 0, 6, 5, 7, 9}) {
        in.energy_pct = static_cast<std::uint8_t>(pct);
        in.energy_hold = nextHold(in.energy_hold, in.energy_pct, true);
        const auto d = decide(in, 30);
        if (!in.energy_hold || d.target_w != 40 || d.boost_w != 0 || d.discharge_allowed)
            return false;
    }
    in.referee_online = true;
    if (decide(in, 30).target_w != 50) return false;
    in.referee_limit_w = 35;
    if (decide(in, 30).target_w != 35) return false;
    in.buffer_valid = true;
    in.buffer_energy_j = 10;
    if (decide(in, 30).target_w != 28) return false;
    in.fault_safe = true;
    if (decide(in, 30).target_w != 0) return false;
    in.fault_safe = false;
    in.buffer_energy_j = 0;
    if (decide(in, 30).target_w != 28) return false;
    in.cap_online = false;
    if (decide(in, 30).target_w != 28) return false;
    in.buffer_valid = false;
    in.referee_limit_w = 50;
    in.referee_online = false;
    if (!nextHold(true, 99, false) || !nextHold(true, 255, true)) return false;
    in.cap_online = false;
    if (decide(in, 30).target_w != 40) return false;
    in.cap_online = true;
    in.energy_pct = 10;
    in.energy_hold = nextHold(in.energy_hold, in.energy_pct, true);
    if (in.energy_hold || decide(in, 30).target_w != 40) return false;
    in.buffer_valid = true;
    if (decide(in, 30).target_w != 32 || decide(in, 30).boost_w != 0) return false;
    in.buffer_valid = false;
    in.energy_pct = 15;
    if (decide(in, 30).target_w != 70) return false;
    in.referee_online = true;
    if (decide(in, 30).target_w != 80) return false;
    in.energy_pct = 10;
    return decide(in, 30).target_w == 50 && decide(in, 0).target_w == 50;
}
static_assert(checkRecovery());

static constexpr bool checkTestBypass()
{
    Input in{};
    in.referee_online = true;
    in.manual = true;
    in.manual_w = 300;
    in.test_bypass = true;
    in.cap_online = in.cap_available = false;
    in.energy_hold = in.low_energy = in.low_buffer = true;
    in.energy_pct = 0;
    in.buffer_valid = true;
    in.buffer_energy_j = 0;
    if (decide(in, 50).target_w != 35) return false;
    in.cap_online = true;
    if (decide(in, 50).target_w != 35 || !decide(in, 50).sprint_derate) return false;
    in.cap_available = true;
    const auto bypass = decide(in, 50);
    if (bypass.target_w != 300 || bypass.protected_limit || bypass.boost_w != 0 ||
        bypass.conservative || !bypass.discharge_allowed)
        return false;
    in.fault_safe = true;
    if (decide(in, 50).target_w != 0) return false;
    in.fault_safe = false;
    in.test_bypass = false;
    if (decide(in, 50).target_w != 40) return false;
    in.manual_w = 500;
    in.test_bypass = true;
    if (decide(in, 50).target_w != 500) return false;
    in.test_bypass = false;
    in.low_energy = in.low_buffer = false;
    in.cap_online = in.cap_available = true;
    in.energy_hold = false;
    in.energy_pct = 80;
    in.buffer_energy_j = 60;
    if (decide(in, 50).target_w != 255) return false;
    in.test_bypass = true;
    if (decide(in, 50).target_w != 500) return false;
    in.manual_w = 300;
    in.test_bypass = false;
    in.manual = false;
    return decide(in, 50).target_w == 100;
}
static_assert(checkTestBypass());

Decision evaluate(const Input& input, float requested_boost_w)
{
    return decide(input, requested_boost_w);
}

} // namespace supercap::safety
