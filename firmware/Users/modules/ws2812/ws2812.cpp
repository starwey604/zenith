#include "ws2812.hpp"
#include "spi.h"
#include <cstring>

#include "cmsis_os2.h"

// -----------------------------------------------------------------------------
// SPI6 时钟约为 6 MHz 时的 WS2812B 时序
// -----------------------------------------------------------------------------
// 每 8 个 SPI 位（1 字节）编码 1 个 WS2812 数据位，耗时约 1.3 μs
//
// 沿用已在本板验证可点亮灯珠的 Zephyr 配置
//   帧格式 frame-format = TI
//   逻辑 1 的编码 spi-one-frame = 0x70
//   逻辑 0 的编码 spi-zero-frame = 0x40
// 复位时发送 0x00，保持低电平超过 50 μs
// -----------------------------------------------------------------------------
static constexpr uint8_t WS2812_LOGIC_1  = 0x70;
static constexpr uint8_t WS2812_LOGIC_0  = 0x40;
static constexpr uint8_t WS2812_RST_BYTE = 0x00;

static constexpr uint32_t WS2812_LED_COUNT      = 1;
static constexpr uint32_t WS2812_BYTES_PER_LED  = 24; // 每颗灯珠使用 24 个 WS2812 数据位
static constexpr uint32_t WS2812_RESET_PULSE_MS = 1;
static constexpr uint32_t WS2812_DATA_BUF_SIZE  = WS2812_BYTES_PER_LED * WS2812_LED_COUNT;

// H7 的 BDMA 可可靠读取 SRAM4（RAM_D3），避免将 DMA 源放在 DTCM。
static uint8_t ws2812_tx_buf[WS2812_DATA_BUF_SIZE] __attribute__((section(".RAM_D3")));

// 当前颜色
static uint8_t color_r = 0;
static uint8_t color_g = 0;
static uint8_t color_b = 0;
static int spi6_ti_mode_ready = 0;
static int ws2812_dma_inflight = 0;

static void ws2812_force_reset_pulse(void)
{
    GPIO_InitTypeDef gpio_init = {0};

    HAL_SPI_DeInit(&hspi6);

    gpio_init.Pin = GPIO_PIN_7;
    gpio_init.Mode = GPIO_MODE_OUTPUT_PP;
    gpio_init.Pull = GPIO_NOPULL;
    gpio_init.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOA, &gpio_init);
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_7, GPIO_PIN_RESET);

    HAL_Delay(WS2812_RESET_PULSE_MS);

    hspi6.Init.TIMode = SPI_TIMODE_ENABLE;
    (void)HAL_SPI_Init(&hspi6);
}

/**
 * @brief 将 1 个字节编码为 8 个 SPI 字节，高位在前。
 */
static void ws2812_encode_byte(uint8_t val, uint8_t *dst)
{
    for (int i = 7; i >= 0; --i) {
        *dst++ = (val & (1 << i)) ? WS2812_LOGIC_1 : WS2812_LOGIC_0;
    }
}

// static void ws2812_clean_dcache(void)
// {
// #if (__DCACHE_PRESENT == 1U)
//     const auto addr = reinterpret_cast<uintptr_t>(ws2812_tx_buf);
//     const uintptr_t aligned_addr = addr & ~static_cast<uintptr_t>(31U);
//     size_t size = WS2812_DATA_BUF_SIZE + (addr - aligned_addr);
//     size = (size + 31U) & ~static_cast<size_t>(31U);
//     SCB_CleanDCache_by_Addr(reinterpret_cast<uint32_t*>(aligned_addr), static_cast<int32_t>(size));
// #endif
// }

void ws2812_init(void)
{
    if (!spi6_ti_mode_ready) {
        hspi6.Init.TIMode = SPI_TIMODE_ENABLE;
        if (HAL_SPI_Init(&hspi6) == HAL_OK) {
            spi6_ti_mode_ready = 1;
        }
    }

    std::memset(ws2812_tx_buf, WS2812_RST_BYTE, WS2812_DATA_BUF_SIZE);
    color_r = 0;
    color_g = 0;
    color_b = 0;
}

void ws2812_set_color(uint8_t r, uint8_t g, uint8_t b)
{
    color_r = r;
    color_g = g;
    color_b = b;
}

int ws2812_update(void)
{
    if (!spi6_ti_mode_ready) {
        return 0;
    }
    if (ws2812_dma_inflight || HAL_SPI_GetState(&hspi6) != HAL_SPI_STATE_READY) {
        return 0;
    }

    uint8_t *p = ws2812_tx_buf;

    // WS2812B 数据顺序为 GRB（先发绿色，再红色，最后蓝色）
    ws2812_encode_byte(color_g, p); p += 8;
    ws2812_encode_byte(color_r, p); p += 8;
    ws2812_encode_byte(color_b, p); p += 8;

    // ws2812_clean_dcache();

    HAL_StatusTypeDef status = HAL_SPI_Transmit_DMA(&hspi6, ws2812_tx_buf, WS2812_DATA_BUF_SIZE);
    if (status != HAL_OK) {
        return 0;
    }
    ws2812_dma_inflight = 1;
    return 1;
}

void ws2812_wait_ready(void)
{
    while (HAL_SPI_GetState(&hspi6) != HAL_SPI_STATE_READY) {
        osDelay(1);
    }
    if (ws2812_dma_inflight) {
        ws2812_dma_inflight = 0;
        ws2812_force_reset_pulse();
    }
}

int ws2812_is_busy(void)
{
    return (HAL_SPI_GetState(&hspi6) != HAL_SPI_STATE_READY) ? 1 : 0;
}

