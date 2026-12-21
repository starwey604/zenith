# A3 重力补偿框架与 A4 自定义控制器接入 + Hermite 平滑插值说明

## 1. 硬件防砸 4 级分层保护策略与状态转换图

在真实带载机械臂工况下，**严禁在运行中因单帧脏参数、触及软限位或图传断包就盲目 `disable()`**（运行中直接卸力 = 机械臂自由落体砸落）。`arm_task` 实行 4 级分层保护：

| 等级 | 触发工况 | 物理响应 | 是否 `disable()` |
| --- | --- | --- | --- |
| **L1 脏指令拒收** | 越界参数、`NaN`/`Inf`、CRC 错 | 丢弃该帧，保持上一合法状态 + 告警日志 + 1 声短提示 | **否** |
| **L2 软限位弹性墙** | 实测角触及 `[soft_min, soft_max]` | `GravityComp`/`CustomTrack` 叠加单向弹性阻挡力矩；`PosVel`/`MitDirect` 切入 `SafeDampHold` 柔顺刹停 | **否** |
| **L3 软停机 (`SafeDampHold`)** | 图传断连超时（>250 ms）或协议 `drag_only` | 切入 `MIT(kp=0, kd=0.8, t_ff=tau_g + tau_wall)`，重力托举 + 阻尼平滑停住 | **否** |
| **L4 致命/急停 (`FaultDisabled` / `Disabled`)** | CAN 掉线（>200 ms）、`DmStatus >= 0x8`（或编码器错）、人工 `arm_disable` / E-Stop | 立刻失能并锁存；重连/重启后保持失能，绝不自动猛甩；需 `arm_clear` 后回到 `Disabled` 再手动 `arm_enable` | **是** |

```mermaid
stateDiagram-v2
    [*] --> Disabled: 上电默认(250Hz发disable轮询)
    Disabled --> ReadyHold: arm_enable [online & 无硬件故障]
    ReadyHold --> PosVel: arm_posvel
    ReadyHold --> MitDirect: arm_mit / arm_damp / arm_torque
    ReadyHold --> GravityComp: arm_drag [200ms力矩斜坡]
    ReadyHold --> CustomTrack: arm_track_start [reset插值器到当前q,dq]
    PosVel --> SafeDampHold: L2 触软限位
    MitDirect --> SafeDampHold: L2 触软限位
    CustomTrack --> SafeDampHold: L3 图传超时(>250ms) 或 drag_only
    SafeDampHold --> GravityComp: arm_drag
    SafeDampHold --> CustomTrack: arm_track_start [reset到当前q,dq]
    ReadyHold --> Disabled: arm_disable / E-Stop
    PosVel --> Disabled: arm_disable / E-Stop
    MitDirect --> Disabled: arm_disable / E-Stop
    GravityComp --> Disabled: arm_disable / E-Stop
    CustomTrack --> Disabled: arm_disable / E-Stop
    SafeDampHold --> Disabled: arm_disable / E-Stop
    ReadyHold --> FaultDisabled: L4 CAN掉线 / DmStatus故障
    PosVel --> FaultDisabled: L4 CAN掉线 / DmStatus故障
    MitDirect --> FaultDisabled: L4 CAN掉线 / DmStatus故障
    GravityComp --> FaultDisabled: L4 CAN掉线 / DmStatus故障
    CustomTrack --> FaultDisabled: L4 CAN掉线 / DmStatus故障
    SafeDampHold --> FaultDisabled: L4 CAN掉线 / DmStatus故障
    FaultDisabled --> Disabled: arm_clear [保持失能, 禁止自启]
```

## 2. 自定义控制器 `0x0302` 30 字节载荷协议（Draft v1 — 待跨组核对表对齐）

对齐 RoboMaster 2027 裁判系统图传自定义控制器报文 `CustomControllerData`（`0x0302`，固定 **30 字节**，上限 **30 Hz**），编解码实现见 [CustomControllerCodec.hpp](Users/algo/CustomControllerCodec.hpp)：

