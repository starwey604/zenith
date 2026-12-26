#ifndef ZENITH_chassis_cmd_HPP
#define ZENITH_chassis_cmd_HPP

#include <cstdint>
#include <array>

#include "chassis_def.hpp"

// 底盘电机总线的控制接口。
//
// 底盘任务独占四个 M3508 对象，
// 每个控制周期（2 ms）都会更新各轮电流指令。
// Shell 直接写入的指令会在一个周期内被覆盖。
// 因此本模块只保存控制请求，由底盘任务每周期检查一次，
// 有有效请求时用它替代默认的零输出。
//
// 限时速度请求到期自动失效。电流请求可以持续生效，
// 直到调用 release() 或 emergencyStop()。
namespace chassis_cmd
{
    // 调用方可请求的最长保持时间，单位为毫秒。
    constexpr std::uint32_t kMaxHoldMs = 5000;

    enum class Mode : std::uint8_t
    {
        off = 0,
        current_a = 1,   // value 为 C620 电流（A），驱动将其限制在 ±20 A
        speed_rad_s = 2, // value 为输出轴角速度（rad/s），已计入减速比
        twist = 4,       // values[0..2] 依次为车体坐标系下的 vx、vy（m/s）和 wz（rad/s）
        // 登岛用：让单电机相对转一个角度。value 是要转的弧度（正=正方向），
        // 由 chassis_task 里的位置环驱动 ESC1，转到位后自动停。
        wall_flip = 5,
    };

    struct Request
    {
        Mode mode{Mode::off};
        std::uint8_t wheel{0};  // 主轮索引（0～3），用于显示和日志
        std::uint8_t mask{0};   // 每一位对应一个车轮，未选中的车轮卸力
        float value{0.0f};      // 主轮目标值
        std::array<float, 4> values{}; // 各轮目标值，选中多个车轮时使用
        std::uint32_t expire_ms{0};
        bool continuous{false};

        [[nodiscard]] bool drives(const std::uint8_t index) const
        {
            return (mask & (1U << index)) != 0;
        }
    };

    // 启用新请求并覆盖旧请求，hold_ms 上限为 kMaxHoldMs。
    // 底盘任务在下一周期重置目标车轮的驱动状态。
    void arm(std::uint8_t wheel, float value, Mode mode, std::uint32_t hold_ms);
    // 保持电流请求，直到调用 release()、收到新请求或触发急停。
    void armContinuousCurrent(std::uint8_t wheel, float current_a);
    // 保持速度请求，直到调用 release() 或 emergencyStop()。
    void armContinuousSpeed(std::uint8_t wheel, float speed_rad_s);

    // 同时保持四轮的速度目标，可用于底盘前进等指令，
    // 也可直接使用麦克纳姆轮逆运动学的计算结果。
    void armContinuousAllSpeed(const std::array<float, 4>& speed_rad_s);

    // 车体速度以向前为 vx 正方向、向左为 vy 正方向（m/s），逆时针为 wz 正方向
    // （rad/s）。底盘任务通过麦克纳姆轮逆运动学换算各轮速度。
    void armContinuousTwist(float vx, float vy, float wz);

    // 底盘任务指定驱动使用的控制环路。
    // 0 表示仅速度环，2 表示速度环串联电流环。
    void setLoopMode(std::uint8_t mode);
    [[nodiscard]] bool takeLoopMode(std::uint8_t& mode);
    [[nodiscard]] std::uint8_t loopMode();
    [[nodiscard]] const char* loopModeName();

    // 立即撤销当前请求，底盘任务在下一周期停止驱动。
    // 可在任意任务上下文中安全调用。
    void release();

    // 急停会锁存。锁存期间底盘任务忽略启动流程和所有控制请求，
    // 四轮保持禁用。只有显式调用 clearEmergencyStop()
    // 或复位控制板才能重新允许驱动。
    void emergencyStop();
    void clearEmergencyStop();
    [[nodiscard]] bool isEmergencyStopped();

    // 台架模式：打开后 chassis_remote::step() 直接让路，让 bench 命令
    // （motor / motor_vel / motor_stop）在遥控在线时也能生效。
    // 用于 SC5 堵转/空转电流扫描等台架实验。默认关闭。
    void setBenchOverride(bool on);
    [[nodiscard]] bool benchOverride();

    // SC6：DATA[2] 跟随裁判上限（只降不升，min(裁判, 本队硬上限)）。
    // 默认打开。关闭后 DATA[2] 完全由 cap_set 手动控制。
    void setRefLimitEnabled(bool on);
    [[nodiscard]] bool refLimitEnabled();

    // SC6 压测：模拟裁判上限（0 = 关闭）。非 0 时 DATA[2] 守卫改用该值。
    void setRefSimW(std::uint16_t watts);
    [[nodiscard]] std::uint16_t refSimW();

