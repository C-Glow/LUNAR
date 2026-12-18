# LUNAR — STM32F103 FreeRTOS 加热控制器

基于 STM32F103C8T6 + FreeRTOS 的智能加热设备固件，支持 BLE 远程控制、矩阵键盘、PID 温控、Modbus RTU 协议。

## 硬件平台

| 组件 | 型号 |
|------|------|
| MCU | STM32F103C8T6 (72MHz, 64KB Flash, 20KB RAM) |
| 蓝牙 | BT401 (UART3, DMA+IDLE) |
| 键盘 | 5x5 矩阵键盘 + 独立电源键 |
| 温度传感器 | NTC 热敏电阻 (12位 ADC) |
| 加热元件 | PWM 驱动 (TIM1_CH4) |
| 显示 | 7 路 LED 指示灯 |
| 时钟 | RTC (LSE 32768Hz) |

## 软件架构

```
app/
├── app_main.c/h                 # 唯一编排点：初始化 BSP + 注入端口 + 路由回调
├── app_event.c/h                # 按键事件异步派发（静态队列 + 独立任务）
├── app_config.h                 # 应用级配置（分层约定见文件头）
├── core/
│   └── log.c/h                  #   日志（可注入写出器，writer 只接收已格式化缓冲）
├── service/                     # 业务服务层（零协议依赖）
│   ├── key_service.c/h          #   按键扫描 + 去抖 + 回调派发
│   ├── heat_control.c/h         #   加热状态机 + PID + 过温保护（纯逻辑，零硬件/零 RTOS）
│   ├── heat_indicator.c/h       #   LED 时间指示 + 蜂鸣器
│   ├── heat_service.c/h         #   加热编排：RTOS 资源 + 采样 + 输出翻译 + 故障恢复
│   └── ble_service.c/h          #   BLE 流式 RX 编排 + 帧分发 + AT 命令执行 + 看门狗
bsp/                             # 板级驱动（单实例、零业务/协议依赖、接口不带句柄）
├── bsp_bt401.c/h                #   BLE UART 驱动（DMA+IDLE 接收 → 字节环；互斥锁阻塞发送）
├── bsp_ntc.c/h                  #   NTC 温度采样 + 故障检测
├── bsp_heat.c/h                 #   PWM 加热驱动
├── bsp_pwm.c/h                  #   PWM 封装
├── bsp_led.c/h                  #   LED 控制（含闪烁）
├── bsp_key.c/h                  #   矩阵键盘（开漏扫描）
├── bsp_buzzer.c/h               #   蜂鸣器
└── bsp_rtc.c/h                  #   RTC 时钟
components/
├── pid/                         #   工业级 PID 控制器
├── crc16/                       #   Modbus CRC16（位运算，零查表）
├── ringbuf/                     #   单生产者/单消费者字节环（零 HAL、零 RTOS）
│   └── byte_ring.c/h            #     SPSC 字节环（单调 uint16_t 索引，满时整段拒绝）
└── protocol/                    #   协议层（零 BSP 依赖、零服务依赖）
    ├── modbus_slave.c/h         #     Modbus RTU 从站
    ├── bt401_framer.c/h         #     BT401 RX 流式成帧器（Modbus + AT，零 HAL/零 RTOS）
    └── at_parser.c/h            #     AT 命令解析（纯转换）
tests/host/                      # 主机侧回归测试（日志/Modbus/加热/NTC/AT/字节环/BT401 成帧器 七套件，无需真机）
```

### 分层与解耦

| 约束 | 现状 |
|------|------|
| protocol 层零 BSP 依赖 | ✅ 收发/RTC 通过 `protocol_set_tx()` / `protocol_set_rtc_writer()` 注入 |
| service 与 protocol 互不引用 | ✅ 双向验证为 0 处 |
| protocol 层零服务依赖 | ✅ |
| BSP 层零业务/零协议 | ✅ |
| BSP 模块单实例、接口不带句柄 | ✅ 8/8 模块统一 |
| 头文件不泄漏 BSP 类型 | ✅ service/protocol 的 `.h` 均无 `bsp_*_t` |
| RTOS 对象静态分配 | ✅ 全部 `Static*_t`，堆仅 1 KB |

### 层间通信

不使用事件总线（唯一订阅者场景下收益低于成本），改为**注册回调**：

