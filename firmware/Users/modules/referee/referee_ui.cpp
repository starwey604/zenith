#include "referee_ui.hpp"

#include "usart.h"
#include "state.hpp"
#include <RPL/Utils/Def.hpp>
#include <atomic>

#include <algorithm>
#include <cstring>

namespace referee_ui {
namespace {
constexpr std::uint32_t kTxTimeoutMs = 30;
constexpr std::size_t kMaxPayload = 51;
constexpr std::size_t kHeader = RPL::FRAME_HEADER_SIZE;

// MPU region 4 is non-cacheable. DMA1 cannot read the default DTCM .bss.
alignas(32) std::uint8_t frame[64] __attribute__((section(".RAM_D2")));
static_assert(kHeader + kMaxPayload + RPL::FRAME_TAIL_SIZE <= sizeof(frame));

enum class Phase : std::uint8_t { idle, sending, aborting };
std::atomic<Phase> phase{Phase::idle};
std::atomic_flag owner = ATOMIC_FLAG_INIT;
std::atomic<std::uint32_t> attempts{}, accepted{}, failed{}, aborted{}, completed{};
std::atomic<std::uint32_t> last_rc{0xFF};
std::uint32_t started{};
std::uint8_t sequence{};
bool rate_limited{};

// Serialize task callers without waiting. IRQs only publish completion.
struct TxGuard {
    bool acquired = !owner.test_and_set(std::memory_order_acquire);
    ~TxGuard() { if (acquired) owner.clear(std::memory_order_release); }
};

bool reject(HAL_StatusTypeDef rc) {
    last_rc.store(rc, std::memory_order_relaxed);
    failed.fetch_add(1, std::memory_order_relaxed);
    return false;
}

void put32(std::uint8_t* out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) out[i] = static_cast<std::uint8_t>(value >> (8 * i));
}
}

void serviceTx() {
    TxGuard guard;
    if (!guard.acquired) return;
    const auto elapsed = HAL_GetTick() - started;
    if (elapsed >= kMinIntervalMs) rate_limited = false;
    if (elapsed < kTxTimeoutMs) return;
    if (phase.load() == Phase::aborting) {
        started = HAL_GetTick();
        auto* dma = huart1.hdmatx;
        if (!dma) return;
        // Re-pend a missed TX IRQ. Only HAL may release the DMA stream.
        if (dma->State == HAL_DMA_STATE_ABORT && dma->Instance == DMA1_Stream4) {
            HAL_NVIC_SetPendingIRQ(DMA1_Stream4_IRQn);
        } else if (dma->State == HAL_DMA_STATE_READY) {
            if (huart1.gState == HAL_UART_STATE_READY)
                phase.store(Phase::idle, std::memory_order_release);
            else
                (void)HAL_UART_AbortTransmit_IT(&huart1);
        }
        return;
    }
    auto expected = Phase::sending;
    if (!phase.compare_exchange_strong(expected, Phase::aborting)) return;
    started = HAL_GetTick();
    aborted.fetch_add(1, std::memory_order_relaxed);
    last_rc.store(HAL_TIMEOUT, std::memory_order_relaxed);
    // Abort TX only. The RX stream must keep running during recovery.
    if (HAL_UART_AbortTransmit_IT(&huart1) != HAL_OK)
        phase.store(Phase::sending, std::memory_order_release);
}

