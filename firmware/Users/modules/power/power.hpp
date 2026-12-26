#pragma once

// DM-MC02 的 PMOS 输出有电流限制，每路 24 V 限 5 A，5 V 限 2 A。
// 严禁通过这些输出为底盘或机械臂提供主电源。固件不会自动开启这些输出，
// init() 完成 GPIO 配置后仍保持所有输出关闭。
namespace power {

void init();
void set24v1(bool enable);
void set24v2(bool enable);
void set5v(bool enable);
void disableAll();

// 返回使能引脚的输出锁存状态，不能据此判断电源轨的实际电压。
[[nodiscard]] bool is24v1Enabled();
[[nodiscard]] bool is24v2Enabled();
[[nodiscard]] bool is5vEnabled();

} // 命名空间 power