```
app_main.c（唯一跨层编排点）
    ├── key_service_set_handler(app_event_post_key)      → 按键事件入队
    ├── app_event_init(on_key_event)                     → 独立任务异步派发
    ├── ble_service_set_frame_handler(on_ble_frame)      → modbus_slave / ble AT
    ├── heat_service_set_state_handler(on_heat_state)    → 日志
    ├── heat_service_set_upload_handler(on_heat_upload)
    ├── LOG_SET_WRITER(log_writer_to_bt401)              → 注入日志输出
    ├── protocol_set_tx(port_bt401_tx)                   → 注入串口发送
    ├── protocol_set_rtc_writer(port_rtc_set_utc)         → 注入 RTC 写入
    └── protocol_register_read/write_callback(on_reg_*)  → 寄存器读写
```

### 加热控制的三段职责

原实现把状态机、PID、LED、蜂鸣器混在 575 行的 `heat_service.c` 里，
导致「关断」逻辑分散在三个函数中（这正是关机失效 bug 难发现的原因）。
现已拆分：

```
heat_control.c    状态机 + PID    ← 纯逻辑，可直接主机测试
heat_indicator.c  LED + 蜂鸣器    ← 只依赖 bsp_led / bsp_buzzer
heat_service.c    RTOS 编排       ← 唯一持有队列/定时器/互斥量，负责故障恢复
```

控制层只有一个决策点 `heat_control_step()`，关机是幂等动作：
只要 `status != RUNNING`，输出必定为 0。
`heat_control_step()` 在 PID 之前执行独立过温保护：温度超过 70°C 立即锁存故障并停机；
故障清除后仍需温度低于 65°C（回差 5°C）且连续 5 次有效采样，才允许自动恢复。

## 通信协议

### BT401 接收数据流

USART3 以 `DMA + IDLE` 接收（3 × 128 B 轮转缓冲），ISR 只做字节转运，成帧、协议校验与分发全部在 `ble_task` 上下文完成：

```
USART3 DMA（3×128B，IDLE/TC 中断）
  └─ bsp_bt401 ISR：整块写入 256 B SPSC 字节环；环满则整段拒绝并累计丢弃字节数 → 成功写入才释放二值信号量
       └─ ble_task：wait_data(≤1000 ms) → 以 64 B 分块 read_bytes 排空字节环 → bt401_framer_feed()
            ├─ 0x01 起始 → Modbus 候选：03/06 定长 8 B，10 为 9+byte_count（≤128 B）；CRC16 通过后回调 BT401_FRAME_MODBUS
            ├─ 可打印 ASCII → AT 行候选：到 \r\n 成行（输出含 CRLF）后回调 BT401_FRAME_AT
            └─ 每轮末尾 bt401_framer_timeout(50 ms)：仅丢弃挂起的 Modbus 半帧，AT 行不受超时影响
  ble_service：统计 F/M/A、噪声、坏帧与丢弃字节 → 统一回调分发（is_modbus 由帧类型决定）
```

- **字节环**（`components/ringbuf/byte_ring`）：单生产者/单消费者模型，生产者写数据后发布 `head`，消费者读后发布 `tail`；单调 `uint16_t` 索引回绕安全，容量 256 B，算法不依赖容量为 2 的幂（测试覆盖非 2 的幂容量）；空间不足时整段拒绝（不会半帧入环），`dropped_bytes` / `drop_events` 可查询。
- **成帧器**（`components/protocol/bt401_framer`）：零 HAL/零 RTOS 的 128 B 窗口纯逻辑模块，支持任意切分/粘包与超过 128 B 输入的分块处理；CRC/头校验失败按 `i++` 滑窗重同步，失败跨度内嵌套的合法帧照常输出且 `bad_modbus` 不重复计数（裁定 R2-1）；超长 AT 行整体丢弃到下一个 `\r\n`，不会吐出残行。
- **发送仍为同步路径**：`bsp_bt401_send/printf` 用互斥锁串行化 + 阻塞 `HAL_UART_Transmit`；TX 发送队列 / DMA TX 不在本次重构范围内。

### Modbus RTU 寄存器映射

| 地址 | 名称 | 权限 | 范围 | 说明 |
|------|------|------|------|------|
| 0 | PowerSwitch | WO | 0-1 | 关机命令 |
| 1-2 | UTCTime | WO | 32-bit | UTC 时间戳 |
| 3-4 | AlarmSet | WO | 32-bit | 闹钟设置 |
| 5 | DeleteAlarm | WO | 1-2 | 删除闹钟 |
| 6 | ExecuteShortcut | WO | 1-2 | 执行快捷键 |
| 7 | HeatingStatus | RW | 0-1 | 加热开关 |
| 8 | HeatingLevel | RW | 0-2 | 档位 (35/45/55C) |
| 9 | HeatingTimer | RW | 0-720 | 定时分钟数 |
| 10-11 | ShortcutKey | RW | 0-65535 | 快捷键配置 |