bool sendFrame(const std::uint8_t* payload, std::uint16_t length) {
    attempts.fetch_add(1, std::memory_order_relaxed);
    if (!payload || length < 6 || length > kMaxPayload || !huart1.hdmatx)
        return reject(HAL_ERROR);
    const auto ref = state::get<RefereeState>();
    if (!ref.online || !isHeavyRobot(ref.robot_id))
        return reject(HAL_ERROR);

    TxGuard guard;
    if (!guard.acquired || phase.load(std::memory_order_acquire) != Phase::idle ||
        huart1.gState != HAL_UART_STATE_READY || huart1.hdmatx->State != HAL_DMA_STATE_READY)
        return reject(HAL_BUSY);
    const auto now = HAL_GetTick();
    if (rate_limited && now - started < kMinIntervalMs) return reject(HAL_BUSY);

    frame[0] = RPL::FRAME_START_BYTE;
    frame[1] = static_cast<std::uint8_t>(length);
    frame[2] = 0;
    frame[3] = sequence++;
    frame[4] = RPL::ProtocolCRC8::calc(frame, 4);
    frame[5] = 0x01;
    frame[6] = 0x03;
    std::memcpy(frame + kHeader, payload, length);
    frame[9] = frame[11] = ref.robot_id;
    frame[10] = 0;
    frame[12] = 1;  // Client ID = robot ID + 0x0100.
    const auto body = kHeader + length;
    const auto crc = RPL::ProtocolCRC16::calc(frame, body);
    frame[body] = static_cast<std::uint8_t>(crc);
    frame[body + 1] = static_cast<std::uint8_t>(crc >> 8);

    phase.store(Phase::sending, std::memory_order_release);
    __DMB();
    const auto rc = HAL_UART_Transmit_DMA(&huart1, frame, static_cast<std::uint16_t>(body + 2));
    if (rc != HAL_OK) {
        phase.store(Phase::idle, std::memory_order_release);
        return reject(rc);
    }
    started = now;
    rate_limited = true;
    accepted.fetch_add(1, std::memory_order_relaxed);
    last_rc.store(HAL_OK, std::memory_order_relaxed);
    return true;
}

extern "C" void HAL_UART_TxCpltCallback(UART_HandleTypeDef* uart) {
    if (uart != &huart1) return;
    auto expected = Phase::sending;
    if (phase.compare_exchange_strong(expected, Phase::idle))
        completed.fetch_add(1, std::memory_order_relaxed);
}

extern "C" void HAL_UART_AbortTransmitCpltCallback(UART_HandleTypeDef* uart) {
    if (uart != &huart1) return;
    auto expected = Phase::aborting;
    phase.compare_exchange_strong(expected, Phase::idle);
}

SendStats stats() {
    return {attempts.load(), accepted.load(), failed.load(), aborted.load(),
            last_rc.load(), huart1.gState, huart1.RxState, huart1.hdmatx != nullptr,
            completed.load()};
}

bool drawText(const std::uint8_t layer, const std::uint8_t color, const char* name3,
              const std::uint16_t x, const std::uint16_t y,
              const std::uint8_t font_size, const char* text) {
    if (!name3 || !text) return false;
    std::uint8_t payload[51]{};
    payload[0] = 0x10; payload[1] = 0x01;
    payload[6] = static_cast<std::uint8_t>(name3[0]);
    payload[7] = static_cast<std::uint8_t>(name3[1]);
    payload[8] = static_cast<std::uint8_t>(name3[2]);
    const auto length = static_cast<std::uint32_t>(
        std::min<std::size_t>(std::strlen(text), 30U));
    const std::uint32_t word0 = 1U | (7U << 3) | ((layer & 0xFU) << 6) |
        ((color & 0xFU) << 10) | ((font_size & 0x1FFU) << 14) |
        ((length & 0x1FFU) << 23);
    const std::uint32_t word1 = 2U | ((static_cast<std::uint32_t>(x) & 0x7FFU) << 10) |
        ((static_cast<std::uint32_t>(y) & 0x7FFU) << 21);
    put32(payload + 9, word0);
    put32(payload + 13, word1);
    std::memcpy(payload + 21, text, length);
    return sendFrame(payload, sizeof(payload));
}

bool deleteLayer(const std::uint8_t layer) {
    std::uint8_t payload[8] = {0x00, 0x01, 0, 0, 0, 0, 1, layer};
    return sendFrame(payload, sizeof(payload));
}
} // namespace referee_ui
