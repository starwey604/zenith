#ifndef INC_4PI_BUZZER_HPP
#define INC_4PI_BUZZER_HPP

#include <cstdint>
#include <main.h>

class Buzzer
{
public:
    /**
     * @brief 使用 HAL 定时器句柄和 PWM 通道初始化蜂鸣器
     * @param tim_handle 指向 TIM_HandleTypeDef 的指针
     * @param tim_channel PWM 通道，例如 TIM_CHANNEL_1
     */
    Buzzer(TIM_HandleTypeDef* tim_handle, uint32_t tim_channel);

    /**
     * @brief 析构函数
     */
    ~Buzzer();

    /**
     * @brief 按指定音级和时长启动蜂鸣器
     * @param tone 音级（1～7）
     * @param duration 持续时间，单位为毫秒
     */
    void start(uint8_t tone, uint32_t duration);
    void startMusicHz(uint32_t hz, uint32_t duration_ms);

    /**
     * @brief 立即停止蜂鸣器
     */
    void stop();

    /**
     * @brief 按音级设置蜂鸣器频率
     * @param tone 音级（1～7），数值越大频率越高
     */
    void setTone(uint8_t tone);

    /**
     * @brief 查询蜂鸣器当前状态
     * @return 蜂鸣器运行时返回 true，否则返回 false
     */
    bool isRunning() const;

    /**
     * @brief 更新蜂鸣器状态，在定时器中断或主循环中调用
     * @param elapsed_ms 距上次调用经过的毫秒数
     */
    void update(uint32_t elapsed_ms);

private:
    TIM_HandleTypeDef* m_handle;
    uint32_t m_tim_channel;
    uint32_t m_remaining_time;
    bool m_is_running;
    uint8_t m_current_tone;
    uint32_t m_tim_clock;

    // 各音级的预设频率（Hz）
    static constexpr uint32_t TONE_FREQUENCIES[8] = {
        0, // 音级 0 表示静音
        262, // 音级 1 对应 C4
        294, // 音级 2 对应 D4
        330, // 音级 3 对应 E4
        349, // 音级 4 对应 F4
        392, // 音级 5 对应 G4
        440, // 音级 6 对应 A4
        494 // 音级 7 对应 B4
    };

    /**
     * @brief 设置定时器的 PWM 频率
     * @param frequency 目标频率，单位为 Hz
     */
    void setPwmFrequency(uint32_t frequency, uint32_t clock_hz) const;
};

#endif //INC_4PI_BUZZER_HPP
