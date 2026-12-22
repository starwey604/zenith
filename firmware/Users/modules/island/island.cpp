#include "island.hpp"
#include "island_settings.hpp"
#include "island_motor_def.hpp"
#include "island_health.hpp"

#include "fdcan.h"
#include "logging.h"
#include "motor_base.hpp"
#include "state.hpp"
#include <atomic>

namespace island
{
    namespace
    {
        using namespace island_def;
        struct Sample
        {
            motor::DmRawFeedback raw;
            std::uint32_t received_ms, count, rejected;
        };

        struct Receiver
        {
            std::uint16_t id;
            SeqBuf<Sample> latest;
        };

        std::array<Receiver, kCount> receivers{};
        constexpr std::array<const char*, kCount> names{"RTrack", "LTrack", "LLeg", "RLeg"};
        std::array<std::atomic<Result>, kCount> results{};
        std::uint8_t registered{};
        bool initialized{};
        bool config_ok{true};

        // The CAN ISR is the only writer to each raw sample.
        void receive(void* context, const std::uint8_t* data, std::uint32_t length)
        {
            auto& slot = *static_cast<Receiver*>(context);
            if (!data || length != 8 || (data[0] & 0x0FU) != slot.id)
            {
                slot.latest.manipulate([](Sample& s) { ++s.rejected; });
                return;
            }
            slot.latest.manipulate([&](Sample& s) {
                s.raw = motor::unpackDmFeedback(data);
                s.received_ms = HAL_GetTick();
                ++s.count;
            });
        }

        const char* description(Result result)
        {
            switch (result)
            {
                case Result::Listening: return "RX only";
                case Result::Conflict: return "ID conflict";
                case Result::BadConfig: return "invalid parameters";
                case Result::RegistrationFailed: return "registration failed";
                default: return "pending configuration";
            }
        }
    }

    bool init()
    {
        if (initialized) return config_ok;
        initialized = true;
        for (std::size_t i = 0; i < kCount; ++i)
        {
            const auto& c = kMotors[i];
            auto result = validate(kMotors, i);
            if (result == Result::Listening)
            {
                receivers[i].id = c.can_id;
                if (motor::MotorBase::registerRxCallback(&hfdcan2, *c.master_id, receive, &receivers[i]))
                    registered |= 1U << i;
                else
                    result = Result::RegistrationFailed;
            }
            results[i].store(result);
            if (result != Result::Listening && result != Result::Pending)
            {
                config_ok = false;
                log_err("[island] CAN2 %s id=0x%02X %s", names[i], unsigned(c.can_id), description(result));
            }
        }
        poll(0.0f);
        log_inf("[island] CAN2 RX mask=0x%X, TX %s", unsigned(registered), kAllowTx ? "gated" : "disabled");
        return config_ok;
    }

    void poll(float)
    {
        if (!registered) return;
        // Convert outside the ISR. The chassis task owns this snapshot.
        static IslandState snapshot{};
        static_assert(snapshot.motors.size() == kCount);
        const auto previous = snapshot.online_mask;
        snapshot.registered_mask = registered;
        snapshot.online_mask = snapshot.stale_mask = 0;
        snapshot.fault_mask = snapshot.mos_hot_mask = snapshot.rotor_hot_mask = 0;
        for (std::size_t i = 0; i < kCount; ++i)
        {
            if (!(registered & (1U << i))) continue;
            const auto s = receivers[i].latest.read();
            auto& m = snapshot.motors[i];
            m.rejected = s.rejected;
            if (!s.count) continue;
            const auto& c = kMotors[i];
            const bool updated = s.count != m.rx_count;
            if (updated)
            {
                m.position_rad = motor::dmFromRaw(s.raw.position, motor::kDmPositionBits, -c.p_max, c.p_max);
                m.speed_rad_s = motor::dmFromRaw(s.raw.velocity, motor::kDmVelocityBits, -c.v_max, c.v_max);
                m.torque_nm = motor::dmFromRaw(s.raw.torque, motor::kDmTorqueBits, -c.t_max, c.t_max);
                m.status = s.raw.status;
                m.mos_c = s.raw.mos_c;
                m.rotor_c = s.raw.rotor_c;
                m.received_ms = s.received_ms;
                m.rx_count = s.count;
            }
            const auto bit = static_cast<std::uint8_t>(1U << i);
            const auto h = assess(c, (previous & bit) != 0, updated, HAL_GetTick() - m.received_ms,
                                  static_cast<motor::DmStatus>(m.status), m.mos_c, m.rotor_c);
            if (h.online) snapshot.online_mask |= bit;
            else
            {
                snapshot.stale_mask |= bit;
                if (previous & bit) ++m.loss_count;
            }
            if (h.fault()) snapshot.fault_mask |= bit;
            if (h.mos_hot) snapshot.mos_hot_mask |= bit;
            if (h.rotor_hot) snapshot.rotor_hot_mask |= bit;
        }
        state::write(snapshot);
    }

