#pragma once

#include <cstdint>

namespace referee_ui {
constexpr std::uint32_t kMinIntervalMs = 50;
constexpr bool isHeavyRobot(std::uint8_t id) { return id == 1 || id == 101; }

struct SendStats {
    std::uint32_t attempts, ok, fail, aborts, last_rc, g_state, rx_state;
    bool dma_tx_linked;
    std::uint32_t completed;
};

// All USART1 UI producers share one non-blocking DMA slot.
// Payload starts with a six-byte interaction header. IDs are filled on submission.
bool sendFrame(const std::uint8_t* payload, std::uint16_t length);
void serviceTx();
[[nodiscard]] SendStats stats();


/// Send one custom UI text frame through USART1 DMA. Returns false if DMA is busy.
bool drawText(std::uint8_t layer, std::uint8_t color, const char* name3,
              std::uint16_t x, std::uint16_t y, std::uint8_t font_size,
              const char* text);

bool deleteLayer(std::uint8_t layer);

} // namespace referee_ui