| 字节偏移 | 长度 | 类型 | 字段名 | 说明 |
| --- | ---: | --- | --- | --- |
| `0` | 1 B | `uint8_t` | `magic` | 固定魔数 `0xA5` |
| `1` | 1 B | `uint8_t` | `ver_flags` | 低 4 位版本 `0x1`；高 4 位：`bit4=enable`、`bit5=drag_only`、`bit6=gripper_close`、`bit7=estop` |
| `2` | 1 B | `uint8_t` | `seq` | 滚动包序号 `0..255` |
| `3` | 1 B | `uint8_t` | `gripper_u8` | 末端夹爪开合度 `0..255`（映射到 `[0.0, 1.0]`） |
| `4..27` | 24 B | `float[6]` | `q_target[6]` | 6 轴目标关节角（小端 IEEE-754 `float`，单位 `rad`） |
| `28..29` | 2 B | `uint16_t` | `crc16` | 前 28 字节的 CRC16-CCITT（初值 `0xFFFF`，多项式 `0x1021`，小端） |

> **跨组协作提醒**：与自定义控制器端及底盘图传端联调前，请同步核对上述 30 字节布局及 `q_target[0..5]` 的零位/正方向约定。

## 3. 三次 / 五次埃尔米特（Hermite）平滑插值原理

实现见零 HAL 依赖模块 [HermiteInterpolator.hpp](Users/algo/HermiteInterpolator.hpp)。设段时长为 $T$，归一化时间 $u = t / T \in [0, 1]$，切线缩放量 $m_0 = T v_0, m_1 = T v_1, k_0 = T^2 a_0, k_1 = T^2 a_1$：

1. **三次 Hermite（Cubic，$C^1$ 位置与速度连续）**：
   $$p(u) = q_0 + m_0 u + (3\Delta q - 2 m_0 - m_1) u^2 + (-2\Delta q + m_0 + m_1) u^3$$
   其中 $\Delta q = q_1 - q_0$。新段起始直接承接上一段当前位置与速度 $(q_{\text{cur}}, v_{\text{cur}})$，并在换向时检验段初加速度 $|2 c_2 / T^2| \le a_{\max}$，超限时自动展宽段长 $T$。
2. **五次 Hermite（Quintic，$C^2$ 位置、速度与加速度连续）**：
   $$p(u) = c_0 + c_1 u + c_2 u^2 + c_3 u^3 + c_4 u^4 + c_5 u^5$$
   其中 $c_0 = q_0,\; c_1 = m_0,\; c_2 = \tfrac{1}{2} k_0$，令 $\Delta = q_1 - c_0 - c_1 - c_2$、$d_1 = m_1 - c_1 - 2c_2$、$d_2 = k_1 - 2c_2$：
   $$c_3 = 10\Delta - 4 d_1 + 0.5 d_2,\quad c_4 = -15\Delta + 7 d_1 - d_2,\quad c_5 = 6\Delta - 3 d_1 + 0.5 d_2$$
3. **工程保护设计**：
   - **区间时间 $T$ 自适应**：对实测包间隔 `dt_packet_s` 钳位在 `[15 ms, 80 ms]` 后做 EMA 平滑，抑制无线图传抖动；遇到大阶跃时按速度/加速度物理上限自动展宽 $T$。
   - **端点切线估计**：有限差分切线经同号检验与加速度变化率约束，抑制反转过冲。
   - **丢包平滑制动（严禁线性外推）**：超过当前段时长 $T$ 未收到新包时，以不超过 $a_{\max}$ 的减速度平滑刹至 `dq_ref = 0` 并锁在软限位内；超过 `250 ms` 置 `timed_out = true`，触发 `arm_task` 切入 `SafeDampHold`。

## 4. 离线单元测试与 30 Hz → 250 Hz 仿真对比

离线测试脚本：[test_hermite_and_codec.cpp](scripts/interpolation/test_hermite_and_codec.cpp)、[sim_hermite_compare.py](scripts/interpolation/sim_hermite_compare.py)。

测试场景：30 Hz 带 `±4 ms` 抖动正弦 → `t = 1.2 s` 阶跃至 `-0.8 rad` → 正弦恢复 → `t = 2.65 s` 突发断包持续 0.75 s。

| 方案 | 峰值速度 `max\|dq\|` | 峰值加速度 `max\|ddq\|` | 加加速度均方根 `rms(jerk)` | 断包后末速 (`t=3.4s`) |
| --- | ---: | ---: | ---: | ---: |
| 30 Hz 直接下发（Raw ZOH） | `212.06 rad/s` | `53014.12 rad/s²` | 脉冲发散 | `0.00000 rad/s` |
| **Cubic Hermite（$C^1$）** | `2.52 rad/s` | `18.00 rad/s²` | `241.90 rad/s³` | `0.00000 rad/s` |
| **Quintic Hermite（$C^2$）** | `3.23 rad/s` | `18.00 rad/s²` | **`99.24 rad/s³`**（再降 59%） | `0.00000 rad/s` |