    namespace
    {
        // Construct only in the chassis task, before starting motion.
        control::Controller& controller()
        {
            static control::Controller instance(control::kSettings, kMotors, kAllowTx);
            return instance;
        }

        bool transmit(unsigned i, const control::Frame& frame)
        {
            if constexpr (!kAllowTx) return false;
            const auto free = HAL_FDCAN_GetTxFifoFreeLevel(&hfdcan2);
            if (!free || (frame != control::disable && free <= 1)) return false;
            return motor::MotorBase::sendClassicFrame(&hfdcan2, kMotors[i].can_id,
                                                       frame.data(), frame.size());
        }
    }

    void tick(unsigned now_ms, const control::Request& request)
    {
        if constexpr (kAllowTx)
        {
            auto& c = controller();
            if (!configured()) return;
            c.step(now_ms,request,state::get<IslandState>(),transmit);
        }
    }

    bool configured()
    {
        if constexpr (kAllowTx)
            return registered == 15 && controller().ready() && control::kStopLimits.valid();
        return false;
    }

    bool releasing()
    {
        if constexpr (kAllowTx) return controller().releasing();
        return false;
    }

    motion::Phase phase()
    {
        if constexpr (kAllowTx) return controller().output.phase;
        return motion::Phase::Disabled;
    }

    void stopAll()
    {
        if constexpr (kAllowTx) controller().halt(transmit);
    }

    bool active()
    {
        if constexpr (kAllowTx) return controller().moving();
        return false;
    }

    std::uint8_t onlineMask()
    {
        return state::get<IslandState>().online_mask;
    }

    void printStatus()
    {
        const auto snapshot = state::get<IslandState>();
        log_inf("[island] CAN2 TX %s, online=0x%X", kAllowTx ? "gated" : "disabled", unsigned(snapshot.online_mask));
        log_inf("  registered=%X stale=%X fault=%X hot_mos=%X hot_rotor=%X",
                unsigned(snapshot.registered_mask), unsigned(snapshot.stale_mask),
                unsigned(snapshot.fault_mask), unsigned(snapshot.mos_hot_mask),
                unsigned(snapshot.rotor_hot_mask));
        for (std::size_t i = 0; i < kCount; ++i)
        {
            const auto& c = kMotors[i];
            const auto& m = snapshot.motors[i];
            const auto* model = c.model == Model::DM4310 ? "DM4310" : "DM-J6248P-2EC";
            log_inf("  %s %s id=0x%02X %s", names[i], model, unsigned(c.can_id), description(results[i].load()));
            if (!c.master_id)
            {
                log_inf("    master=unset");
                continue;
            }
            log_inf("    master=0x%03X rx=%lu rejected=%lu", unsigned(*c.master_id),
                    static_cast<unsigned long>(m.rx_count), static_cast<unsigned long>(m.rejected));
            if (c.feedback == Feedback::Reply && !m.rx_count)
                log_inf("    reply mode, no active query");
            if (!m.rx_count) continue;
            log_inf("    last=%s losses=%lu local_limits=%s/%s",
                    motor::dmStatusName(static_cast<motor::DmStatus>(m.status)),
                    static_cast<unsigned long>(m.loss_count),
                    c.mos_limit_c ? "set" : "unset", c.rotor_limit_c ? "set" : "unset");
            log_inf("    %s age=%lu ms status=0x%X MOS=%uC rotor=%uC",
                    (snapshot.online_mask & (1U << i)) ? "online" : "stale",
                    static_cast<unsigned long>(HAL_GetTick() - m.received_ms),
                    unsigned(m.status), unsigned(m.mos_c), unsigned(m.rotor_c));
            log_inf("    pos=%.3f rad spd=%.2f rad/s torque=%.2f Nm",
                    double(m.position_rad), double(m.speed_rad_s), double(m.torque_nm));
        }
    }
}
