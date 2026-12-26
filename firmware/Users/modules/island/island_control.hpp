#pragma once
#include "island_motion.hpp"
#include "dm_mit.hpp"

namespace island::control
{
    using namespace motion;
    using Frame = std::array<std::uint8_t, 8>;
    constexpr Frame disable{255,255,255,255,255,255,255,0xFD};

    struct Axis
    {
        // Motor radians per mechanism radian, motor zero, motor-side limits and gains.
        float ratio{}, zero{}, speed_limit{}, torque_limit{};
        float kp_max{}, kd_max{}, kp{}, kd{}, feedforward{};
        float soft_min{}, soft_max{}; // Mechanism radians, legs only.
    };

    struct Settings
    {
        Calibration motion{};
        std::array<Axis, 4> axes{};
        unsigned freshness_ms{};
    };

    // One call per chassis tick. No command is retained across calls.
    struct Request
    {
        Event event{};
        Pair speeds{};
        bool authorized{}, remote_ok{}, spinning{}, manual{};
    };

    inline bool valid(const Settings& s, const island_def::Configs& motors)
    {
        const auto& c = s.motion;
        if (!c.valid() || !s.freshness_ms || s.freshness_ms >= island_def::kOfflineTimeoutMs)
            return false;
        for (unsigned i = 0; i < 4; ++i)
        {
            const auto& m = motors[i];
            const auto& a = s.axes[i];
            if (island_def::validate(motors, i) != island_def::Result::Listening ||
                m.mode != motor::DmMode::MIT || !m.direction || !m.mos_limit_c ||
                !m.rotor_limit_c || *m.watchdog_ms < c.watchdog_ms) return false;
            for (float x : {a.ratio,a.zero,a.speed_limit,a.torque_limit,a.kp_max,a.kd_max,
                            a.kp,a.kd,a.feedforward,a.soft_min,a.soft_max})
                if (!std::isfinite(x)) return false;
            if (a.ratio <= 0 || a.speed_limit <= 0 || a.speed_limit > m.v_max ||
                a.torque_limit <= 0 || a.torque_limit > m.t_max ||
                std::abs(a.feedforward) >= a.torque_limit ||
                a.kp_max <= 0 || a.kd_max <= 0 || a.kd <= 0 || a.kd > a.kd_max ||
                a.kp > a.kp_max || a.kd/a.kd_max < 1.f/4095) return false;
            if (i < 2)
            {
                if (a.kp != 0 || c.speed_max*a.ratio > a.speed_limit) return false;
                continue;
            }
            if (a.kp/a.kp_max < 1.f/4095 || a.soft_min > c.home || a.soft_max < c.extended)
                return false;
            for (float q : {a.soft_min,a.soft_max})
                if (std::abs(a.zero + *m.direction*a.ratio*q) > m.p_max) return false;
        }
        return true;
    }

    inline Frame encode(const island_def::Config& m, const Axis& a, float p, float v)
    {
        const auto code = [](float x, float max, unsigned top) {
            return static_cast<std::uint16_t>((x + max) * top / (2*max));
        };
        Frame f{};
        motor::packMit(f.data(), code(p,m.p_max,65535), code(v,m.v_max,4095),
                       std::uint16_t(a.kp/a.kp_max*4095), std::uint16_t(a.kd/a.kd_max*4095),
                       code(a.feedforward,m.t_max,4095));
        return f;
    }

    class Controller
    {
        const Settings& cfg;
        const island_def::Configs& motors;
        Model planner;
        bool permitted;
        Pair previous{};
        unsigned pending{}, attempts{};
        std::array<unsigned,4> last{};
        unsigned sent_mask{};

        template<class Sink>
        void release(Sink& send)
        {
            if (!pending || attempts >= 2) return;
            ++attempts;
            for (unsigned i=0; i<4; ++i)
                if (pending & (1U<<i))
                {
                    if (send(i,disable)) pending &= ~(1U<<i);
                    else ++failed;
                }
        }

    public:
        Preview output{};
        unsigned failed{}, max_gap_ms{};
        Controller(const Settings& s, const island_def::Configs& m, bool allow)
            : cfg(s), motors(m), planner(s.motion), permitted(allow && valid(s,m)) {}

