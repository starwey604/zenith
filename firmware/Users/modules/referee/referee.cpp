#include "referee.hpp"

#include "logging.h"
#include "state.hpp"
#include "usart.h"

#include <RPL/Utils/Def.hpp>
#include <RPL/Packets/RoboMaster/PowerHeatData.hpp>
#include <RPL/Packets/RoboMaster/RobotStatus.hpp>

#include <atomic>
#include <cstring>

extern "C" {
extern UART_HandleTypeDef huart1;
}

namespace referee
{
    namespace
    {
        // Non-cacheable DMA RAM, configured in MPU_Config().
        constexpr std::uint16_t kRxSize = 256;
        alignas(32) std::uint8_t g_rx[kRxSize] __attribute__((section(".RAM_D2")));

        // 单生产者（USART1 空闲中断）/ 单消费者（poll）环形缓冲。
        // The two RX interrupts have the same priority and share one cursor.
        constexpr std::uint16_t kRingSize = 512;
        alignas(32) std::uint8_t g_ring[kRingSize] __attribute__((section(".RAM_D2")));
        std::atomic<std::uint16_t> g_head{0};   // 中断写
        std::atomic<std::uint16_t> g_tail{0};   // poll 读

        std::atomic<std::uint32_t> g_rx_bytes{0};
        std::atomic<std::uint32_t> g_rx_bursts{0};
        std::atomic<std::uint32_t> g_ring_overflow{0};
        std::atomic<std::uint32_t> g_push_errors{0};
        std::atomic<std::uint16_t> g_cursor{0};
        std::atomic<bool>          g_started{false};

        // One 10 ms poll receives at most 116 new bytes at 115200 baud.
        // Bound the work even under continuous input or corrupt headers.
        constexpr std::size_t kPollBudget = 256;
        constexpr std::size_t kMaxFrame = 128;
        constexpr std::size_t kOverhead = RPL::FRAME_HEADER_SIZE + RPL::FRAME_TAIL_SIZE;
        constexpr std::size_t kStatus2027 = 17;
        constexpr std::uint32_t kFreshMs = 1000;
        static_assert(kMaxFrame <= kPollBudget && kMaxFrame < kRingSize);
        static_assert(sizeof(RobotStatus) == 13 && sizeof(PowerHeatData) == 14);

        // Latest valid frames.
        std::atomic<std::uint32_t> g_rs_frames{0};
        std::atomic<std::uint32_t> g_ph_frames{0};
        std::atomic<std::uint32_t> g_rs_last_ms{0};
        std::atomic<std::uint32_t> g_ph_last_ms{0};

        struct Snapshot
        {
            std::uint8_t  robot_id{};
            std::uint8_t  robot_level{};
            std::uint16_t current_hp{};
            std::uint16_t maximum_hp{};
            std::uint16_t chassis_power_limit_w{};
            std::uint8_t  chassis_output_on{};
            bool legacy_status{};
            bool legacy_telemetry{};
            float         chassis_voltage_v{};
            float         chassis_current_a{};
            float         chassis_power_w{};
            std::uint16_t buffer_energy_j{};
        };
        Snapshot g_snap{};

        void pushBytes(const std::uint8_t* data, std::uint16_t size)
        {
            std::uint16_t head = g_head.load(std::memory_order_relaxed);
            for (std::uint16_t i = 0; i < size; ++i)
            {
                const std::uint16_t next = static_cast<std::uint16_t>((head + 1U) % kRingSize);
                if (next == g_tail.load(std::memory_order_acquire))
                {
                    g_ring_overflow.fetch_add(1U, std::memory_order_relaxed);
                    break;
                }
                g_ring[head] = data[i];
                head = next;
            }
            g_head.store(head, std::memory_order_release);
        }

        bool restartRx()
        {
            if (!huart1.hdmarx || huart1.RxState != HAL_UART_STATE_READY ||
                huart1.hdmarx->State != HAL_DMA_STATE_READY)
                return false;

            // Drop any partial frame across a DMA restart.
            g_tail.store(g_head.load(std::memory_order_acquire), std::memory_order_release);
            g_cursor.store(0, std::memory_order_relaxed);
            return HAL_UARTEx_ReceiveToIdle_DMA(&huart1, g_rx, kRxSize) == HAL_OK;
        }

