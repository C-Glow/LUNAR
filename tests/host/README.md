# 主机侧回归测试

在 PC 上直接编译被测源文件，用 `shim/` 下的桩替代 HAL / CMSIS-RTOS2。
不需要交叉工具链，也不需要真机。

## 运行

```bash
cd tests/host && ./run.sh
```

Windows（Git Bash）同样可用。期望输出末尾：

```
== ALL LOG TESTS PASSED ==
== ALL MODBUS TESTS PASSED ==
== ALL HEAT CONTROL TESTS PASSED ==
== ALL NTC TESTS PASSED ==
== ALL AT TESTS PASSED ==
== ALL BYTE RING TESTS PASSED ==
== ALL FRAMER TESTS PASSED ==
=== 全部主机测试通过 ===
```

## 七个套件

### 1. 日志模块（`log_test.c`）

| # | 场景 | 断言 |
|---|------|------|
| 1 | 正常格式化 | writer 被调用一次，收到完整字符串与长度 |
| 2 | 超长输入 | 截断到 127 字节缓冲，仍只调用一次 writer |

**关键点**：writer 只接收已格式化缓冲，不再二次 `vsnprintf`；格式化由互斥量保护。

### 2. Modbus 协议（`modbus_test.c`）

| # | 场景 | 断言 |
|---|------|------|
| 1 | 读 3 个加热寄存器 | 成功，`resp_len = 3 + 3x2`，加锁深度 1 |
| 2 | 读 `ShortcutKey1..2`（原死锁点） | 成功且 `lock_fail = 0` |
| 3 | 读只写寄存器 | `WRITE_ONLY`，异常码 0x02 |
| 4 | 写单寄存器 | 成功，`resp_len = 6` |
| 5 | 写越界值 | `INVALID_VALUE`，异常码 0x03 |
| 6 | 错误 CRC | `PROTOCOL_ERR_CRC` |
| 7 | 错误从机地址 | `PROTOCOL_ERR_INVALID_ADDR` |
| 8 | 读 5 个寄存器 | `resp_len = 13`，不溢出 40B 缓冲 |
| 9 | 写多寄存器 0x10 | 成功 |
| 10 | 写 UTC 高低字对 | 不触发重入锁 |
| 11 | 0x03 尾部多 1 字节 | `PROTOCOL_ERR_INVALID_FRAME` |
| 12 | 只写 UTC 低位 | `PROTOCOL_ERR_INVALID_VALUE` |
| 13 | 0x10 从 UTC 低位起写 | `PROTOCOL_ERR_INVALID_VALUE` |
| 14 | 写回调返回失败 | `PROTOCOL_ERR_DEVICE_FAILURE`，异常码 0x04，寄存器保持原值 |

**关键点**：协议层已改为依赖注入（`protocol_set_tx` / `protocol_set_rtc_writer`），
不再需要任何 BSP 桩 —— `stubs.c` 现在是空文件。

### 3. 加热状态机（`heat_control_test.c`）

`heat_control.c` 是纯逻辑（零硬件、零 RTOS），可直接编译测试。

| # | 场景 | 断言 |
|---|------|------|
| 1 | 上电初始 | 停机，功率 0 |
| 2 | 开机加热 | 有输出 |
| 3 | **关机** | **功率必须归零**（回归原「关机失效」bug） |
| 4 | 关机幂等 | 连续 10 周期功率恒 0 |
| 5 | 重新开机 | 可恢复输出 |
| 6 | 档位切换 | 档3(55C)@50C 加热，档1(35C)@50C 不加热 |
| 7 | 定时到点 | 自动停机且功率归零 |
| 8 | NTC 连续失败 | 达阈值停机并锁存故障 |
| 9 | 温度无效 | 不得驱动加热器 |
| 10 | 越界参数 | 被忽略，不影响状态 |
| 11 | 定时递减 | 30 次 tick 后 remain 正确 |
| 12 | 间歇失败 | 有效读数清零失败计数，不误停机 |
| 13 | 故障锁存 | 未清除前禁止重启 |
| 14 | 定时到期后继续 tick | 保持 STOP，remain=0，power=0 |
| 15 | 边界提示音 | `HEAT_CMD_BEEP` 产生单次 `buzzer_beep` 脉冲 |
| 16 | 独立过温保护 | >70°C 立即停机锁存，清除后冷却才可重启 |