    // 运行时速度环 PID 增益，由底盘任务写入驱动。
    // wheel 为 0～3 时选择单个电调，kAllWheels 表示整组。
    constexpr std::uint8_t kAllWheels = 0xFF;

    // 增益所属的控制环，名称与 Shell 命令一致。
    enum class Loop : std::uint8_t
    {
        speed = 0,
        current = 2,
    };

    struct Gains
    {
        Loop loop{Loop::speed};
        std::uint8_t wheel{kAllWheels};
        float kp{0.0f};
        float ki{0.0f};
        float kd{0.0f};
    };

    void setGains(Loop loop, std::uint8_t wheel, float kp, float ki, float kd);

    // 每次修改后仅返回一次 true，底盘任务应用参数并清除待处理标志。
    [[nodiscard]] bool takeGains(Gains& out);
    // 传递给驱动的速度环限幅参数。
    struct Limits
    {
        std::uint8_t wheel{kAllWheels};
        float integral_limit{5.0f};
        float max_output{10.0f};
    };

    void setLimits(std::uint8_t wheel, float integral_limit, float max_output);
    [[nodiscard]] bool takeLimits(Limits& out);

    // 读取底盘任务当前应执行的请求。空闲时返回 Mode::off，
    // 请求过期时将其清除。
    // ---------------------------------------------------------- Yaw 航向补偿
    // 与增益类似：Shell 先写参数再置 pending，底盘任务下一个周期取走。
    struct YawTuning
    {
        bool enable{false};
        float kp{2.0f};
        float kd{0.05f};
        float max_comp_rad_s{1.5f};
        float cmd_deadband_rad_s{0.15f};
    };

    void setYaw(const YawTuning& tuning);
    // 每次修改后仅返回一次 true，供任务应用并记录变更。
    [[nodiscard]] bool takeYaw(YawTuning& tuning);

    // 单轮角度保持开关（B 方案）：外壳命令 wheelhold on|off 写，底盘任务读。
    void setWheelHold(bool on);
    [[nodiscard]] bool wheelHold();

    // 位置保持开关（poshold on|off）
    void setPosHold(bool on);
    [[nodiscard]] bool posHold();

    // 报警声总开关（buzzer on|off，默认 ON）。只静音蜂鸣，保护动作不受影响。
    void setAlarmSound(bool on);
    [[nodiscard]] bool alarmSound();

    // 蜂鸣来源诊断：哪个模块最后一次往蜂鸣队列塞了命令、一共塞了多少次。
    // 1 = fault 2 = supercap 3 = melody(遥控) 4 = shell
    void noteAlarmSource(std::uint8_t source);
    [[nodiscard]] std::uint8_t lastAlarmSource();
    [[nodiscard]] std::uint32_t alarmPushCount();
    [[nodiscard]] const char* alarmSourceName(std::uint8_t source);

    // 航向补偿是否跟随档位（默认 ON：只有 S 档自动开）。关掉后由 yaw_switch 决定
    void setYawFollow(bool on);
    [[nodiscard]] bool yawFollow();

    // ------------------------------------------------- 小陀螺波形
    // 超电无法辅助供电时，融合波形回退到不反转的偏置波形。
    enum class SpinWave : std::uint8_t
    {
        constant = 0,
        sine     = 1,
        bias     = 2,
        fusion   = 3,
    };

    struct SpinTuning
    {
        SpinWave wave{static_cast<SpinWave>(chassis_def::kSpinWaveDefault)};
        float rate_rad_s{chassis_def::kSpinRateRadS};   // 恒速值 / bias 的直流分量
        float amp_rad_s{chassis_def::kSpinSineAmpRadS};
        float freq_hz{chassis_def::kSpinSineFreqHz};
        float fusion_scale{chassis_def::kSpinFusionScale};
        float fusion_amp_rad_s{chassis_def::kSpinFusionAmpRadS};

        [[nodiscard]] constexpr SpinTuning effective(bool protection_gear) const
        {
            auto result = *this;
            if (wave == SpinWave::fusion)
            {
                if (protection_gear) result.wave = SpinWave::bias;
                else result.amp_rad_s = fusion_amp_rad_s;
            }
            return result;
        }
    };

    void setSpin(const SpinTuning& tuning);
    // 每次修改后仅返回一次 true，底盘任务应用参数并清除待处理标志。
    [[nodiscard]] bool takeSpin(SpinTuning& tuning);
    [[nodiscard]] SpinTuning spin();
    [[nodiscard]] YawTuning yaw();
    [[nodiscard]] bool yawEnabled();
    [[nodiscard]] Request poll();

    // 已启用且尚未过期的请求存在时返回 true。
    [[nodiscard]] bool active();
}

#endif //ZENITH_chassis_cmd_HPP
