#ifndef ZENITH_HERMITE_INTERPOLATOR_HPP
#define ZENITH_HERMITE_INTERPOLATOR_HPP

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace algo
{
    enum class HermiteOrder : uint8_t
    {
        Cubic = 3,
        Quintic = 5,
    };

    template <size_t N = 6>
    struct HermiteConfig
    {
        HermiteOrder order{HermiteOrder::Quintic};
        std::array<float, N> q_min{};
        std::array<float, N> q_max{};
        std::array<float, N> v_max{};
        std::array<float, N> a_max{};
        float nominal_dt_s{1.0f / 30.0f};
        float min_segment_dt_s{0.015f};
        float max_segment_dt_s{0.080f};
        float dt_ema_alpha{0.25f};
        float packet_timeout_s{0.250f};

        static HermiteConfig defaults() noexcept
        {
            HermiteConfig cfg{};
            cfg.q_min.fill(-3.14f);
            cfg.q_max.fill(3.14f);
            cfg.v_max.fill(4.0f);
            cfg.a_max.fill(12.0f);
            return cfg;
        }
    };

    // Deterministic, zero-HAL, zero-heap Cubic (C1) & Quintic (C2) Hermite trajectory resampler.
    // Smooths low-rate (30-50 Hz) custom-controller joint targets into a 250 Hz reference stream,
    // adapts segment duration to wireless jitter, enforces velocity/acceleration/position bounds,
    // and smoothly brakes to zero velocity on packet loss (never extrapolates linearly).
    template <size_t N = 6>
    class HermiteInterpolator
    {
    public:
        using Vec = std::array<float, N>;

        struct Sample
        {
            Vec q_ref{};
            Vec dq_ref{};
            Vec ddq_ref{};
            bool decelerating{false};
            bool timed_out{false};
        };

        explicit HermiteInterpolator(const HermiteConfig<N>& cfg = HermiteConfig<N>::defaults()) noexcept
            : m_cfg(cfg)
        {
            Vec zeros{};
            reset(zeros, zeros);
        }

        void configure(const HermiteConfig<N>& cfg) noexcept
        {
            m_cfg = cfg;
            for (size_t i = 0; i < N; ++i)
            {
                if (m_cfg.q_min[i] > m_cfg.q_max[i])
                {
                    std::swap(m_cfg.q_min[i], m_cfg.q_max[i]);
                }
                m_cfg.v_max[i] = std::max(0.05f, std::fabs(m_cfg.v_max[i]));
                m_cfg.a_max[i] = std::max(0.2f, std::fabs(m_cfg.a_max[i]));
            }
            m_cfg.min_segment_dt_s = std::max(0.004f, m_cfg.min_segment_dt_s);
            m_cfg.max_segment_dt_s = std::max(m_cfg.min_segment_dt_s, m_cfg.max_segment_dt_s);
            m_cfg.nominal_dt_s = std::clamp(m_cfg.nominal_dt_s, m_cfg.min_segment_dt_s, m_cfg.max_segment_dt_s);
            m_cfg.packet_timeout_s = std::max(m_cfg.max_segment_dt_s, m_cfg.packet_timeout_s);
        }

        [[nodiscard]] const HermiteConfig<N>& config() const noexcept { return m_cfg; }

        void setOrder(const HermiteOrder order) noexcept { m_cfg.order = order; }

        void reset(const Vec& q_now, const Vec& dq_now) noexcept
        {
            for (size_t i = 0; i < N; ++i)
            {
                const float q_safe = std::isfinite(q_now[i])
                                         ? std::clamp(q_now[i], m_cfg.q_min[i], m_cfg.q_max[i])
                                         : 0.0f;
                const float dq_safe = std::isfinite(dq_now[i])
                                          ? std::clamp(dq_now[i], -m_cfg.v_max[i], m_cfg.v_max[i])
                                          : 0.0f;
                m_q_cur[i] = q_safe;
                m_dq_cur[i] = dq_safe;
                m_ddq_cur[i] = 0.0f;
                m_last_target[i] = q_safe;
                m_seg[i] = {};
                m_seg[i].c0 = q_safe;
                m_seg[i].duration = m_cfg.nominal_dt_s;
            }
            m_filtered_dt = m_cfg.nominal_dt_s;
            m_t_in_seg = 0.0f;
            m_time_since_pkt = 0.0f;
            m_has_target = false;
            m_decelerating = false;
            m_timed_out = false;
        }

        // Push a new low-rate target. Returns false if any element is NaN/Inf (packet rejected).
        bool pushTarget(const Vec& q_target, const float dt_packet_s) noexcept
        {
            Vec clamped_target{};
            for (size_t i = 0; i < N; ++i)
            {
                if (!std::isfinite(q_target[i]))
                {
                    return false;
                }
                clamped_target[i] = std::clamp(q_target[i], m_cfg.q_min[i], m_cfg.q_max[i]);
            }

            float dt_meas = dt_packet_s;
            if (!std::isfinite(dt_meas) || dt_meas <= 0.0f)
            {
                dt_meas = m_has_target ? m_time_since_pkt : m_cfg.nominal_dt_s;
            }
            const float dt_clamped = std::clamp(dt_meas, m_cfg.min_segment_dt_s, m_cfg.max_segment_dt_s);
            if (!m_has_target)
            {
                m_filtered_dt = dt_clamped;
            }
            else
            {
                const float alpha = std::clamp(m_cfg.dt_ema_alpha, 0.05f, 1.0f);
                m_filtered_dt = (1.0f - alpha) * m_filtered_dt + alpha * dt_clamped;
            }

            const float base_T = std::clamp(m_filtered_dt, m_cfg.min_segment_dt_s, m_cfg.max_segment_dt_s);

            for (size_t i = 0; i < N; ++i)
            {
                const float q0 = m_q_cur[i];
                const float v0 = m_dq_cur[i];
                const float a0 = (m_cfg.order == HermiteOrder::Quintic) ? m_ddq_cur[i] : 0.0f;
                const float q1 = clamped_target[i];

                // Online tangent velocity estimate with overshoot/reversal damping.
                float v1 = 0.0f;
                if (m_has_target)
                {
                    const float dq_pkt = q1 - m_last_target[i];
                    const float dq_rem = q1 - q0;
                    if (std::fabs(dq_pkt) > 1e-4f && (dq_pkt * dq_rem) > 0.0f)
                    {
                        const float v_raw = dq_pkt / dt_clamped;
                        const float v_cap_rem = 1.25f * std::fabs(dq_rem) / base_T;
                        const float v_lim = std::min(m_cfg.v_max[i], v_cap_rem);
                        const float v_est = std::clamp(v_raw, -v_lim, v_lim);
                        // Bound target tangent velocity change to what a_max can physically achieve in base_T.
                        const float max_dv_seg = m_cfg.a_max[i] * base_T;
                        v1 = std::clamp(v_est, v0 - max_dv_seg, v0 + max_dv_seg);
                    }
                }
                const float a1 = 0.0f;

                // Automatically stretch segment duration if a large step would violate v_max or a_max.
                const float dist = std::fabs(q1 - q0);
                const float vel_coeff = (m_cfg.order == HermiteOrder::Quintic) ? 1.875f : 1.5f;
                const float acc_coeff = (m_cfg.order == HermiteOrder::Quintic) ? 5.774f : 6.0f;
                const float t_vel = (dist > 1e-6f) ? (vel_coeff * dist / m_cfg.v_max[i]) : base_T;
                const float t_acc = (dist > 1e-6f) ? std::sqrt(acc_coeff * dist / m_cfg.a_max[i]) : base_T;
                // Also allow time to brake initial speed v0 safely within a_max.
                const float t_brake = std::fabs(v0) / m_cfg.a_max[i];
                const float T = std::max({base_T, t_vel, t_acc, t_brake});

                // If segment had to stretch for a huge step, settle smoothly to zero end velocity.
                float v1_eff = (T > base_T * 1.15f) ? 0.0f : v1;

                buildSegment(m_seg[i], q0, v0, a0, q1, v1_eff, a1, T, m_cfg.order);
                // For Cubic (C1), initial acceleration is unconstrained and can spike on reversals;
                // stretch T if |ddq(0)| exceeds a_max so velocity stays smooth within physical bounds.
                if (m_cfg.order == HermiteOrder::Cubic)
                {
                    const float a0_cubic = std::fabs(2.0f * m_seg[i].c2 / (T * T));
                    if (a0_cubic > m_cfg.a_max[i])
                    {
                        const float T_safe = T * std::sqrt(a0_cubic / m_cfg.a_max[i]);
                        v1_eff = 0.0f;
                        buildSegment(m_seg[i], q0, v0, a0, q1, v1_eff, a1, T_safe, m_cfg.order);
                    }
                }
                m_last_target[i] = q1;
            }

            m_t_in_seg = 0.0f;
            m_time_since_pkt = 0.0f;
            m_has_target = true;
            m_decelerating = false;
            m_timed_out = false;
            return true;
        }

        Sample sample(const float dt_ctrl_s) noexcept
        {
            const float dt = (std::isfinite(dt_ctrl_s) && dt_ctrl_s > 0.0f) ? dt_ctrl_s : 0.004f;

            if (!m_has_target)
            {
                Sample s{};
                s.q_ref = m_q_cur;
                s.dq_ref = m_dq_cur;
                s.ddq_ref = m_ddq_cur;
                return s;
            }

            m_t_in_seg += dt;
            m_time_since_pkt += dt;
            m_timed_out = (m_time_since_pkt >= m_cfg.packet_timeout_s);

            bool any_decel = false;
            for (size_t i = 0; i < N; ++i)
            {
                const auto& seg = m_seg[i];
                if (m_t_in_seg <= seg.duration)
                {
                    const float inv_T = 1.0f / seg.duration;
                    const float u = std::clamp(m_t_in_seg * inv_T, 0.0f, 1.0f);
                    float q = 0.0f;
                    float dq = 0.0f;
                    float ddq = 0.0f;
                    evalSegment(seg, u, inv_T, q, dq, ddq);

                    // Final safety clamping on position, speed and acceleration.
                    const float q_clamped = std::clamp(q, m_cfg.q_min[i], m_cfg.q_max[i]);
                    if (q_clamped != q)
                    {
                        dq = 0.0f;
                        ddq = 0.0f;
                    }
                    m_q_cur[i] = q_clamped;
                    m_dq_cur[i] = std::clamp(dq, -m_cfg.v_max[i], m_cfg.v_max[i]);
                    m_ddq_cur[i] = std::clamp(ddq, -m_cfg.a_max[i], m_cfg.a_max[i]);
                }
                else
                {
                    // Packet loss / overdue target: NEVER extrapolate linearly.
                    // Smoothly decelerate velocity to zero within a_max and hold safely inside soft limits.
                    any_decel = true;
                    const float v_prev = m_dq_cur[i];
                    const float max_dv = m_cfg.a_max[i] * dt;
                    float v_next = 0.0f;
                    float a_used = 0.0f;
                    if (std::fabs(v_prev) <= max_dv)
                    {
                        v_next = 0.0f;
                        a_used = -v_prev / dt;
                    }
                    else
                    {
                        const float sign = (v_prev > 0.0f) ? 1.0f : -1.0f;
                        v_next = v_prev - sign * max_dv;
                        a_used = -sign * m_cfg.a_max[i];
                    }
                    const float q_next = m_q_cur[i] + 0.5f * (v_prev + v_next) * dt;
                    const float q_clamped = std::clamp(q_next, m_cfg.q_min[i], m_cfg.q_max[i]);
                    if (q_clamped != q_next)
                    {
                        v_next = 0.0f;
                        a_used = 0.0f;
                    }
                    m_q_cur[i] = q_clamped;
                    m_dq_cur[i] = v_next;
                    m_ddq_cur[i] = a_used;
                }
            }

            m_decelerating = any_decel;

            Sample s{};
            s.q_ref = m_q_cur;
            s.dq_ref = m_dq_cur;
            s.ddq_ref = m_ddq_cur;
            s.decelerating = m_decelerating;
            s.timed_out = m_timed_out;
            return s;
        }

        [[nodiscard]] bool hasTarget() const noexcept { return m_has_target; }
        [[nodiscard]] bool isTimedOut() const noexcept { return m_timed_out; }
        [[nodiscard]] float filteredPacketDt() const noexcept { return m_filtered_dt; }

    private:
        struct Segment
        {
            float c0{};
            float c1{};
            float c2{};
            float c3{};
            float c4{};
            float c5{};
            float duration{1.0f / 30.0f};
            HermiteOrder order{HermiteOrder::Quintic};
        };

        static void buildSegment(Segment& seg,
                                 const float q0, const float v0, const float a0,
                                 const float q1, const float v1, const float a1,
                                 const float T, const HermiteOrder order) noexcept
        {
            seg.duration = T;
            seg.order = order;
            const float m0 = T * v0;
            const float m1 = T * v1;

            if (order == HermiteOrder::Cubic)
            {
                // p(u) = c0 + c1*u + c2*u^2 + c3*u^3
                const float dq = q1 - q0;
                seg.c0 = q0;
                seg.c1 = m0;
                seg.c2 = 3.0f * dq - 2.0f * m0 - m1;
                seg.c3 = -2.0f * dq + m0 + m1;
                seg.c4 = 0.0f;
                seg.c5 = 0.0f;
            }
            else
            {
                // Quintic Hermite: p(u) = c0 + c1*u + c2*u^2 + c3*u^3 + c4*u^4 + c5*u^5
                const float k0 = T * T * a0;
                const float k1 = T * T * a1;
                seg.c0 = q0;
                seg.c1 = m0;
                seg.c2 = 0.5f * k0;
                const float delta = q1 - seg.c0 - seg.c1 - seg.c2;
                const float d1 = m1 - seg.c1 - 2.0f * seg.c2;
                const float d2 = k1 - 2.0f * seg.c2;
                seg.c3 = 10.0f * delta - 4.0f * d1 + 0.5f * d2;
                seg.c4 = -15.0f * delta + 7.0f * d1 - d2;
                seg.c5 = 6.0f * delta - 3.0f * d1 + 0.5f * d2;
            }
        }

        static void evalSegment(const Segment& seg, const float u, const float inv_T,
                                float& q, float& dq, float& ddq) noexcept
        {
            const float inv_T2 = inv_T * inv_T;
            if (seg.order == HermiteOrder::Cubic)
            {
                q = ((seg.c3 * u + seg.c2) * u + seg.c1) * u + seg.c0;
                dq = ((3.0f * seg.c3 * u + 2.0f * seg.c2) * u + seg.c1) * inv_T;
                ddq = (6.0f * seg.c3 * u + 2.0f * seg.c2) * inv_T2;
            }
            else
            {
                q = ((((seg.c5 * u + seg.c4) * u + seg.c3) * u + seg.c2) * u + seg.c1) * u + seg.c0;
                dq = ((((5.0f * seg.c5 * u + 4.0f * seg.c4) * u + 3.0f * seg.c3) * u + 2.0f * seg.c2) * u +
                      seg.c1) * inv_T;
                ddq = (((20.0f * seg.c5 * u + 12.0f * seg.c4) * u + 6.0f * seg.c3) * u + 2.0f * seg.c2) *
                      inv_T2;
            }
        }

        HermiteConfig<N> m_cfg{};
        std::array<Segment, N> m_seg{};
        Vec m_q_cur{};
        Vec m_dq_cur{};
        Vec m_ddq_cur{};
        Vec m_last_target{};
        float m_filtered_dt{1.0f / 30.0f};
        float m_t_in_seg{0.0f};
        float m_time_since_pkt{0.0f};
        bool m_has_target{false};
        bool m_decelerating{false};
        bool m_timed_out{false};
    };
} // namespace algo

#endif // ZENITH_HERMITE_INTERPOLATOR_HPP
