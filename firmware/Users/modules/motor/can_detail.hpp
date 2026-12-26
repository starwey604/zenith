#pragma once

#include "main.h"

#define ITCM_FUNC __attribute__((section(".itcm_text")))

namespace motor::detail {

constexpr unsigned bus_count = 3;

inline unsigned busIndex(const FDCAN_HandleTypeDef* bus) {
    if (bus) {
        if (bus->Instance == FDCAN1) return 0;
        if (bus->Instance == FDCAN2) return 1;
        if (bus->Instance == FDCAN3) return 2;
    }
    return bus_count;
}

// 保护单核 H723 上任务和中断之间的短时数据交换。
class IrqGuard {
public:
    IrqGuard() : mask_(__get_PRIMASK()) { __disable_irq(); }
    ~IrqGuard() { __set_PRIMASK(mask_); }
    IrqGuard(const IrqGuard&) = delete;
    IrqGuard& operator=(const IrqGuard&) = delete;
private:
    uint32_t mask_;
};

} // 命名空间 motor::detail