        std::uint16_t read16(const std::uint8_t* p)
        {
            return static_cast<std::uint16_t>(p[0] | (p[1] << 8U));
        }

        void acceptFrame(const std::uint8_t* frame, std::size_t length)
        {
            const auto cmd = read16(frame + 5);
            const auto* p = frame + RPL::FRAME_HEADER_SIZE;
            if (cmd == RPL::Meta::PacketTraits<RobotStatus>::cmd &&
                (length == sizeof(RobotStatus) || length == kStatus2027))
            {
                // The 2027 status adds four bytes before the final output flags.
                g_snap.legacy_status = length == sizeof(RobotStatus);
                if (!g_snap.legacy_status)
                    g_snap.legacy_telemetry = false;
                g_snap.robot_id = p[0];
                g_snap.robot_level = p[1];
                g_snap.current_hp = read16(p + 2);
                g_snap.maximum_hp = read16(p + 4);
                g_snap.chassis_power_limit_w = read16(p + 10);
                g_snap.chassis_output_on = (p[length - 1] >> 1U) & 1U;
                g_rs_frames.fetch_add(1U, std::memory_order_relaxed);
                g_rs_last_ms.store(HAL_GetTick(), std::memory_order_relaxed);
            }
            else if (cmd == RPL::Meta::PacketTraits<PowerHeatData>::cmd &&
                     length == sizeof(PowerHeatData))
            {
                // Keep legacy telemetry for older senders. The 2027 prefix is reserved.
                g_snap.legacy_telemetry = g_snap.legacy_status &&
                    HAL_GetTick() - g_rs_last_ms.load(std::memory_order_relaxed) < kFreshMs;
                if (g_snap.legacy_telemetry)
                {
                    g_snap.chassis_voltage_v = read16(p) * 0.001f;
                    g_snap.chassis_current_a = read16(p + 2) * 0.001f;
                    std::memcpy(&g_snap.chassis_power_w, p + 4, sizeof(float));
                }
                g_snap.buffer_energy_j = read16(p + 8);
                g_ph_frames.fetch_add(1U, std::memory_order_relaxed);
                g_ph_last_ms.store(HAL_GetTick(), std::memory_order_relaxed);
            }
        }

        void parsePending()
        {
            // Parse a bounded snapshot of the SPSC ring. Incomplete frames stay
            // in the ring. No second bip-buffer or allocating error path.
            static std::uint8_t frame[kMaxFrame];
            auto tail = g_tail.load(std::memory_order_relaxed);
            const auto head = g_head.load(std::memory_order_acquire);
            // Never splice bytes from opposite sides of a known overrun.
            static std::uint32_t last_overflow{};
            const auto overflow = g_ring_overflow.load(std::memory_order_acquire);
            if (last_overflow != overflow)
            {
                last_overflow = overflow;
                g_tail.store(head, std::memory_order_release);
                return;
            }
            std::size_t left = (head + kRingSize - tail) % kRingSize;
            std::size_t budget = kPollBudget;
            while (left && budget)
            {
                std::size_t consume = 1;
                if (g_ring[tail] == RPL::FRAME_START_BYTE)
                {
                    if (left < RPL::FRAME_HEADER_SIZE) break;
                    for (std::size_t i = 0; i < RPL::FRAME_HEADER_SIZE; ++i)
                        frame[i] = g_ring[(tail + i) % kRingSize];
                    const auto length = read16(frame + 1);
                    const auto total = kOverhead + length;
                    if (total <= kMaxFrame && RPL::ProtocolCRC8::calc(frame, 4) == frame[4])
                    {
                        if (left < total || budget < total) break;
                        for (std::size_t i = RPL::FRAME_HEADER_SIZE; i < total; ++i)
                            frame[i] = g_ring[(tail + i) % kRingSize];
                        if (RPL::ProtocolCRC16::calc(frame, total - 2) == read16(frame + total - 2))
                        {
                            acceptFrame(frame, length);
                            consume = total;
                        }
                        else
                            budget -= total - 1;
                    }
                    if (consume == 1)
                        g_push_errors.fetch_add(1U, std::memory_order_relaxed);
                }
                budget -= consume;
                left -= consume;
                tail = static_cast<std::uint16_t>((tail + consume) % kRingSize);
            }
            g_tail.store(tail, std::memory_order_release);
        }
    } // namespace