### 4. NTC 驱动（`ntc_test.c`）

| # | 场景 | 断言 |
|---|------|------|
| A | 稳态 ±1 LSB 噪声 300 s | 不误报卡死 |
| B | 原始样本恒定 80 次（40 s） | 判卡死并置故障标志 |
| C | 原始值 4095（开路） | 立即故障 |
| D | 原始值 0（短路） | 立即故障 |

**关键点**：卡死检测使用未滤波的原始 ADC 样本，滑动平均只用于温度换算。

### 5. AT 解析（`at_parser_test.c`）

| 场景 | 断言 |
|------|------|
| `QM+00` / `QM+09` / `QM+03` | 对应命令枚举 |
| `TS+00` | `AT_CMD_TS_BLINK` |
| `TS+01` / `TS+99` | `AT_CMD_TS_ON` |
| `QM+00X` 尾部多余字符 | `AT_CMD_UNKNOWN` |
| `TS+011` 过长 / `TS+0A` 非数字 / `TS+` 过短 | `AT_CMD_UNKNOWN` |
| `AB+00` 未知命令 | `AT_CMD_UNKNOWN` |

### 6. 字节环（`byte_ring_test.c`）

`components/ringbuf/byte_ring` 是单生产者/单消费者字节环（零 HAL、零 RTOS），
`byte_ring_test.c` 按用例编号覆盖：

| # | 场景 | 断言 |
|---|------|------|
| 1 | 基本写读 + 回绕 | `used/free` 正确，分段读内容为 `"abc"`、`"defgh"` |
| 2 | 顺序保持 | 连续写读 12 字节逐字节一致 |
| 3 | 满时整段拒绝 | 写入失败，`dropped_bytes==3`、`drop_events==1`，环内 `"12345678"` 完整 |
| 3b | 剩余空间不足（非空） | 同样整段拒绝，`used` 不变、`dropped_bytes==3` |
| 4 | 单调 `uint16_t` 索引回绕 | 读写 70000 字节仍正确，`dropped_bytes==0` |
| 5 | 无效句柄与空参数防御 | NULL 环/存储、`size==0`、零长度读写、NULL 源/目的均安全无副作用 |
| 6 | 单次写入量大于容量 | 空环整段拒绝，`dropped_bytes==9`、`drop_events==1` |
| 7 | 非 2 的幂容量 | 读端跨末尾回绕读写正确 |

### 7. BT401 成帧器（`bt401_framer_test.c`）

`components/protocol/bt401_framer` 是 128 B 窗口的任务侧纯逻辑成帧器（零 HAL、
零 RTOS）：首字节 `0x01`（`MODBUS_SLAVE_ADDR`，控制字符）进入 Modbus 候选
（03/06 定长 8，10 为 `9+byte_count`，CRC16 低字节在前）；可打印 ASCII 进入 AT
行候选（到 `\r\n` 成行，输出含尾部 CRLF）。

