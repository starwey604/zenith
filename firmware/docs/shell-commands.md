# Zenith 重装底盘 Shell 命令手册

## 1. Windows 查找和打开 COM 端口

先断开动力电源，保留控制板供电。Shell 和日志走 **USART10（P15）**，串口适配器 TX 接板端 PE2 RX，RX 接 PE3 TX，双方共地。板载 USB CDC 和裁判系统 USART1 均不提供这个 Shell。

在 Windows PowerShell 中执行以下命令。插拔调试器前后各查一次，新增的 COM 号通常就是目标端口。无线调试器需确认收发端已配对。

```powershell
# 快速列出串口号
[System.IO.Ports.SerialPort]::GetPortNames() | Sort-Object

# 查看在线设备名称和 COM 号
Get-PnpDevice -PresentOnly -Class Ports | Format-Table Status, FriendlyName -AutoSize

# 打开设备管理器，展开“端口（COM 和 LPT）”
devmgmt.msc
```

假设查到 COM21，**换成实际端口**。已安装 Python 和 pySerial 时可直接打开交互终端。

```powershell
py -m serial.tools.list_ports -v
py -m serial.tools.miniterm COM21 115200 --eol CR
```

若提示缺少 serial，可用 `py -m pip install pyserial`，也可直接用已有串口助手。设置 **115200、8 数据位、无校验、1 停止位、无流控、关闭本地回显**，文本发送，行尾 CR。miniterm 按 Ctrl+] 退出并释放端口。

按一次回车，看到 `windshell> ` 后在**串口终端**逐条输入下面的命令，每条等回显结束。此后各节均为板端命令。尖括号内替换为实际值，斜杠分隔的选项只选一个，例如 `ui on`。

```text
info
rc
chassis
island
cap_diag
referee
ui_stat
```

- **找不到 COM** 时检查适配器驱动、USB 数据线和设备管理器。端口被占用时先关闭 VOFA+ 或其他串口终端。
- **有日志但不能输入** 时检查适配器 TX 到 PE2 的接线和回车设置。持续二进制乱码时确认波特率，再以文本发送 `vofa off` 加回车。
- 当前注册表没有 `help` 命令。下表按用途列出全部 69 条命令。参数范围表示 Shell 接受的输入，实车使用还需遵守硬件、机械和功率限制。

## 2. 系统、传感器与通信

| 命令 | 用途与注意事项 |
|---|---|
| `info` | 查询系统运行信息及 VOFA 模式、发送统计。 |
| `imu` | 查看惯导测量数据。 |
| `imu_cal` | 请求重新标定陀螺仪零偏，标定期间车体必须静止。 |
| `rc` | 检查 VT03/VT13 遥控链路及输入状态。 |
| `can_diag` | 查询 CAN 诊断计数，用于定位收发异常。 |
| `can_rate` | **先清零统计**再采样约 1 秒。要保留累计值，先执行 `can_diag`。 |
| `power_status` | 查询板载可控电源使能状态，不控制超电。 |
| `chassis` | 查看四轮反馈、控制周期与故障。单轮 hz 与主循环 loop 分开看，目标均为 500 Hz。 |
| `selftest` | 检查底盘几何与运动学正逆解，不能验证实际轮序或接线。 |
| `island` | 只读查询达妙登岛电机。P0/P1 未配置 Master ID 时预期为 TX disabled、online=0x0、master=unset，不发运动指令。 |

## 3. 裁判系统、UI 与 VOFA+

| 命令 | 用途与注意事项 |
|---|---|
| `referee` | 查看裁判链路在线状态、接收字节和解析计数。 |
| `ui on/off/test` | 开启、关闭或进入测试显示。正常开机默认开启，无需手动启动。 |
| `ui_stat` | 查看 UI 使能、采样频率、发送尝试、失败、完成和栈余量。 |
| `vofa on/power/off` | on 输出 23 通道，power 输出 8 通道功率数据，off 停止二进制流。 |

**UI 不显示**时，先查 `referee`，再间隔数秒执行两次 `ui_stat`。观察接收计数、发送尝试和 tx_done 是否增长。sample_hz 是状态采样频率，500 Hz 不代表每秒发 500 帧。发送完成也不能证明选手端已显示。

**采集功率**时，在终端输入 `vofa power` 后释放串口，再用 VOFA+ 打开同一 COM，选择 JustFloat。结束时关闭 VOFA+ 串口，重新打开终端，发送 `vofa off`。Shell 和 VOFA 共用 USART10。

## 4. 超电、功率限制与裁判上限

排查时先查 `cap`、`cap_diag`、`cap_pwr_stat`、`outer_stat`、`cap_ref_stat`。区分发给群星超电的 DATA[2] 基础上限、本地目标 P_target 和经过保护与修正后的实际预算。

