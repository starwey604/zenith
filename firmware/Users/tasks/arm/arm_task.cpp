#include "arm_task.hpp"

#include "cmsis_os2.h"
#include "dm_motor.hpp"
#include "fdcan.h"
#include "logging.h"
#include "state.hpp"

extern "C" void StartArmTask(void*)
{
    // 仅注册关节，禁止使能、切换模式或发送运动指令帧。
    static motor::DmMotor joint(&hfdcan1, {.can_id = 0x01, .master_id = 0x11});
    if (!motor::MotorBase::initBus(&hfdcan1))
    {
        log_err("Arm: FDCAN1 init failed");
        osThreadExit();
    }

    // 六个关节每周期发送和接收各 6 帧，共 12 帧。按 250 Hz 计算，每秒共 3000 帧，
    // 约占 1 Mbps 经典 CAN 总线带宽的 35%～40%。若提高到 1 kHz，将超出总线容量。
    constexpr uint32_t kControlPeriodMs = 4;
    uint32_t next_tick = osKernelGetTickCount();
    for (;;)
    {
        // 后续在此读取 state::get<CustomControllerState>()，
        // 对目标值进行埃尔米特插值，并加入重力补偿。
        const auto fb = joint.feedback();
        ArmState snapshot{};
        snapshot.position_rad[0] = fb.position_rad;
        snapshot.speed_rad_s[0] = fb.speed_rad_s;
        snapshot.status[0] = fb.raw_status;
        snapshot.online_mask = joint.isOnline() ? 1U : 0U;
        snapshot.timestamp_ms = HAL_GetTick();
        state::write(snapshot);
        next_tick += kControlPeriodMs;
        osDelayUntil(next_tick);
    }
}
