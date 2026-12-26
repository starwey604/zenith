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

// 所有通过 USART1 发送 UI 数据的任务共用一个非阻塞 DMA 发送槽。
// 载荷以 6 字节的交互头开始，提交时填入各项 ID。
bool sendFrame(const std::uint8_t* payload, std::uint16_t length);
void serviceTx();
[[nodiscard]] SendStats stats();


/// 通过 USART1 DMA 发送一帧自定义 UI 文本。DMA 忙时返回 false。
bool drawText(std::uint8_t layer, std::uint8_t color, const char* name3,
              std::uint16_t x, std::uint16_t y, std::uint8_t font_size,
              const char* text);

bool deleteLayer(std::uint8_t layer);

} // 命名空间 referee_ui