    bool init()
    {
        if (g_started.exchange(true, std::memory_order_relaxed))
            return true;
        const bool ok = restartRx();
        if (ok) log_inf("[referee] USART1 listening @115200 (PM02 User port)");
        return ok;
    }

    void onBurst(std::uint16_t size)
    {
        if (!huart1.hdmarx || size > kRxSize) return;
        // HT, TC and IDLE may overlap or arrive out of order. Use the live
        // DMA position, not the event's potentially stale absolute offset.
        const auto remaining = __HAL_DMA_GET_COUNTER(huart1.hdmarx);
        if (remaining > kRxSize) return;
        const auto end = static_cast<std::uint16_t>((kRxSize - remaining) % kRxSize);
        const auto start = g_cursor.exchange(end, std::memory_order_relaxed);
        if (start == end) return;
        if (end < start)
        {
            pushBytes(g_rx + start, kRxSize - start);
            if (end) pushBytes(g_rx, end);
        }
        else
            pushBytes(g_rx + start, end - start);
        g_rx_bytes.fetch_add((end + kRxSize - start) % kRxSize, std::memory_order_relaxed);
        g_rx_bursts.fetch_add(1U, std::memory_order_relaxed);
    }

    void poll()
    {
        if (!g_started.load(std::memory_order_relaxed)) return;
        // Circular DMA remains armed across IDLE/HT/TC. Only rearm after a stop.
        if (huart1.RxState == HAL_UART_STATE_READY && huart1.hdmarx)
        {
            if (huart1.hdmarx->State == HAL_DMA_STATE_BUSY &&
                (huart1.Instance->CR3 & USART_CR3_DMAR))
                (void)HAL_UART_AbortReceive_IT(&huart1);
            else if (huart1.hdmarx->State == HAL_DMA_STATE_READY && !restartRx())
                g_push_errors.fetch_add(1U, std::memory_order_relaxed);
        }
        parsePending();

        // Refresh ages even if no frame arrived this cycle.
        const std::uint32_t now = HAL_GetTick();
        const std::uint32_t rs_last = g_rs_last_ms.load(std::memory_order_relaxed);
        const std::uint32_t ph_last = g_ph_last_ms.load(std::memory_order_relaxed);

        RefereeState st{};
        st.online                = g_rs_frames.load(std::memory_order_relaxed) != 0U &&
                                   (now - rs_last) < kFreshMs;
        st.robot_id              = g_snap.robot_id;
        st.robot_level           = g_snap.robot_level;
        st.current_hp            = g_snap.current_hp;
        st.maximum_hp            = g_snap.maximum_hp;
        st.chassis_power_limit_w = g_snap.chassis_power_limit_w;
        st.chassis_output_on     = g_snap.chassis_output_on;
        st.legacy_telemetry      = g_snap.legacy_telemetry && st.online && now - ph_last < kFreshMs;
        if (st.legacy_telemetry)
        {
            st.chassis_voltage_v = g_snap.chassis_voltage_v;
            st.chassis_current_a = g_snap.chassis_current_a;
            st.chassis_power_w   = g_snap.chassis_power_w;
        }
        st.buffer_energy_j       = g_snap.buffer_energy_j;
        st.rx_bytes              = g_rx_bytes.load(std::memory_order_relaxed);
        st.rx_bursts             = g_rx_bursts.load(std::memory_order_relaxed);
        st.robot_status_frames   = g_rs_frames.load(std::memory_order_relaxed);
        st.power_heat_frames     = g_ph_frames.load(std::memory_order_relaxed);
        st.ring_overflow         = g_ring_overflow.load(std::memory_order_relaxed);
        st.push_errors           = g_push_errors.load(std::memory_order_relaxed);
        st.robot_status_age_ms   = st.robot_status_frames ? (now - rs_last) : 0U;
        st.power_heat_age_ms     = st.power_heat_frames ? (now - ph_last) : 0U;
        state::write(st);
    }
} // namespace referee

// USART1 的 DMA 空闲事件回调（HAL 里是 weak，这里覆盖）
extern "C" void HAL_UARTEx_RxEventCallback(UART_HandleTypeDef* huart, std::uint16_t Size)
{
    if (huart->Instance != USART1)
        return;
    referee::onBurst(Size);
}
