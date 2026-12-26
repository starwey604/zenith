#pragma once
#include <cstdint>

struct Registers { unsigned TXBRP{}, PSR{}, CCCR{}; };
inline Registers regs;
inline struct Can { Registers* Instance; unsigned State; } hfdcan3{&regs, 1};
inline constexpr unsigned HAL_FDCAN_STATE_BUSY = 1, FDCAN_PSR_BO = 128, FDCAN_CCCR_INIT = 1;
inline std::uint32_t now_ms = 2000;
inline auto HAL_GetTick() { return now_ms; }
inline void HAL_FDCAN_AbortTxRequest(Can* bus, unsigned mask) { bus->Instance->TXBRP &= ~mask; }
#define CLEAR_BIT(reg, bits) ((reg) &= ~(bits))