        bool active() const { return sent_mask != 0; }
        bool releasing() const { return pending != 0; }
        bool moving() const
        {
            return active() && (output.phase != Phase::Tracking ||
                                output.tracks[0] != 0.f || output.tracks[1] != 0.f);
        }
        bool ready() const { return permitted; }

        template<class Sink>
        void halt(Sink& send, Fault reason = Fault::Emergency)
        {
            if (active() || output.phase == Phase::Ready || output.due)
            {
                attempts = 0; pending = 15;
                sent_mask = 0;
                output = planner.abort(reason);
            }
            release(send);
        }

        template<class Snapshot, class Sink>
        void step(unsigned now, const Request& r, const Snapshot& rx, Sink& send)
        {
            if (!permitted) return;
            if (pending) { release(send); return; }
            if (!r.authorized || r.event == Event::Stop)
            {
                halt(send, r.event == Event::Stop ? Fault::None : Fault::Remote);
                return;
            }
            Input in{};
            in.lower = Pair{cfg.axes[2].soft_min,cfg.axes[3].soft_min};
            in.upper = Pair{cfg.axes[2].soft_max,cfg.axes[3].soft_max};
            in.event = r.event;
            in.manual = r.manual;
            in.remote_ok = r.remote_ok;
            in.spinning = r.spinning;
            in.requested = r.speeds;
            in.online = rx.online_mask & rx.registered_mask;
            in.faults = rx.fault_mask;
            for (unsigned i=0; i<4; ++i)
            {
                const auto& m = motors[i];
                const auto& a = cfg.axes[i];
                const auto& f = rx.motors[i];
                if (f.status == unsigned(motor::DmStatus::Enabled)) in.enabled |= 1U<<i;
                if (!f.rx_count || now-f.received_ms >= cfg.freshness_ms ||
                    !std::isfinite(f.position_rad) || !(std::abs(f.speed_rad_s) <= a.speed_limit) ||
                    !(std::abs(f.torque_nm) <= a.torque_limit)) in.faults |= 1U<<i;
                const float scale = *m.direction*a.ratio;
                if (i<2) in.speed[i] = f.speed_rad_s/scale;
                else in.angle[i-2] = (f.position_rad-a.zero)/scale;
            }
            const bool armed = active() || output.phase == Phase::Ready;
            output = planner.step(now,in);
            if (output.phase == Phase::Disabled || output.phase == Phase::Fault)
            {
                if (armed) { attempts = 0; pending = 15; sent_mask = 0; release(send); }
                return;
            }
            if (!output.due) { if (!active()) previous = in.angle; return; }
            const unsigned first = output.due == 3 ? 0 : 2;
            std::array<Frame,2> pair{};
            for (unsigned j=0; j<2; ++j)
            {
                const unsigned i = first+j;
                const auto& m = motors[i];
                const auto& a = cfg.axes[i];
                const auto& f = rx.motors[i];
                const float scale = *m.direction*a.ratio;
                const float p = first ? a.zero + scale*output.legs[j] : 0.f;
                const float v = scale*(first ? (output.legs[j]-previous[j]) *
                    island_def::kPlannedCommandHz : output.tracks[j]);
                const float torque = a.kp*(p-f.position_rad)+a.kd*(v-f.speed_rad_s)+a.feedforward;
                if (first && !(a.soft_min <= output.legs[j] && output.legs[j] <= a.soft_max))
                { halt(send,Fault::Limit); return; }
                if (!(std::abs(p)<=m.p_max && std::abs(v)<=a.speed_limit &&
                      std::abs(torque)<=a.torque_limit))
                { halt(send,Fault::Limit); return; }
                pair[j] = encode(m,a,p,v);
            }
            for (unsigned j=0; j<2; ++j)
            {
                const unsigned i = first+j;
                if (!send(i,pair[j])) { ++failed; halt(send,Fault::Transmission); return; }
                if (sent_mask & (1U<<i)) max_gap_ms = std::max(max_gap_ms,now-last[i]);
                sent_mask |= 1U<<i;
                last[i] = now;
            }
            if (first) previous = output.legs;
        }
    };
}