| # | 场景 | 断言 |
|---|------|------|
| 1 | 单条 `"OK\r\n"` 一次 feed | 1 条 AT、len 4、内容相等、计数全 0 |
| 2 | `"AT+TS\r\n"` 逐字节 feed | 前 6 字节不回调；最终 1 条 AT、len 7 |
| 3 | `"OK\r\nTS+01\r\n"` 一次 feed | 2 条 AT 依次 `"OK\r\n"`、`"TS+01\r\n"` |
| 4 | `RD`（8 B） | 1 条 MODBUS=RD，`bad_modbus==0` |
| 5 | `WR`（13 B，`byte_count=4`） | 1 条 MODBUS=WR，计数全 0 |
| 6 | `RD` + `"OK\r\n"` + `WR` 一次 feed | 依次 MODBUS、AT、MODBUS |
| 7 | 同 #6 的 25 B 逐字节 feed | 3 条内容/顺序与 #6 完全一致 |
| 8 | 先 `{0x00,0xFF,0xAA}` 再 `RD` | 1 条 MODBUS=RD，`noise_bytes==3` |
| 9 | 坏 CRC 向量（改坏 RD 第 5 字节）后 `RD` | 仅 1 条 MODBUS=RD，`bad_modbus==1`，`noise_bytes==6` |
| 10 | `{0x01,0x04,0x00,0x00}` 后 `"OK\r\n"` | 1 条 AT=`"OK\r\n"`，`bad_modbus==1`，`noise_bytes==3` |
| 11 | `0x10` 的 `byte_count=0` / `0xFC` 后 `"OK\r\n"` | 均被拒绝（1 条 AT），`bad_modbus==1`、`noise_bytes==5` |
| 12 | `{0x01,0x03,0x00}` → timeout(40) → timeout(60) → `"OK\r\n"` | 40 ms 不触发且窗口仍挂起；60 ms 放弃（`bad_modbus==1`）；AT 正常 |
| 13 | `RD` 前半 t=0、后半 t=30、timeout(40) | 续传成 1 条 MODBUS=RD，未被超时丢弃 |
| 14 | 130×`'A'` + `"OK\r\n"`（134 B）再 `"TS+01\r\n"` | 首次无回调、`bad_at==1`；尾部残片不流成行；第二次仅 1 条 AT |
| 15 | 先 `"\r\n"` 再 `"OK\r\n"` | 空行计 noise 不产生空帧；最终仅 1 条 AT=`"OK\r\n"` |
| 16 | 20×`RD` 共 160 B 一次 feed（>128 B 窗口） | 20 条 MODBUS 均等于 RD，分块循环与窗口回压正确 |

补充边界用例（E1–E7，不替代 #1–#16）：空参数/`len==0` 不刷新时标；32 位毫秒
回绕的 `timeout` 差值比较；`idle_ms==0` 不触发超时；`at_overflow` 期间窗口末尾
`\r` 保留与后随非 `\n` 继续丢弃；`0x10` 的 `byte_count=119`（L=128）合法与
`byte_count=128`（L=137>128）拒绝；满窗口 128 B AT 行（126 可打印 + CRLF）成行；
满窗口 127 可打印 + `\r` 触发溢出并保留 `\r` 配对后续 `\n`。

**关键点**：`bad_modbus` 只对顶层失败候选计数（裁定 R2-1）——失败候选跨度内
嵌套出现的 `0x01` 仍按 `i++` 滑窗重扫、可正常输出合法帧，但不重复累加
`bad_modbus`；该抑制变量是扫描 pass 内的局部量，不进入结构体。

## 桩说明

`shim/cmsis_os2.h` 把 `osMutexAcquire` 实现成**非递归语义**：已持有时再次 acquire
直接记 `g_lock_fail++` 并返回失败（真机上等价于 `osWaitForever` 永久阻塞）。
因此 Modbus 测试 2 可以在 PC 上捕获"回调内重入寄存器锁"这类死锁。

`shim/FreeRTOS.h` 提供 `StaticTask_t` / `StaticQueue_t` / `StaticSemaphore_t` /
`StaticTimer_t` 的最小定义，让静态分配代码能在主机上编译。

`shim/stm32f1xx_hal.h` 提供 ADC 桩声明，配合 `ntc_test.c` 内的脚本化 ADC 实现测试 NTC 驱动。

`shim/app_config.h` 提供 `MODBUS_SLAVE_ADDR`。