| 命令 | 用途与注意事项 |
|---|---|
| `cap` | 查看超电在线状态、反馈和控制参数。 |
| `cap_diag` | 汇总超电状态及安全保护输入。 |
| `cap_pwr_stat` | 查看上一控制周期的功率限制器快照。 |
| `gear=PROTECT`（只读状态） | UI 显示 `PROT`。超电离线、主动关闭、反馈不可用或容量值超过 100% 时自动进入。遥控和键鼠的平移目标合速度上限为 1.2 m/s，恢复后回常规档。单独低缓冲或低电量只沿用原降额和加速锁定。 |
| `cap_set <使能> <W>` | 使能填 0 或 1，设置 DATA[2] 为 0–255 W。启用裁判同步时该值可能被更新。 |
| `cap_power <W>` | 设置本地目标 0–500 W，自动进入手动模式。用 `cap_auto on` 恢复自动计算。触发[自动降档](../README.md#自动降档)后，高于基础上限的手动设置不能绕过保护。 |
| `cap_auto on/off` | 切换自动计算与手动目标。自动模式按基础上限和有效加速量计算。 |
| `cap_gear_force on/off` | **仅限测试**。驱动已解锁、四轮正常、裁判在线且超电可用并电量充足时，on 申请跳过四轮总功率限幅，低缓冲也不降额。UI 显示 `TEST`，`cap_pwr_stat` 显示 `wheel_limit=BYPASS(TEST)`，`reference_only` 仅为参考值。off 恢复常规档。急停、失联、车轮故障、超电保护、退出驱动、进入云台或台架均取消测试，恢复后需重新申请。 |
| 测试期间的配置互斥 | 测试排队或生效时拒绝 `cap_power`、`cap_auto`、`cap_boost`、`cap_set 1`、`cap_ref`、`ref_sim`、`outer` 和 `outer_gain`。先执行 `cap_gear_force off` 并确认退出，再重新配置。允许禁用超电和只读查询。保护停机时 `wheel_limit=STOPPED`，零值为指令和模型输出，不代表实测电流。 |
| `cap_gear on/off` | 申请加速档或常规档。底盘下一周期复核，超电离线、不可用、关闭、低电量或低缓冲时不能升档。用 `cap_pwr_stat` 确认。 |
| `cap_boost <W>` | 设置加速增量 0–300 W。 |
| `cap_alarm on/off` | 控制超电离线蜂鸣提醒。 |
| `outer_stat` | 查看 SC5 实测功率慢速外环状态。 |
| `outer on/off` | 开关 SC5 慢速 PI 修正。 |
| `outer_gain <kp> <ki>` | 修改外环比例和积分增益，调试前记录原值。 |
| `cap_ref_stat` | 查看 SC6 裁判上限同步状态。 |
| `cap_ref on/off` | 开关裁判上限同步，关闭后 DATA[2] 采用手动设置。 |
| `ref_sim <W>` | 台架模拟裁判上限，1–255 W。结束后执行 `ref_sim 0` 关闭模拟，再检查同步状态。 |

## 5. 急停、台架与运动

### CAN3 双摩擦轮

`roll_stat` 只读查询摩擦轮状态。`init` 表示初始化成功，`online` 表示在线电机，`active` 表示本次参与驱动的电机。两者都是位掩码，0x00 为无，0x01 为左轮 ID 6，0x02 为右轮 ID 7，0x03 为双轮。`ready` 表示已允许扳机切换，`running` 为运行请求，`target` 是当前目标转速幅值，L/R 是带方向的转子 rpm，离线时读数可能过期。

底盘无故障、至少一台摩擦轮在线且所有在线电调正常时，切到 N 档，拨轮居中，松开扳机后按一下启动在线轮，再按一下主动制动。`brake` 与 `active` 使用相同的位掩码，表示正在制动的轮子。`running=0` 时仍可能处于制动或滑转状态，停转需核对 L/R 实测转速。中途上线的轮子不会自动启动。正在驱动的轮子掉线时全部卸力，松开后再按可启动剩余的正常轮。全局急停使用 `estop`。

### CAN2 底盘与全局急停

**以下操作可能使车辆运动。** 台架测试须固定车体、架空驱动轮、清空周围人员并保留独立断电手段。串口断开不能当作停车。以下 ESC 编号 1–4 仅对应麦轮 C620。

| 命令 | 用途与注意事项 |
|---|---|
| `stop` | 锁存软件急停，取消运动请求。 |
| `estop` | 与 stop 调用同一急停接口。 |
| `resume` | 解除软件急停。先确认遥控回中、台架状态和现场安全。 |
| `motor_stop` | 释放当前运动请求，不锁存急停，其他控制来源可能重新接管。 |
| `bench on/off` | 开关台架模式。开启时忽略遥控驾驶输入，结束后关闭。 |
| `motor <esc> <mA>` | 单轮电流请求，−10000 至 10000 mA。 |
| `motor_vel <esc> <mrad/s>` | 单轮速度请求，−60000 至 60000 mrad/s。 |
| `bmotor <esc> <mA>` | 反向单轮电流，输入正幅值 0–1000 mA。 |
| `bmotor_vel <esc> <mrad/s>` | 反向单轮速度，输入正幅值 0–60000 mrad/s。 |
| `drive <vx> <vy> <wz>` | 整车运动。vx、vy 各为 ±5000 mm/s 以内，wz 为 ±10000 mrad/s 以内。 |
| `onwall <角度> <秒>` | ESC1 定角转动。两个参数都填，角度非零且绝对值 ≤720°，时间 0.05–5 s。 |

## 6. PID、航向与小陀螺

本节 PID 和限幅命令的 esc 可填 0 表示四轮全部，1–4 表示单轮。更改参数前记录原值，避免在行驶中调参。

| 命令 | 用途与注意事项 |
|---|---|
| `pid <esc> <kp> <ki> <kd>` | 修改速度环，三个增益各为 0–100。 |
| `speed_pid <esc> <kp> <ki> <kd>` | 与 pid 相同。 |
| `current_pid <esc> <kp> <ki> <kd>` | 修改电流环，三个增益各为 0–100。 |
| `cascade speed current` 或 `cascade speed speed` | 前者选择速度与电流串级，后者选择单速度环。 |
| `speed_limits <esc> <积分限幅> <最大输出A>` | 积分限幅 0–100，输出限幅 0–20 A。 |
| `yaw` | 查询航向补偿状态。 |
| `yaw_switch on/off` | 开关航向补偿。实际注册名为 yaw_switch。 |
| `yaw_pid <kp> <kd>` | 修改航向 PD，两项各为 0–100。 |
| `yaw_limit <最大补偿> <死区>` | 最大补偿 0–10，死区 0–5，单位均为 rad/s。 |
| `yaw_follow on/off` | 设置航向保持是否跟随 S 档。 |
| `wheelhold on/off` | 开关车轮保持。 |
| `poshold on/off` | 开关摇杆回中后返回保持点的功能。 |
| `spin` | 查看小陀螺波形和参数。 |
| `spin_wave const/sine/bias/fusion` | 选择恒速、正弦、偏置或融合波形。开机默认 `fusion`，保护档自动回退到同向单正弦 `bias`，超电恢复后自动切回。 |
| `spin_rate <rad/s>` | 设置基础角速度 0–7 rad/s。 |
| `spin_sine <幅值> <频率>` | 幅值 0–4 rad/s，频率 0.05–3 Hz。 |
| `spin_fusion <幅值> <时间倍率>` | 幅值 0–4 rad/s，时间倍率 0.1–5。开机默认 1.5 和 2.0，与 `spin_sine` 的单正弦参数独立。 |

## 7. 蜂鸣器、指示灯与存储

| 命令 | 用途与注意事项 |
|---|---|
| `buzz` | 查看声音开关、队列和最近报警来源。 |
| `sound on/off` | 开关自动报警声音，静音不解除保护。 |
| `buzzer <音调> <次数> <时长ms>` | 手动鸣叫，音调 1–7，次数 1–15，时长 1–511 ms。 |
| `music badapple` / `music low` / `music high` | 从头播放《Bad Apple!!》单声部节选，分别为默认、低八度和高八度。报警优先，打断后不续播。 |
| `music tori` | 重播约 17.3 秒的《鸟之诗》开机曲。遥控器连接后持续离线 300 ms 播放《Bad Apple!!》，重连停止失联曲。 |
| `music stop` | 仅停止音乐，保留手动鸣叫和报警。 |
| `led <r> <g> <b>` | 手动设置颜色，每通道 0–255。 |
| `led_rgb <r> <g> <b>` | 与 led 相同。 |
| `led_on` | 手动白灯常亮。 |
| `led_off` | 手动关灯。 |
| `led_auto` | 恢复自动指示。 |
| `kv_get <key>` | 读取持久化键值。 |
| `kv_set <key> <value>` | 写入或覆盖持久化键值。 |
| `kv_del <key>` | 删除指定键，操作前确认数据可丢弃。 |
| `flash_test` | **破坏性测试**，擦除外部 Flash 地址 0x007FE000 所在扇区并测试读写。不要用于日常巡检。 |

## 源码索引

命令拼写以[注册表](../Users/tasks/shell/shell_task.cpp)为准。参数与行为见[系统命令](../Users/tasks/shell/cmds_system.cpp)、[底盘命令](../Users/tasks/shell/cmds_chassis.cpp)和[VOFA 任务](../Users/tasks/vofa/vofa_task.cpp)。接线见[固件 README](../README.md)。
