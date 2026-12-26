# 登岛电机接手指南

**P2–P5 软件框架已经编译和模拟测试，正式固件仍为只收不发。** 已接入 S 档遥控映射，没有自动使能、切模式或写零点。电机未到，实车验收尚未开始。行号以当前版本为准，后续按符号搜索。参见[迁移计划](island-dm-250hz-plan.md)。

## S 档操作

| 输入 | 行为 |
|---|---|
| 普通底盘模式下左杆前后回中，按左自定义键 | 选择登岛。先用右键退出小陀螺、键鼠或云台模式。左键不再切换超电，暂停键保留 Boost |
| 右杆、左杆左右 | 保留麦轮平移和转向。登岛禁发不影响麦轮驾驶 |
| 左杆前后 | 两侧履带同向按比例正反转，回中按斜坡减速。机械正方向依赖逐轴 direction，伸收和支撑期间也响应履带输入 |
| 登岛中按扳机 | 牵引阶段按一次双腿同步伸至 extended，再按一次回 home。伸展中可提前收回，收回中忽略重复按键。到位后仍留在登岛模式。按住不会重复触发，拨轮不切子模式 |
| 左键再次按下或右键 | 双腿收回后退出。伸展、支撑、收回期间普通退出无效，急停和失联仍优先 |

当前 `kAllowTx = false`，左键不会进入登岛，也不会占用扳机。达妙电机未安装时，拨轮和扳机仍可照常切换子模式。开放发送后还需要通过配置、反馈和停稳检查。

## 键鼠模式

S 档下拨轮最大区按扳机进入，右自定义键返回普通底盘。每次进入默认常规档、小陀螺关闭。进入时已按住的切换键要松开再按。键位见 [Keyboard::update](../Users/tasks/chassis/chassis_keyboard.hpp)。

| 键位 | 按一下 | 再按一下 |
|---|---|---|
| Shift | 切换到与遥控暂停键相同的加速档 | 返回常规档 |
| Ctrl | 开启小陀螺，WASD 继续平移 | 退出小陀螺，恢复鼠标转向 |
| Q | 双履带正转 | 减速停止 |
| Z | 双履带反转 | 减速停止 |
| E | 双腿同时放下 | 双腿收回，伸展中也可提前收回 |