> 协议健壮性：0x03/0x10 严格校验帧长（0x10 要求 `len == 9 + byte_count`）；
> UTC 寄存器必须从高位起成对写入；写回调返回失败时返回异常码 0x04，且不修改寄存器。

### AT 命令

| 命令 | 功能 |
|------|------|
| `QM+00` / `QM+09` | 关闭蓝牙/音乐 LED |
| `QM+03` | 音乐模式 |
| `TS+00` | 蓝牙闪烁 |
| `TS+01` ~ `TS+99` | 蓝牙常亮（两位数字） |

> AT 解析采用精确匹配：尾部多余字符（如 `QM+00X`、`TS+011`）、非数字（`TS+0A`）、
> 过短（`TS+`）及未知命令均返回 `AT_CMD_UNKNOWN`，不执行任何动作。

## 构建与烧录

### 前置条件

- STM32CubeCLT (GNU ARM Toolchain 14.3 + CMake 3.22 + Ninja)
- VS Code + CMake Tools 扩展
- OpenOCD + ST-Link

### 编译

```bash
cmake --preset Debug        # 日志关闭（默认）
cmake --build build/Debug

cmake --preset DebugLog     # 日志开启，用于串口观测
cmake --build build/DebugLog

cmake --preset Release      # 日志关闭，发布固件
cmake --build build/Release
```

#### 调试日志开关

日志模块 `app/core/log.c` 由构建选项 `ENABLE_LOG` 控制，**不需要改源码**：

| Preset | ENABLE_LOG | log.c 参与编译 | 说明 |
|--------|:---:|:---:|------|
| `Debug` / `Release` / `MinSizeRel` | OFF | 否 | 发布固件，日志零占用 |
| `DebugLog` | ON | 是 | 调试固件，串口输出 Temp/BLE/状态 |

也可以手动指定：

```bash
cmake -S . -B build/custom -G Ninja \
      -DCMAKE_TOOLCHAIN_FILE=cmake/gcc-arm-none-eabi.cmake \
      -DCMAKE_BUILD_TYPE=Release -DENABLE_LOG=ON
```

**关闭时的实际效果**（已用 `nm` / `objdump` 验证）：

- `log.c` 不进入构建图，不产生 `.obj`
- ELF 中不存在 `log_printf` / `log_set_writer` 符号
- `LOG_PRINTF(...)` 展开为 `((void)0)`，**实参不求值**
  → `vsnprintf` 调用、格式化字符串、128 B 栈缓冲全部消失
- `ble_task` 的帧统计变量 `s_stats` 一并剔除（避免只写不读的死变量）
- `heat_task` 的浮点温度拆分计算一并剔除

源码中判断日志是否启用请用 `LOG_IS_ENABLED`（0/1 常量），
注册写出器用 `LOG_SET_WRITER()` 宏，二者在关闭时都会自动消解。

写出器签名为 `void (*log_writer_t)(const char* buf, uint32_t len)`：
`log_printf()` 在互斥量保护下完成格式化，writer 只负责发送已格式化缓冲，
不再二次 `vsnprintf`，避免多任务并发格式化互相踩缓冲以及叠加栈占用。

### 烧录

```bash
openocd -f openOCD.cfg -c "program build/Debug/LUNAR.elf verify reset exit"
```

或使用 `openocd_flash/download.bat`

### 资源占用（实测，2026-12-19，BT401 RX 重构后）

```
                       RAM        FLASH
Release  (日志关)   12096 B     34344 B     (59.1% / 52.4%)
Debug    (日志关)   12104 B     59584 B     (59.1% / 90.9%)
DebugLog (日志开)   12608 B     63232 B     (61.6% / 96.5%)
```

> 重构前基线：RAM 16144 B (78.8%)、Release FLASH 37048 B。
> RTOS 对象改为静态分配后，`configTOTAL_HEAP_SIZE` 由 8 KB 降到 1 KB。