对比曲线见 [hermite_comparison.svg](scripts/interpolation/hermite_comparison.svg)。

## 5. 2026-12-16 单关节带载实机测试记录（DM4340 + 15–20 cm 连杆 + DM4310 配重块）

- **测试平台**：DM-MC02（`Release-USART1` P10 串口版）+ DM4340（FDCAN1 `0x01 / 0x11`，`J4340Model`）+ 15–20 cm 连杆与 DM4310 配重块（净重约 285 g）。
- **零位与方向标定**：水平位置标零 `arm_zero`（`pos = -0.0002 rad`）；向上抬起约 40.7° 读得 `pos = +0.7097 rad`，锁定 `dir = +1`、`zero_off = 0.0`。
- **A3 单关节带载重力补偿与弹性墙验收**：
  - 渐进标定：`arm_grav_cfg 0 0.35 0.17 0.0 1` → `arm_drag 0.3 0.5`（方向验证正确）→ `arm_drag 0.12 1.0`（水平实测 `tau_g = 0.583 N·m` / `tor = 0.5675 N·m`，下推偏沉说明略过补）→ 精调为 `arm_drag 0.08 0.78` + `arm_friction 0.08 0.0`（水平约 `0.455 N·m`），任意角度稳定悬停、上下轻推顺滑对称。
  - L2 弹性软限位墙：推至上限 `+2.8 rad` 时触发柔和弹性阻挡与 2 声蜂鸣器告警（`alert = L2_SOFT_LIMIT_WALL`），全程不断电、无坠落。
  - 另在调试中通过 `can_diag` 双路 `tec=248, bus_off=1` 定位并修复了 MC02 板载 5 V 收发器掉电（XT30 供电接触）导致的 `L4_OFFLINE` 保护。
- **A4 带载 250 Hz 五次 Hermite 跟踪与 L1/L3 防砸验收**：
  - `arm_track_start 5 8.0 0.6` + `arm_sim_cc 1 0.8 0.4`（30 Hz 模拟正弦，融合 `scale = 0.78` 重力前馈）：共接收 `116` 帧（`cc_bad = 0`），摆动连续顺滑；运动中段 `vel = -1.6288 rad/s` 紧跟 `v_ref = -1.618 rad/s`，波峰 `tau_g = 0.323 N·m` 与实测 `tor = 0.3214 N·m` 吻合。
  - L1 脏指令拒收：运动中注入 `arm_torque 5.0` → 告警 `[Arm L1] rejected`，保持 `CUSTOM_TRACK` 不断电不砸臂。
  - L3 突发断发保护：`arm_sim_cc 0 0 0` 断发后平滑减速（`decel = 1`），250 ms 后自动切入 `SAFE_DAMP_HOLD`（`alert = L3_STREAM_TIMEOUT`），带载稳停悬空在 `pos = 0.1047 rad, vel = -0.0024 rad/s, tor = 0.4308 N·m`，随后人工托举执行 `arm_disable` 无冲击卸力。
  - 总线长期稳定性：`FDCAN1` 累计 `129,966` 发 / `129,961` 收，`tx_fail = 0`、`rx_lost = 0`、`lec = 0`、`bus_off = 0`、`tec = 0`、`rec = 0`。

## 6. 上板实测指令速查

1. **A3 空载/带载重力补偿测试**：
   - 水平标零：`arm_zero`（失能态）
   - 配置单连杆模型：`arm_grav_cfg 0 0.35 0.17 0.0 1`（或切换 6 轴 CasADi 映射到 `joint_2`：`arm_grav_cfg 1 1 0 0 1`）
   - 渐进开启：`arm_enable` → `arm_drag 0.3 0.5` → 精调 `arm_drag 0.08 0.78` + `arm_friction 0.08 0.0`
2. **A4 30 Hz → 250 Hz 平滑跟踪与断包软停测试**：
   - `arm_enable` → `arm_track_start 5 8.0 0.6` → `arm_sim_cc 1 0.8 0.4`
   - 突发断包测试：`arm_sim_cc 0 0 0` → 约 250 ms 后平滑减速并自动切入 `SafeDampHold`
   - 检查 `can_diag`：`FDCAN1` `tx_fail = 0`、`rx_lost = 0`、`bus_off = 0`
