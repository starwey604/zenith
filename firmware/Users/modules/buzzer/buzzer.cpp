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
    // Start PWM on the configured channel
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
    // TIM12 on this board runs at HCLK (APB1 divider 2). Keep legacy alarm tuning.
    setPwmFrequency(hz, HAL_RCC_GetHCLKFreq());
}

void Buzzer::stop()
{
    m_remaining_time = 0;
    m_is_running = false;
    m_current_tone = 0;

    // Set PWM duty cycle to 0 (stop sound)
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
    // Calculate prescaler and period for desired frequency
    // PWM Frequency = tim_clock / ((Prescaler + 1) * (Period + 1))
    uint32_t prescaler = 0;
    uint32_t period = clock_hz / frequency;

    // Adjust prescaler if period is too large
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

    // Update timer configuration
    m_handle->Init.Prescaler = prescaler;
    m_handle->Init.Period = period - 1;
    HAL_TIM_PWM_Init(m_handle);

    // Set duty cycle to 50%
    const uint32_t pulse = period / 2;
    __HAL_TIM_SET_COMPARE(m_handle, m_tim_channel, pulse);

    // Restart PWM
    HAL_TIM_PWM_Start(m_handle, m_tim_channel);
}
