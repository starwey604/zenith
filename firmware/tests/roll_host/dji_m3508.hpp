#pragma once
#include "fdcan.h"
#include <cstdlib>

namespace motor
{
    enum class C620Error { Ok, Fault };
    struct DjiM3508ExtendedFeedback
    {
        std::int16_t rotor_rpm{};
        unsigned temperature_c{};
        C620Error error{};
    };
    struct DjiM3508Config
    {
        unsigned esc_id;
        float gear_ratio;
        struct { float Kp, Ki, Kd, MaxOutput, Deadband, IntegralLimit; } vel_pid;
    };
    inline unsigned registered{}, online{}, frames{}, guard{};
    inline bool tx_ok = true;
    inline float speed[2]{};
    inline float current[2]{};
    inline unsigned age_ms[2]{};
    inline DjiM3508ExtendedFeedback feedback[2]{};
    struct MotorBase
    {
        static unsigned registeredCount(Can*) { return registered; }
        static unsigned registeredMotorCount(Can*) { return registered; }
        static bool initBus(Can* bus) { return bus == &hfdcan3; }
        static void armTxGuardAfterRestart(Can*, unsigned ms) { guard = ms; }
        static unsigned txGuardLeftMs(Can*) { return guard; }
    };
    struct DjiM3508Motor
    {
        unsigned slot;
        bool enabled{};
        DjiM3508Motor(Can* bus, DjiM3508Config cfg) : slot(cfg.esc_id - 6)
        {
            if (slot != registered++ || bus != &hfdcan3 || cfg.gear_ratio != 1.f) std::abort();
        }
        bool isEnabled() const { return enabled; }
        bool enable() { enabled = true; return true; }
        void disable() { enabled = false; speed[slot] = current[slot] = 0; }
        void commitCurrentA(float amps)
        {
            if (!enabled) std::abort();
            speed[slot] = 0;
            current[slot] = amps;
        }
        auto extendedFeedback() const { return feedback[slot]; }
        bool isOnline(unsigned timeout) const { return (online & (1u << slot)) && age_ms[slot] <= timeout; }
        bool setSpeedRadPerSec(float value) { speed[slot] = value; return enabled; }
        void updateVelocityControl(float) { if (!enabled) std::abort(); }
        static bool flushGroup(Can* bus, unsigned id)
        {
            if (bus != &hfdcan3 || id != 0x1FF) std::abort();
            ++frames;
            return tx_ok;
        }
    };
}