> DebugLog 构建（`-O0 -g3` + 日志）已接近 64 KB 上限（96.5%）。若需继续增加功能，
> 请用 `Release` 或 `RelWithDebInfo` 构建，或考虑裁剪 `HAL` 模块。
> 数据来源：链接期 `-Wl,--print-memory-usage`。

### 主机侧回归测试

不依赖真机的回归测试，覆盖日志、Modbus 从站、加热状态机、NTC 驱动、AT 解析、字节环与 BT401 成帧器：

```bash
cd tests/host && ./run.sh
```

| 套件 | 用例数 | 覆盖关键缺陷 |
|------|:---:|------|
| 日志模块 | 2 | writer 只接收已格式化缓冲、超长截断 |
| Modbus 协议 | 14 | 读 ShortcutKey 死锁、只写寄存器异常码、CRC、越界、帧长、UTC 成对写、写回调失败 0x04 |
| 加热状态机 | 16 | **关机必须真的归零**、幂等关断、定时到点、NTC 故障停机与恢复、独立过温保护 |
| NTC 驱动 | 4 | 稳态噪声不误报、原始样本卡死、开路/短路即时故障 |
| AT 解析 | 11 | 精确匹配、`TS+XX` 两位数字、尾部多余字符与非法格式拒绝 |
| 字节环 | 8 | 单调 `uint16_t` 索引回绕、非 2 的幂容量、跨尾两段拷贝、满/空间不足整段拒绝并累计丢弃、非法参数防御 |
| BT401 成帧器 | 23 | Modbus 03/06/10 与 CRC16、任意切分/粘包、>128 B 输入分块、坏帧滑窗重同步（嵌套合法帧不丢、R2-1 计数）、`0x10` 长度边界（119 合法 / ≥120 拒绝）、AT 行 CRLF/超长溢出、50 ms 半帧超时、32 位毫秒回绕 |

详见 [tests/host/README.md](tests/host/README.md)。

### 任务调度（重构后）

| 任务 | 栈 | 优先级 | 周期 | 说明 |
|------|-----|--------|------|------|
| defaultTask | 512B | 1 | 仅一次 | 静态栈，执行 `task_init()` 初始化编排后退出 |
| key_scan | 512B | 2 | 20ms | 按键扫描 + 去抖，仅投递事件 |
| heat_task | 1024B | 3 | 500ms | NTC 采样 + 控制输出 + 定时/故障恢复 |
| app_evt | 512B | 4 | 队列阻塞 | 按键事件异步派发（队列深度 8，满则丢弃） |
| ble_task | 1024B | 5 | 信号量阻塞（1s 超时） | BLE RX 流式成帧 + 帧分发 + 喂狗 |

> 按键回调只做零超时入队，业务派发在 `app_evt` 任务执行，避免在 20ms 扫描任务中
> 执行蓝牙/Modbus 等耗时操作；所有任务、队列与互斥量均静态分配。


## 安全特性

- **IWDG** 独立看门狗（ble_task 喂狗）
- **NTC 故障检测** 开路/短路即时故障；原始 ADC 连续 80 次不变判卡死；连续 3 次采样失败停机并锁存故障
- **故障恢复** 连续 5 次有效采样且温度低于 65°C 才允许自动请求清除故障
- **独立过温保护** `heat_control_step()` 在 PID 前检查温度 > 70°C，超限立即锁存停机，冷却到 65°C 以下并清除故障后才可重启
- **任务栈保护** `configCHECK_FOR_STACK_OVERFLOW=2`，溢出进入停机钩子；定期打印 FreeRTOS 栈余量
- **RTC 有界超时** RTC 访问全部带超时，异常时返回失败而非死等
- **PID 保护** 输出限幅 + 抗积分饱和（积分上限 60）+ 微分先行
- **Modbus 健壮性** 帧长严格校验、UTC 成对写、写回调失败返回 0x04 且寄存器保持原值
- **BT401 成帧健壮性** Modbus 帧长/CRC16 校验、坏帧滑窗重同步后继续成帧；AT 超长行丢弃到下一个 `\r\n`；挂起半帧 50 ms 超时回收
- **BT401 RX 丢弃可观测** 字节环满时整段拒绝并累计 `dropped_bytes` / `drop_events`，`bsp_bt401_get_overrun()` 返回丢弃字节数；日志统计 F/M/A、噪声、坏帧与溢出丢弃

## 分支

| 分支 | 说明 |
|------|------|
| `main` | 重构后分层架构 (service / protocol 分离) |
| `legacy` | 重构前原始代码 |