Shift 与遥控暂停键共用 `supercap::fastGear()`、`applyGearPreset()` 和战术锁。两键同时按只切一次。进入键鼠时若原先为加速档，自动降回常规；退出键鼠保留共享档位。超电断线、不可用、手动关闭或电量、缓冲触发保护时[自动降档](../README.md#自动降档)。恢复后须手动升档，切档不会撤销手动关闭。

| 共享档位 | 单轴平移目标 | 转向目标上限 | 超电预设 |
|---|---|---|---|
| NORM | 1.4 m/s | 2.5 rad/s | 自动目标，配置增量 50 W，SC5 外环开启 |
| BOOST | 3.04 m/s | 7.6 rad/s | 本地手动目标 300 W，SC5 外环关闭 |

以上为目标值。原有限功率、低电量和离线保护继续生效。300 W 不写入裁判基础上限。UI 原模式行显示输入和档位，例如 `KB BOOST`、`KB SPIN NORM`。退出子模式会重建航向与位置保持参考。

Q、Z 释放后按另一键可换向，两键同时按下停止。Q/Z 以标定后的 speed_max 为目标并受加速度限制。小陀螺中忽略登岛操作，不缓存动作。履带有非零方向请求或双腿伸收、支撑时，不接受 Ctrl 开启小陀螺。双腿未收回时禁止普通退出。故障排除后按一次 Q、Z 或 E 请求重置，重新按键才会启动。

当前正式固件下 Q、E、Z 无输出，Shell 的 `rc` 可核对按键掩码。单键 Shift、Ctrl、Q、E、Z 分别为 0x0010、0x0020、0x0040、0x0080、0x0800。上车另需核对图传键盘掉线后的实际掩码、底盘停转与履带减速过程。

## 接手第一天

**第一项交付是四台电机的回读记录和被动反馈核对结果。** 保持 `kAllowTx = false`，不要先改发帧开关。即使四轴全部在线，当前固件也不会自行登岛。

| 现场状态 | 下一步 | 通过依据 |
|---|---|---|
| 电机未到 | 从固件根目录运行第 4 节测试和第 5 节构建，检查现有配置 | 12 项测试通过，两个预设均链接成功。若有已烧录本版的控制板，执行 `island`，预期 TX disabled、registered=0x0、online=0x0、四个 master=unset |
| 电机到货 | 先逐台读回并填写第 1 节记录。确认协议、地址无冲突后才接入共用 CAN2 | 每台读回信息能对应到具体轴、固件版本及抓包记录。应答型未收到首帧时标成待验证 |
| 反馈已核实 | 记录机械标定和控制参数，填写第 2 节，重新编译和跑模拟测试 | 逐轴验证方向、量程和限位。未确定的值保持空缺，不能使用测试夹具数值 |
| 准备通电运动 | 先验证第 3 节的遥控授权、首帧、保护和防坠，再安排独立台架验证 | 留存每个阶段的抓包、急停和故障波形。未完成前不得认定实车可用 |

共用 FDCAN2，1 Mbit/s，经典 CAN 标准帧。保留超电控制 `0x001`（100 Hz）、反馈 `0x100`、麦轮组帧 `0x200` 和反馈 `0x201–0x204`。登岛禁用旧 C620 组帧 `0x1FF`，不要沿用 `0x205–0x208` 猜测 Master ID。四轮保持 500 Hz 且独立限功率，登岛不计入四轮分配。不要为联调改动超电协议、制动参数、UI 或已有遥控按键。

## 1. 到货后先改这一张表

打开 [island_motor_def.hpp](../Users/modules/island/island_motor_def.hpp)，第 18–34 行的 `Config` 是字段定义，**实际填写第 39–44 行的 kMotors 四个条目**。保留顺序和已核对的基础 ID，建议按声明顺序使用指定成员初始化，避免相邻数值填错。不要改全局默认值来代替逐台配置。

| 数组下标 | 位置 | 型号 | 基础 ID | 在线掩码位 |
|---|---|---|---|---|
| 0 | 右前履带 | DM4310 | 0x05 | 0x01 |
| 1 | 左前履带 | DM4310 | 0x06 | 0x02 |
| 2 | 左后腿 | DM-J6248P-2EC | 0x07 | 0x04 |
| 3 | 右后腿 | DM-J6248P-2EC | 0x08 | 0x08 |

逐台单独回读，保存上位机截图、进制和单位。缺项保持未配置，禁止通过修改校验器强行注册。

| 字段 | 填写依据 |
|---|---|
| `master_id` | 实际反馈标准帧 ID。未填与显式 0 不同。检查四台互不重复，且与麦轮、超电及各模式指令 ID 无冲突。 |
| `mode` | 回读当前控制模式，只有确认 MIT 才填 `motor::DmMode::MIT`。不要由型号推断或上电切换。 |
| `bitrate` | 单位 bit/s，必须匹配 FDCAN2 的 1000000。 |
| `feedback` | 主动周期上报填 `Feedback::Periodic`，指令应答填 `Feedback::Reply`。后者在纯监听阶段可能没有任何帧。 |
| `watchdog_ms` | 回读通信看门狗时间，核实 0 的含义。字段已填写不代表失联保护有效。 |
| `p_max / v_max / t_max` | 按每台实际协议填写对称量程正值，单位 rad、rad/s、N·m。非对称量程需要先扩展映射。不要把机械行程或额定扭矩当协议量程。 |
| `classic_status_verified` | 逐台核对状态码、反馈布局、温度单位后才设 true。若不匹配，先修订 [dm_feedback.hpp](../Users/modules/motor/dm_feedback.hpp) 并补解码测试。 |
| `firmware_version` | 记录固件版本以便追溯，目前不参与注册判定。 |
| `direction` | 标定机械正方向后填 +1 或 −1。当前 P1 显示电机坐标，填值不会自动反向。 |
| `mos_limit_c / rotor_limit_c` | MOS 与转子温度阈值，单位 °C。被动接收可留空，运动控制要求两项都已配置。依据电机规格与验证记录确定。 |

同文件第 46–111 行检查指令 ID、保留地址、冲突和完整性。前七行所列必需配置缺失时可能保持 Pending。检查 [island.cpp](../Users/modules/island/island.cpp) 的 `receive`、`init`、`poll`（37、65、93 行），区分注册成功、收到新帧和允许动作。第 15 行的离线时间常量位于 island_motor_def.hpp，150 ms 只用于接收诊断。

### 逐台回读记录

将下表复制到本次调试记录。每项写明来源，地址注明进制，空白项用“待确认”标记。记录日期、经手人、固件提交号和未提交的差异，方便复现。

| 轴 | Master ID | 固件版本、模式、反馈方式 | bit/s、看门狗 ms | P/V/T 量程 | 上位机截图、实测帧与结论 |
|---|---|---|---|---|---|
| 右履带 05 | 待确认 | — | — | — | — |
| 左履带 06 | 待确认 | — | — | — | — |
| 左后腿 07 | 待确认 | — | — | — | — |
| 右后腿 08 | 待确认 | — | — | — | — |

### 如何读 `island` 输出

通过 [Shell 串口指南](shell-commands.md) 连接 USART10，115200、8N1。先执行 `island` 和 `can_diag` 保存现场，再执行 `can_rate`，它会清零 CAN 统计并重新采样约 1 秒。

| 现象 | 优先检查 |
|---|---|
| pending configuration | 在 `validate()` 检查缺失字段。只填 Master ID 仍可能无法注册 |
| ID conflict / invalid parameters / registration failed | 分别检查地址、参数有效性、CAN2 接收回调是否重复注册或表满 |
| registered 有位，online 无位 | 该轴已注册。比较两次 rx、rejected、age 和 stale，核对报文长度、反馈 ID、首字节低四位及反馈触发方式 |
| online=0xF 但不动作 | 四轴最近都有反馈。还要检查 Enabled、故障、授权和动作事件。Shell 中的 RX only 表示接收回调状态 |
| fault、hot_mos 或 hot_rotor 非零 | 按上表掩码定位，记录驱动状态与温度，排查原因后再考虑恢复 |

例如 `registered=0xF`、`online=0xB` 时，差的是 `0x04`，对应左后腿 07。掉线后显示的最后读数可能来自掉线前，判断时要结合时间戳。

## 2. 机械与 MIT 参数填在哪里

配置入口为 [island_settings.hpp](../Users/modules/island/island_settings.hpp) 第 7–16 行的 `kSettings`。默认全空，禁止直接复制测试值。字段定义见 [island_control.hpp](../Users/modules/island/island_control.hpp) 第 11–34 行及 [island_motion.hpp](../Users/modules/island/island_motion.hpp) 的 `Calibration`。按字段声明顺序使用指定初始化。

| 位置 | 待填字段及单位 |
|---|---|
| motion 履带 | speed_max（机构 rad/s）、acceleration（rad/s²）、stall_command、stall_speed（rad/s）、stall_ms（堵转持续时间） |
| motion 双腿 | home、extended、tolerance、skew_max（机构 rad），统一机械坐标，伸出为正。travel_ms 为规划时间，timeout_ms 必须更长 |
| motion.watchdog_ms | 软件调度保护，需大于 4 ms 且不超过任一电机通信看门狗。控制周期异常会更早停机 |
| axes 第 0–3 项 | 顺序与 kMotors 一致。ratio 为协议轴 rad/机构 rad 的正比值，zero 为机构零位对应的协议轴 rad。方向单独填 direction，避免重复折算减速比 |
| 每轴保护 | speed_limit（协议轴 rad/s）、torque_limit（N·m）、腿部 soft_min 和 soft_max（机构 rad），软限位须覆盖目标并留出实测容差 |
| 每轴 MIT | kp_max、kd_max 为各自协议编码上界，当前要求下界为零。kp、kd 为实际控制增益，feedforward 为电机侧有符号前馈力矩（N·m）。履带 kp 为零、kd 为正，腿部两项均为正 |
| freshness_ms | 控制允许的最大反馈年龄，正值且小于 150 ms，按反馈实测周期和失联要求选取 |

两腿采用 `协议位置 = zero + direction × ratio × 机构位置`，分别标定左右零点。若通电后位置跨圈不唯一、两侧行程比例不同或承重时需要动态补偿，先解决坐标恢复与模型问题。当前只支持线性映射、恒定前馈，不自动回零。

### 保存标定结果

| 轴 | direction、ratio、zero | 软限位 rad | 速度、力矩上限 | Kp/Kd 编码上界 | 实际 Kp、Kd、前馈 | MOS、转子阈值及记录 |
|---|---|---|---|---|---|---|
| 右履带 05 | 待确认 | 不适用 | — | — | — | — |
| 左履带 06 | 待确认 | 不适用 | — | — | — | — |
| 左后腿 07 | 待确认 | — | — | — | — | — |
| 右后腿 08 | 待确认 | — | — | — | — | — |

按 [Calibration::valid](../Users/modules/island/island_motion.hpp) 和 [control::valid](../Users/modules/island/island_control.hpp) 核对以下条件。

- 履带满足 `speed_max ≥ stall_command > stall_speed ≥ 0`，且 `speed_max × ratio ≤ speed_limit`。加速度和堵转持续时间为正。
- 双腿共用机构坐标目标，满足 `extended - home > 2 × tolerance`、`timeout_ms > travel_ms ≥ 4`。每条腿的软限位覆盖两个目标，换算到协议轴后均不超出 P_MAX。
- 速度和力矩上限分别不超过 V_MAX、T_MAX。前馈绝对值必须小于力矩上限。非零增益至少达到其编码上界的 1/4095。
- 控制以 `age ≥ freshness_ms` 判过期，因此即使 Shell 仍显示在线也可能禁止动作。150 ms 的诊断超时不能直接填作控制新鲜度。

### 停稳互锁参数

在 [island_settings.hpp](../Users/modules/island/island_settings.hpp) 的 `kStopLimits` 逐项填写。默认全零，未标定不能开放动作。[island_interlock.hpp](../Users/modules/island/island_interlock.hpp) 使用 gyro（IMU Z 轴）、wheel（麦轮）、track（履带反馈轴）角速度阈值，单位 rad/s。stable_ms 为连续稳定时间，imu_age_ms 为 IMU 采样最大年龄，均为毫秒。

- 进入登岛前检查底盘与履带停稳、双腿收回、反馈新鲜及已使能。底盘在动作期间仍可平移。
- 开放登岛并完成配置后，开小陀螺前检查无待发失能帧、无登岛动作、履带反馈持续停稳及双腿回到 home 容差范围。待命零速度保持与动作分开，前者不显示 ISLAND。
- 实车需验证陀螺仪零偏、每台速度噪声、最坏帧间隔、掉线恢复与机械停转时间。不得把模拟测试阈值直接写入配置。

## 3. 接手代码和授权边界

- **P2**。[底盘任务](../Users/tasks/chassis/chassis_task.cpp) 第 607–613 行在麦轮组帧后进入登岛分支。每 2 ms 轮换履带与支腿，每轴 4 ms。以 HAL 毫秒时钟判断间隔，重复时间戳不补发，非零间隔偏离 2 ms 触发时序保护。上车需测抖动和实际帧间隔。
- **P3**。[控制器](../Users/modules/island/island_control.hpp) 的 valid、encode 和 Controller::step 负责参数检查、目标转换与保护。履带速度斜坡，腿部五次曲线和相邻目标差分速度。按 Kp × 位置误差 + Kd × 速度误差 + 前馈估算力矩，超限停机。与通用驱动共用 [packMit](../Users/modules/motor/dm_mit.hpp)，使用独立量程，不创建第二个接收对象。只支持已核实的 MIT 模式，不调用零增益速度接口。
- **P4**。[共享规划器](../Users/modules/island/island_motion.hpp) 由固件及模拟测试共用。显式事件依次为 Prepare、Track、Extend、Retract。伸展到位进入 Supporting，手动模式收回到位后返回 Tracking，退出模式才请求失能。故障后需要 Reset 再 Prepare。测试前确认收回后允许卸力，并先实现机械防坠。
- **P5**。[island.hpp](../Users/modules/island/island.hpp) 的 kAllowTx 默认 false。[遥控映射](../Users/modules/island/island_remote.hpp) 在底盘任务内生成单拍请求。选择模式与真实动作分离，战术状态仍依据 island::active()。
- 四轴需有新鲜、已使能、无故障的真实反馈。只应答设备的首帧与人工使能流程尚待确认。故障停止优先尝试四轴失能，仅对失败轴额外尝试一次。仍失败会保持禁止运动，需检查物理看门狗和总线，不能把入队成功当作已卸力。禁止带载依赖软件失能防坠。

### 开放输出前还需完成的工作

1. **首帧与使能流程**。控制器要求四轴都已使能且反馈新鲜。若电机只在收到指令后应答，当前固件无法独立建立首帧。先确认厂商工具及受控台架的使能、首帧、失能流程，不得跳过反馈检查。当前四轴控制器无单轴点动入口。
2. **操作者输入**。验证回中、按键上升沿、双腿同步、退出与异常恢复。故障时先排除原因，若已选择则先退出，再按左键请求 Reset，确认恢复后重新按左键准备。互锁已接入反馈，阈值和实际停稳表现需实车确认。
3. **故障恢复**。检查 [Controller::release](../Users/modules/island/island_control.hpp)。失能帧两轮尝试后若仍有 pending 位，后续 step 会提前返回，普通 Reset 无法清除。需先排查总线并确认执行器已安全卸力，再设计和验证恢复流程。现有 Shell 不显示 pending、failed 或 max_gap_ms，应配合调试器和 CAN 抓包定位。
4. **实车时序与防坠**。实测 2 ms 调度、发送队列余量和超时保护。尤其验证支撑时失能、掉电及通信中断后的机械表现。当前没有实车防坠验收记录。

## 4. 软件验证记录

主机测试在固件根目录执行，使用本机 C++20 编译器。本次遥控改动以 CLion MinGW 13.1 在 out/island-remote-host 编译，12 项测试全部通过。若原目录已缓存其他编译器，请用新的构建目录。模拟数据只在 tests 中使用。

```powershell
cmake -S tests -B out/island-host
cmake --build out/island-host --config Debug
ctest --test-dir out/island-host -C Debug --output-on-failure
```

| 测试 | P2–P5 开发阶段记录 |
|---|---|
| island_P2 | 500 拍模拟，四轴各 250 帧，最大间隔 4 ms，漏拍停机 |
| island_P3 | MIT 已知字节、相反方向、速度与位置增益、超力矩停机通过 |
| island_P4 | 牵引、伸展、支撑、收回和单侧入队失败、有限重试通过 |
| supercap_gears | 模拟超电掉线、低电量、低缓冲、恢复锁定、外环、保护降额和 UI 标签通过 |
| island_drive | 双输入同档、战术锁、同时按键、禁发不占扳机、航向重置和 UI 前缀通过 |
| island_interlock | 模拟陀螺、车轮、履带、腿位置、过期和动作状态通过 |
| island_keyboard | 双档切换、小陀螺互锁、正反转、双腿伸收与禁发通过 |
| island_remote | 遥控映射、双腿伸收、中途回收、保护及退出 |
| island_P5 | 默认禁发、未授权、缺参、非法增益、软限位、过期反馈、急停与重置通过 |
| island_rx、island_sim、sc3_power_limiter | 接收解析、共享规划器故障场景、四轮功率回归通过 |

[分阶段测试](../tests/island_control.cpp) 使用模拟发送端。Debug、Release 默认固件均通过编译链接，另用两套 ARM 编译参数在 out 下对打开编译开关的临时副本做了对象编译，未链接或烧录开放输出的固件。尚未验证真实 CAN 仲裁、FIFO、看门狗、500 Hz 周期抖动、任务栈余量、超电与 UI 实车表现。

**配置变更后的测试注意事项**。[island_P5 的 gates()](../tests/island_control.cpp) 当前断言正式开关关闭、正式参数不完整。参数完成后若该断言失败，先核对配置变化，将缺参场景固定为独立的无效夹具，保留正式版默认禁发断言，并单独验证完整配置在未授权时零发送。不要删除保护测试来获得通过结果。

## 5. 实车交接验收

1. **被动接收**。在 [Shell](shell-commands.md) 执行 `island`、`can_diag`、`can_rate`。四轴均注册时 registered 应为 0xF。逐轴核对位置、方向、速度、温度和断线变化。应答型无帧时先查触发条件，不靠自动使能探测。
2. **离线与构建**。按迁移计划跑主机测试。固件根目录依次执行下列命令，每步成功再继续。只使用生成的 ELF，不自动烧录。

   ```powershell
   cmake --preset Debug
   cmake --build --preset Debug
   cmake --preset Release
   cmake --build --preset Release
   ```

3. **发送验收**。明确授权后才做无负载单轴验证。抓包检查每轴 250 Hz、最大间隔、反馈率、发送失败和总线负载，同时检查麦轮、超电、功率与 UI。未解锁时不得运动。
4. **联动验收**。先验证机械支撑与失能防坠，再验证单侧掉线、堵转、超温、越限、遥控失联和急停。故障恢复不得自动续跑。按牵引、伸展、支撑、收回分阶段验收，保留每台回读截图、标定数据和波形。
