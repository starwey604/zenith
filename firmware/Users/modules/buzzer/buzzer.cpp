#include "buzzer.hpp"

#include <cassert>

Buzzer::Buzzer(TIM_HandleTypeDef* tim_handle, const uint32_t tim_channel)
    : m_handle(tim_handle),
      m_tim_channel(tim_channel),
      m_remaining_time(0),
      m_is_running(false),
      m_current_tone(0)
{
    assert(tim_handle != nullptr);
    // 先清除定时器预设的非零脉宽，避免静音启动时持续发声。
    stop();
    HAL_TIM_PWM_Start(m_handle, m_tim_channel);
    if (m_handle->Instance == TIM12 || m_handle->Instance == TIM13 || m_handle->Instance == TIM14)
    {
        m_tim_clock = HAL_RCC_GetPCLK1Freq();
    }
    else
    {
        m_tim_clock = HAL_RCC_GetPCLK2Freq();
    }
}

Buzzer::~Buzzer()
{
    stop();
    HAL_TIM_PWM_Stop(m_handle, m_tim_channel);
}

void Buzzer::start(const uint8_t tone, const uint32_t duration)
{
    m_current_tone = tone;
    m_remaining_time = duration;
    m_is_running = true;

    setPwmFrequency(TONE_FREQUENCIES[tone], m_tim_clock);
}

void Buzzer::startMusicHz(uint32_t hz, uint32_t duration_ms)
{
    if (!hz || !duration_ms) { stop(); return; }
    m_current_tone = 0;
    m_remaining_time = duration_ms;
    m_is_running = true;
    // 本板 APB1 二分频，TIM12 时钟等于 HCLK。保持原有报警音调。
    setPwmFrequency(hz, HAL_RCC_GetHCLKFreq());
}

void Buzzer::stop()
{
    m_remaining_time = 0;
    m_is_running = false;
    m_current_tone = 0;

    // 将 PWM 占空比设为 0，停止发声
    __HAL_TIM_SET_COMPARE(m_handle, m_tim_channel, 0);
}

void Buzzer::setTone(const uint8_t tone)
{
    m_current_tone = tone;
    if (m_is_running)
    {
        setPwmFrequency(TONE_FREQUENCIES[tone], m_tim_clock);
    }
}

bool Buzzer::isRunning() const
{
    return m_is_running;
}

void Buzzer::update(uint32_t elapsed_ms)
{
    if (!m_is_running)
    {
        return;
    }

    if (elapsed_ms >= m_remaining_time)
    {
        stop();
    }
    else
    {
        m_remaining_time -= elapsed_ms;
    }
}

void Buzzer::setPwmFrequency(const uint32_t frequency, const uint32_t clock_hz) const
{
    // 根据目标频率计算预分频值和周期值
    // PWM 频率 = 定时器时钟频率 / ((预分频值 + 1) × (周期值 + 1))
    uint32_t prescaler = 0;
    uint32_t period = clock_hz / frequency;

    // 周期值过大时调整预分频值
    while (period > 65535 && prescaler < 65535)
    {
        prescaler++;
        period = (clock_hz / (prescaler + 1)) / frequency;
    }

    if (period > 65535)
    {
        period = 65535;
    }

    if (period == 0)
    {
        period = 1;
    }

    // 更新定时器配置
    m_handle->Init.Prescaler = prescaler;
    m_handle->Init.Period = period - 1;
    HAL_TIM_PWM_Init(m_handle);

    // 将占空比设为 50%
    const uint32_t pulse = period / 2;
    __HAL_TIM_SET_COMPARE(m_handle, m_tim_channel, pulse);

    // 重新启动 PWM
    HAL_TIM_PWM_Start(m_handle, m_tim_channel);
}
