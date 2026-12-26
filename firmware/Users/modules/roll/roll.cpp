#include "roll.hpp"
#include "roll_control.hpp"
#include "chassis_def.hpp"
#include "dji_m3508.hpp"
#include "fdcan.h"
#include "state.hpp"
#include "SeqBuf.hpp"

namespace roll
{
    namespace
    {
        using Motor = motor::DjiM3508Motor;
        using Bus = motor::MotorBase;
        SeqBuf<Status> published{};
        Gate gate{};
        bool initialized{};

        motor::DjiM3508Config config(std::uint8_t id)
        {
            return {.esc_id=id, .gear_ratio=1.f,
                    .vel_pid={.Kp=kKp, .Ki=kKi, .Kd=0.f, .MaxOutput=kCurrentA,
                              .Deadband=0.f, .IntegralLimit=kCurrentA}};
        }

        struct Pair
        {
            Motor left{&hfdcan3, config(kLeftId)};
            Motor right{&hfdcan3, config(kRightId)};

            void disable()
            {
                if (left.isEnabled()) left.disable();
                if (right.isEnabled()) right.disable();
            }
        };

        Pair& motors()
        {
            // 等 CubeMX 完成 FDCAN 实例绑定后再构造电机对象。
            static Pair pair;
            return pair;
        }

        bool healthy(const motor::DjiM3508ExtendedFeedback& fb)
        {
            return fb.error == motor::C620Error::Ok && fb.temperature_c <= chassis_def::kMaxTemperatureC;
        }

        bool busReady()
        {
            static std::uint32_t last_restart{};
            if (hfdcan3.State != HAL_FDCAN_STATE_BUSY) return false;
            const auto pending = hfdcan3.Instance->TXBRP;
            // CAN3 由这对摩擦轮独占，禁止将新指令排在过期的电流指令之后。
            if (pending) HAL_FDCAN_AbortTxRequest(&hfdcan3, pending);
            if (hfdcan3.Instance->PSR & FDCAN_PSR_BO)
            {
                const auto now = HAL_GetTick();
                if (now - last_restart >= chassis_def::kBusOffRestartCooldownMs)
                {
                    last_restart = now;
                    Bus::armTxGuardAfterRestart(&hfdcan3, chassis_def::kCanStartupGuardMs);
                    CLEAR_BIT(hfdcan3.Instance->CCCR, FDCAN_CCCR_INIT);
                }
                return false;
            }
            return !pending && !Bus::txGuardLeftMs(&hfdcan3);
        }
    }

    bool init()
    {
        (void)motors();
        initialized = Bus::registeredCount(&hfdcan3) == 2 &&
                      Bus::registeredMotorCount(&hfdcan3) == 2 && Bus::initBus(&hfdcan3);
        return initialized;
    }

    Status status() { return published.read(); }

    void tick(const RemoteState& remote, float dt_s, bool inhibited)
    {
        if (!initialized) return;
        auto& pair = motors();
        const auto left = pair.left.extendedFeedback();
        const auto right = pair.right.extendedFeedback();
        const std::uint8_t online = (pair.left.isOnline(chassis_def::kOfflineTimeoutMs) ? 1U : 0U) |
                                    (pair.right.isOnline(chassis_def::kOfflineTimeoutMs) ? 2U : 0U);
        const bool can_send = busReady();
        const auto now = HAL_GetTick();
        const bool valid = can_send && dt_s > 0.f && dt_s <= chassis_def::kMaxDtS;
        const bool ready = !inhibited && valid && remote.online &&
                           (!(online & 1U) || healthy(left)) &&
                           (!(online & 2U) || healthy(right));
        const bool run = gate.update(ready ? online : 0, now, remote.last_rx_ms,
                                     remote.switch_state, remote.wheel, remote.trigger);
        const float target = gate.advance(dt_s);
        const auto drive = [dt_s](Motor& motor, float speed) {
            if (!motor.enable() || !motor.setSpeedRadPerSec(speed)) return false;
            motor.updateVelocityControl(dt_s);
            return true;
        };
        if (gate.brake_mask)
        {
            // 只对停止前正在运行的轮子制动。制动不使用速度环积分，过零后不再施加反向电流。
            const auto brake = [now](Motor& motor, unsigned bit, int sign, int rpm) {
                if (!(gate.brake_mask & bit)) return;
                if (now - gate.brake_start_ms >= kBrakeTimeoutMs ||
                    !motor.isOnline(kBrakeFeedbackMs) || rpm * sign <= kBrakeReleaseRpm)
                {
                    gate.brake_mask &= ~bit;
                    motor.disable();
                    return;
                }
                const float current = -kKp * rotorRadS(static_cast<float>(rpm));
                motor.commitCurrentA(std::clamp(current, -kBrakeMaxA, kBrakeMaxA));
            };
            brake(pair.left, 1U, kLeftSign, left.rotor_rpm);
            brake(pair.right, 2U, kRightSign, right.rotor_rpm);
        }
        else if (!run || ((gate.active_mask & 1U) && !drive(pair.left, kLeftSign * target)) ||
                         ((gate.active_mask & 2U) && !drive(pair.right, kRightSign * target)))
        {
            if (run) gate = {};
            pair.disable();
        }
        // 两轮共用一帧。未参与本次启动的槽位保持零电流。
        if (can_send && online && !Motor::flushGroup(&hfdcan3, kGroupId))
        {
            gate = {};
            pair.disable();
        }
        published.write({true, gate.armed && !gate.brake_mask, gate.active_mask != 0,
                         online, gate.active_mask, gate.brake_mask, left.rotor_rpm,
                         right.rotor_rpm, gate.rpm});
    }
}
