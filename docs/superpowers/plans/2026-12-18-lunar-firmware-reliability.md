# LUNAR 固件可靠性优化实施计划（P0 → P1 → P2）

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 修复当前 `422301b` 版本中会导致栈溢出、稳态误停热、故障锁存/计数错误、启动竞态和状态重复上报的 P0 缺陷，并完成 P1/P2 的健壮性、协议一致性、资源与测试补齐，使固件在 Release/DebugLog 三套构建零警告、主机回归全通过、真机长稳无故障。

**Architecture:** 保持现有分层（app 编排 → service 业务 → components 协议/PID/CRC → bsp 驱动）。通过“消除栈上格式化、重设栈并加栈检查”“NTC 故障判定改用原始 ADC + 连续失败语义”“服务 init/start 拆分”“控制任务单一时间源”“写回调返回结果”等最小改动修复问题，不引入新依赖，不做无关重构。

**Tech Stack:** STM32F103C8T6 (Cortex-M3, 72MHz, 64KB Flash, 20KB RAM)、FreeRTOS + CMSIS-RTOS v2、C11、arm-none-eabi-gcc 13.3、CMake/Ninja、主机 gcc 回归测试（`tests/host`）。

**Spec:** 无独立设计文档；规格为 2026-12-18 针对 `422301b` 的代码审查结论（P0-1 ~ P0-5、P1-1 ~ P1-5、P2-1 ~ P2-5，见本文「背景与基线」与各 Task）。历史文件 `docs/OPTIMIZATION_PLAN.md` 是重构前旧版方案，仅作背景，不作为本计划依据。

## Global Constraints

- 芯片资源：STM32F103C8T6，64KB Flash / 20KB RAM；当前 Release `text 35524 / data 96 / bss 10344`，DebugLog `text 60668 / data 96 / bss 10376`。
- 保持分层：`components/protocol` 零 BSP 依赖、零 service 依赖；service 与 protocol 互不引用；BSP 零业务/零协议（`bsp/bsp_common.h:1-12`）。
- 最小化改动：只改完成需求必需的代码，禁止顺手重构、格式化与任务无关代码；不引入新依赖；diff 中禁止新增 `extern` 关键字。
- 注释只解释“为什么”（动机、约束、非显然逻辑），中文简洁完整；日志单条 ≤100 字节。
- 验证命令（每个 Task 结束前必跑）：
  - 主机测试：`cd tests/host && bash run.sh`（现有 21 项 + 本计划新增项全部通过）。
  - 固件构建：`cmake --build build/Debug && cmake --build build/DebugLog && cmake --build build/Release`，三套零警告；如 preset 未配置先 `cmake --preset Debug` 等。
- 仓库规则（`~/.dsh/AGENTS.md`）：**未经用户明确要求不执行 git commit / push**。本计划每个 Task 的「提交」步骤默认跳过，仅在用户明确授权后执行；交付时给出改动摘要、影响范围、验证结果。
- 涉及真机验证的步骤（高水位、冷启动、RTC 起振等）标注为「真机验证」；无硬件时保持未勾选并在交付中说明，不得声称已通过。
- 所有源码修改前先读当前文件；跨文件多处修改优先 `apply_patch`。

---

## 背景与基线（2026-12-18，HEAD `422301b`）

- 主机测试 21 项通过：Modbus 10 项 + 加热状态机 11 项。
- `-fstack-usage`（`-O0`，仅静态栈帧、不含 `vsnprintf`/`HAL_UART_Transmit`）关键链路：
  - `key_scan_task(32)` → `on_key_event(16)` → `ble_mode(24)` → `bsp_bt401_printf(144)` = 216 B，而 `TASK_KEY_STACK = 256`。
  - `heat_control_task(64)` → `log_printf(144)` → `log_writer_to_bt401(144)` = 352 B（两层 128B 缓冲 + 两层 `vsnprintf`），而 `TASK_HEAT_STACK = 512`。
  - `ble_task(64)` → `on_ble_frame(16)` → `protocol_handle_request(64)` → `protocol_process_frame(72)` → `handle_write_registers(56)` → `on_reg_write(16)` → `do_power_off(8)` → `ble_mode(24)` → `bsp_bt401_printf(144)` = 464 B，而 `TASK_BLE_STACK = 640`。
  - `StartDefaultTask` 栈 256 B，却执行 `task_init()` → `bsp_all_init`/`heat_task_init`/`key_service_init` 等。
- 关键缺陷索引：P0-1 任务栈（Task 1/2）、P0-2 NTC 卡死误报（Task 3）、P0-3 失败计数/故障锁存（Task 4）、P0-4 初始化竞态（Task 5）、P0-5 节拍定时器与重复上报（Task 6）、P1-1 RTC（Task 7）、P1-2 LED/蜂鸣器并发（Task 8）、P1-3 按键阻塞（Task 9）、P1-4 Modbus（Task 10）、P1-5 过温/PID（Task 11）、P2-1/2 静态内存与配置裁剪（Task 12）、P2-3 日志格式化串行化（Task 1）、P2-4/P2-5 清理与测试（Task 13 及各 Task 内测试）。

## File Structure

| 文件 | 责任 / 本计划改动 |
|---|---|
| `app/core/log.h/.c` | 日志端口：writer 改为 `(buf,len)` 直接消费；`log_printf` 内用静态互斥量串行化 `vsnprintf` |
| `app/app_main.c` | 唯一编排点：writer 适配、初始化顺序、`on_reg_write` 返回 bool、`on_heat_state` 去重 |
| `app/app_config.h` | 任务栈、NTC 恢复次数、过温阈值、PID 积分上限、app_event 任务配置 |
| `app/service/ble_service.h/.c` | 固定 AT 命令改静态字符串发送；`ble_service_start()` 返回 bool |
| `app/service/key_service.h/.c` | init 只做 BSP 初始化；新增 `key_service_start()` |
| `app/service/heat_service.h/.c` | `heat_task_start()`；删除 tick 定时器改控制任务计时；故障恢复计数；蜂鸣器命令化 |
| `app/service/heat_control.h/.c` | 有效温度清零失败计数；故障态禁止启动；`HEAT_CMD_BEEP`；过温保护；`max_temp_c` 配置 |
| `app/service/heat_indicator.c` | 仅由加热任务执行 beep（经 `apply_output`） |
| `app/service/app_event.h/.c`（新增） | 按键事件队列 + 独立任务，解耦按键扫描与 BLE 阻塞发送 |
| `bsp/bsp_ntc.c` | 卡死检测改用原始 ADC 样本、极差 0、阈值 60 |
| `bsp/bsp_rtc.c` | LSE/LSI/RSF/RTOFF/CNF 全部改为毫秒超时 |
| `bsp/bsp_led.c` | 临界区保护多任务并发访问 |
| `components/protocol/modbus_slave.h/.c` | 严格帧长、UTC 校验、写回调返回 bool、异常码 0x04 |
| `components/protocol/at_parser.c` | 精确匹配 + `TS+两位数字` |
| `Core/Src/freertos.c`、`Core/Inc/FreeRTOSConfig.h` | 默认任务静态化、栈溢出钩子、关闭未用 trace/registry（idle/timer 静态内存已由 CMSIS 弱符号提供） |
| `CMakeLists.txt` | 加入 `app/app_event.c` |
| `tests/host/*` | 新增 `log_test.c`、`ntc_test.c`、`at_parser_test.c`；扩充 `heat_control_test.c`、`modbus_test.c`、`run.sh`、`README.md` |

## Review Focus

以下 5 类边界/失败模式最容易漏测，已在对应 Task 中落成测试，实施时不得省略：

1. 稳态温度下原始 ADC 在 ±1 LSB 内噪声波动持续数分钟：不得触发 NTC 卡死故障（Task 3）。
2. 间歇性单次 NTC 读失败与有效读数交替出现：不得累计触发停机；连续 3 次才触发（Task 4）。
3. Modbus 帧尾部多 1 字节、或只写 UTC 低位：必须拒绝且不得改变寄存器（Task 10）。
4. 写回调返回失败（如加热命令队列满）：Modbus 返回设备失败异常 0x04，该寄存器不得被脏写（Task 10）。
5. 温度超过绝对上限（如 80°C）时无论 PID 如何：必须立即停机并锁存故障，故障期间不得通过 Modbus/按键重新启动（Task 11）。

---

## Task 1: 日志与 BLE 固定命令去格式化（P0-1a / P2-3）

**Files:**
- Modify: `app/core/log.h`
- Modify: `app/core/log.c`
- Modify: `app/app_main.c:39-53`
- Modify: `app/service/ble_service.c:136-208`
- Create: `tests/host/log_test.c`
- Modify: `tests/host/run.sh`

**Interfaces:**
- Produces: `typedef void (*log_writer_t)(const char* buf, uint32_t len);`、`void log_set_writer(log_writer_t writer);`、`int log_printf(const char* fmt, ...);`
- 移除：写出器不再接受 format 字符串、不再二次 `vsnprintf`。
- 新增内部 helper：`static void ble_send_text(const char* s)`（仅 `ble_service.c` 内使用）。

- [ ] **Step 1: 写失败测试 `tests/host/log_test.c`**

```c
#include <stdio.h>
#include <string.h>
#include "log.h"
#include "cmsis_os2.h"

/* 与 modbus_test 同风格的最小互斥量桩 */
osMutexId_t osMutexNew(const osMutexAttr_t* a) { (void)a; return (void*)1; }
osStatus_t osMutexAcquire(osMutexId_t m, uint32_t t) { (void)m; (void)t; return osOK; }
osStatus_t osMutexRelease(osMutexId_t m) { (void)m; return osOK; }

static char g_buf[160];
static uint32_t g_len;
static int g_calls;

static void capture(const char* buf, uint32_t len) {
    g_calls++;
    g_len = len;
    if (len < sizeof(g_buf)) { memcpy(g_buf, buf, len); g_buf[len] = '\0'; }
}

int main(void) {
    int fail = 0;
    log_set_writer(capture);
    int n = log_printf("Temp: %d.%d PWM: %u%%\r\n", 25, 3, 80);
    const char* want = "Temp: 25.3 PWM: 80%\r\n";
    if (n != (int)strlen(want) || g_calls != 1 || g_len != strlen(want) || strcmp(g_buf, want) != 0) {
        printf("  FAIL normal format\n"); fail = 1;
    }
    char big[300];
    memset(big, 'A', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    log_printf("%s", big);
    if (g_len != 127 || g_calls != 2) { printf("  FAIL truncation len=%u\n", g_len); fail = 1; }
    printf(fail ? "\n== SOME LOG TESTS FAILED ==\n" : "\n== ALL LOG TESTS PASSED ==\n");
    return fail;
}
```

- [ ] **Step 2: 加入构建并运行，确认失败**

在 `tests/host/run.sh` 末尾前加入日志套件（编译时加 `-DLOG_ENABLE=1`，并链接 `app/core/log.c`）：

```bash
echo "=== 日志模块回归 ==="
"$CC" $CFLAGS -DLOG_ENABLE=1 -I"$ROOT/app/core" \
    log_test.c "$ROOT/app/core/log.c" -o log_test
./log_test
```

Run: `cd tests/host && bash run.sh`
Expected: 编译失败，`capture` 与旧 `log_writer_t`（`int (*)(const char*, ...)`）不兼容。

- [ ] **Step 3: 实现日志单次格式化 + 格式化串行化**

`app/core/log.h`：
- 增加 `#include <stdint.h>`；writer 类型改为 `typedef void (*log_writer_t)(const char* buf, uint32_t len);`。

`app/core/log.c`：
- 包含 `"cmsis_os2.h"` 与 `"FreeRTOS.h"`（静态信号量类型）。
- 增加 `static osMutexId_t s_fmt_mtx; static StaticSemaphore_t s_fmt_mtx_mem;`，在 `log_set_writer()` 中若未创建则用 `osMutexNew` 创建名为 `"log_fmt"` 的普通互斥量（`cb_mem=&s_fmt_mtx_mem`）。
- `log_printf()`：保留局部 `char buf[128]`；在 `vsnprintf` 前后 `osMutexAcquire(s_fmt_mtx, osWaitForever)` / `osMutexRelease(s_fmt_mtx)`（`s_fmt_mtx` 为 NULL 时直接格式化）；截断到 127 字节；调用 `s_writer(buf, (uint32_t)len)`；返回 `len`。

`app/app_main.c`：
- `log_writer_to_bt401` 改为 `static void log_writer_to_bt401(const char* buf, uint32_t len)`，内部仅 `if (buf && len) { (void)bsp_bt401_send((const uint8_t*)buf, (uint16_t)len); }`；删除 `stdarg.h`/`stdio.h` 包含（若无其他用途）。

`app/service/ble_service.c`：
- 新增 `static void ble_send_text(const char* s) { (void)bsp_bt401_send((const uint8_t*)s, (uint16_t)strlen(s)); }`。
- `bt_start`、`music_switch/next/prev`、`music_volume_control`、`ble_mode`、`ble_query` 中所有 `bsp_bt401_printf("...")` 改为 `ble_send_text("...")`。
- `music_volume_set(uint8_t vol)`：`vol <= 30` 时构造 `char cmd[] = "AT+CA00\r\n"; cmd[5] = (char)('0' + vol / 10U); cmd[6] = (char)('0' + vol % 10U); ble_send_text(cmd);`。

- [ ] **Step 4: 运行测试与构建**

Run: `cd tests/host && bash run.sh`
Expected: `== ALL LOG TESTS PASSED ==` 且原有 Modbus/加热用例全部通过。
Run: `cmake --build build/DebugLog`；Expected: 零警告、链接通过。

- [ ] **Step 5: 提交（仅在用户明确授权后）**

```bash
git add app/core/log.h app/core/log.c app/app_main.c app/service/ble_service.c tests/host/log_test.c tests/host/run.sh
git commit -m "fix: format logs once and send fixed AT commands as literals"
```

---

## Task 2: 任务栈重设与栈溢出检查（P0-1b）

**Files:**
- Modify: `app/app_config.h:30-41`
- Modify: `Core/Src/freertos.c:49-56`
- Modify: `Core/Inc/FreeRTOSConfig.h:58-80`

**Interfaces:**
- 无 API 变化；新增 `vApplicationStackOverflowHook(TaskHandle_t xTask, char* pcTaskName)`（FreeRTOS 约定符号）。

- [ ] **Step 1: 调整栈配置**

`app/app_config.h`：
- `TASK_BLE_STACK 640` → `1024`
- `TASK_HEAT_STACK 512` → `1024`
- `TASK_KEY_STACK 256` → `512`
- 注释写明「按 -fstack-usage 与高水位实测预留 ≥25% 余量，修改前重跑栈分析」。

`Core/Src/freertos.c`：
- `defaultTask_attributes.stack_size = 128 * 2` → `128 * 4`（512 B）；更新注释。

`Core/Inc/FreeRTOSConfig.h`：
- 在 `configUSE_PREEMPTION` 附近增加 `#define configCHECK_FOR_STACK_OVERFLOW 2`。

`Core/Src/freertos.c` 末尾增加钩子（`task.h` 已包含）：

```c
void vApplicationStackOverflowHook(TaskHandle_t xTask, signed char* pcTaskName) {
    (void)xTask;
    (void)pcTaskName;
    taskDISABLE_INTERRUPTS();
    for (;;) {
    }
}
```

- [ ] **Step 2: 构建三套 preset 并跑主机测试**

Run: `cmake --build build/Debug && cmake --build build/DebugLog && cmake --build build/Release`
Expected: 三套零警告；`LUNAR.elf/.hex/.bin` 生成成功。
Run: `cd tests/host && bash run.sh`
Expected: 全部通过。

- [ ] **Step 3: 静态栈复核**

用 `arm-none-eabi-gcc -fstack-usage` 对 Task 1 后的 `app_main.c`、`log.c`、`key_service.c`、`ble_service.c`、`heat_service.c`、`modbus_slave.c` 重新生成 `.su`（编译参数取自 `build/DebugLog/compile_commands.json`，加 `-fstack-usage`），确认四条关键调用链静态栈帧合计 ≤ 任务栈的 75%。
Expected: key 链 ≤ 384 B、heat 链 ≤ 768 B、ble 链 ≤ 768 B、默认任务链 ≤ 384 B；否则继续按实测加栈。

- [ ] **Step 4: 真机验证（需硬件，无硬件则保持未勾选）**

烧录 DebugLog 固件，运行 10 分钟并覆盖按键、BLE 读写、NTC 故障注入，确认未进入栈溢出钩子；通过 `uxTaskGetStackHighWaterMark` 打印各任务剩余栈，最小余量 ≥ 25%。

- [ ] **Step 5: 提交（仅在用户明确授权后）**

```bash
git add app/app_config.h Core/Src/freertos.c Core/Inc/FreeRTOSConfig.h
git commit -m "fix: enlarge task stacks and enable stack overflow checking"
```

---

## Task 3: NTC 卡死检测改用原始 ADC 样本（P0-2）

**Files:**
- Modify: `bsp/bsp_ntc.c:14,147-189,237-263,331-370,372-380`
- Modify: `tests/host/shim/stm32f1xx_hal.h`
- Create: `tests/host/ntc_test.c`
- Modify: `tests/host/run.sh`
- Modify: `tests/host/README.md`

**Interfaces:**
- `static int ntc_sample(uint32_t* adc_out, uint32_t* raw_out)`（内部）：成功时 `*adc_out` 为滤波后均值、`*raw_out` 为本次 `raw[0]` 原始样本（`raw_out` 可为 NULL）。
- `static bool ntc_detect_fault(uint32_t raw_adc)`（内部）：只接收原始样本。
- 公共 API 签名不变：`bsp_ntc_read(float*)`、`bsp_ntc_get_adc(uint32_t*)`、`bsp_ntc_is_fault()`、`bsp_ntc_clear_fault()`。

- [ ] **Step 1: 写失败测试 `tests/host/ntc_test.c`**

先在 `tests/host/shim/stm32f1xx_hal.h` 增加最小 ADC 桩声明：

```c
typedef struct { int dummy; } ADC_HandleTypeDef;
typedef enum { HAL_OK = 0, HAL_ERROR = 1 } HAL_StatusTypeDef;
HAL_StatusTypeDef HAL_ADC_Start(ADC_HandleTypeDef* hadc);
HAL_StatusTypeDef HAL_ADC_Stop(ADC_HandleTypeDef* hadc);
HAL_StatusTypeDef HAL_ADC_PollForConversion(ADC_HandleTypeDef* hadc, uint32_t timeout);
uint32_t HAL_ADC_GetValue(ADC_HandleTypeDef* hadc);
```

`tests/host/ntc_test.c`：

```c
#include <stdio.h>
#include "bsp_ntc.h"

static uint32_t g_raw = 2047;
static ADC_HandleTypeDef g_adc;

HAL_StatusTypeDef HAL_ADC_Start(ADC_HandleTypeDef* h) { (void)h; return HAL_OK; }
HAL_StatusTypeDef HAL_ADC_Stop(ADC_HandleTypeDef* h) { (void)h; return HAL_OK; }
HAL_StatusTypeDef HAL_ADC_PollForConversion(ADC_HandleTypeDef* h, uint32_t t) { (void)h; (void)t; return HAL_OK; }
uint32_t HAL_ADC_GetValue(ADC_HandleTypeDef* h) { (void)h; return g_raw; }

static int g_fail = 0;
#define CHECK(c, m) do { if (!(c)) { printf("  FAIL: %s (line %d)\n", m, __LINE__); g_fail = 1; } } while (0)

static void reset(void) {
    bsp_ntc_deinit();
    bsp_ntc_config_t cfg = {.hadc = &g_adc, .temp_offset = 0.0f};
    CHECK(bsp_ntc_init(&cfg) == BSP_OK, "init");
}

int main(void) {
    float t;
    /* A: 稳态 ±1 LSB 噪声 300 s 不得报卡死 */
    reset();
    for (int i = 0; i < 600; i++) {
        g_raw = 2047 + (uint32_t)(i & 1);
        CHECK(bsp_ntc_read(&t) == BSP_OK, "steady read ok");
        CHECK(!bsp_ntc_is_fault(), "steady must not fault");
    }
    /* B: 原始样本恒定 80 次（40 s）必须判卡死 */
    reset();
    g_raw = 2047;
    int faulted = 0;
    for (int i = 0; i < 80; i++) {
        if (bsp_ntc_read(&t) == BSP_ERR_HW) { faulted = 1; break; }
    }
    CHECK(faulted == 1, "constant raw must fault");
    CHECK(bsp_ntc_is_fault(), "fault flag must be set");
    /* C: 开路 4095 即时故障 */
    reset(); g_raw = 4095;
    CHECK(bsp_ntc_read(&t) == BSP_ERR_HW, "open circuit");
    /* D: 短路 0 即时故障 */
    reset(); g_raw = 0;
    CHECK(bsp_ntc_read(&t) == BSP_ERR_HW, "short circuit");
    printf(g_fail ? "\n== SOME NTC TESTS FAILED ==\n" : "\n== ALL NTC TESTS PASSED ==\n");
    return g_fail;
}
```

在 `run.sh` 加入 NTC 套件（放在日志套件之前或之后，保持顺序）：

```bash
echo "=== NTC 驱动回归 ==="
"$CC" $CFLAGS -Ishim -I"$ROOT/bsp" \
    ntc_test.c "$ROOT/bsp/bsp_ntc.c" -o ntc_test
./ntc_test
```

- [ ] **Step 2: 运行确认失败**

Run: `cd tests/host && bash run.sh`
Expected: 编译失败（`ntc_sample` 尚未定义/参数不匹配），或旧逻辑下测试 B/A 失败。

- [ ] **Step 3: 修改 `bsp/bsp_ntc.c`**

- `#define STUCK_THRESHOLD 10` → `60`；新增 `#define STUCK_RANGE_MAX 0U`。
- `ntc_detect_fault(uint32_t raw_adc)`：保留开路/短路判定（`>= ADC_MAX_VALUE - 10`、`<= 10`）；滑窗仍为 8 点 `range_win`，但改为保存传入的原始样本；判据 `if ((mx - mn) <= STUCK_RANGE_MAX)` 时 `stuck_counter++`，`>= STUCK_THRESHOLD` 返回 true；否则 `stuck_counter = 0`；正常结束 `fault_active = false; return false;`。
- `ntc_sample(uint32_t* adc_out, uint32_t* raw_out)`：
  - 错误分支（DMA/轮询失败）：`*adc_out = ADC_MAX_VALUE / 2; if (raw_out) *raw_out = ADC_MAX_VALUE / 2; return -1;`。
  - 成功分支：`if (raw_out) *raw_out = raw[0]; *adc_out = ntc_moving_avg(ntc_median(raw, NTC_FILTER_SAMPLES));`。
- `bsp_ntc_read()`：`uint32_t raw_adc; if (ntc_sample(&adc_val, &raw_adc) != 0) {...}`；随后 `if (ntc_detect_fault(raw_adc)) {...}`。
- `bsp_ntc_get_adc()`：`return (ntc_sample(adc_val, NULL) == 0) ? BSP_OK : BSP_ERROR;`。
- `ntc_sample` 中 DMA 分支（`NTC_USE_DMA` 默认 0）同步适配新签名；`ntc_dma_extract` 不变。

- [ ] **Step 4: 运行测试与构建**

Run: `cd tests/host && bash run.sh`
Expected: `== ALL NTC TESTS PASSED ==` 及全部套件通过。
Run: `cmake --build build/Debug && cmake --build build/Release`
Expected: 零警告。

- [ ] **Step 5: 提交（仅在用户明确授权后）**

```bash
git add bsp/bsp_ntc.c tests/host/shim/stm32f1xx_hal.h tests/host/ntc_test.c tests/host/run.sh tests/host/README.md
git commit -m "fix: detect NTC stuck sensor from raw ADC samples with longer window"
```

---

## Task 4: NTC 失败计数清零、故障恢复与锁存策略（P0-3）

**Files:**
- Modify: `app/service/heat_control.c:80-98,139-151,210-237`
- Modify: `app/service/heat_service.c:113-164`
- Modify: `app/app_config.h:43-49`
- Modify: `tests/host/heat_control_test.c`

**Interfaces:**
- 新增配置宏：`#define HEAT_NTC_RECOVER_COUNT 5`（`app/app_config.h`）。
- 使用既有 `HEAT_CMD_CLEAR_FAULT`（`app/service/heat_control.h:40`），不再新增命令。
- `heat_output_t.fault_active` 语义保持为“控制层故障锁存”。

- [ ] **Step 1: 在 `heat_control_test.c` 增加失败测试**

在 `main()` 末尾（打印结果之前）追加：

```c
    /* 12. 间歇失败：有效读数必须清零失败计数 */
    {
        heat_control_cfg_t c_ = default_cfg();
        heat_control_init(&c_);
        send_status(HEAT_STATUS_RUNNING);
        step(25.0f, &out);
        for (int k = 0; k < 4; k++) {
            heat_cmd_t f = {.type = HEAT_CMD_NTC_READ_FAIL};
            heat_control_send(&f);
            heat_control_step(500, 0.0f, false, &out);
            step(25.0f, &out);
            CHECK(out.status == HEAT_STATUS_RUNNING, "intermittent fail must not stop");
            CHECK(!out.fault_active, "intermittent fail must not latch fault");
        }
    }
    /* 13. 故障锁存：未 CLEAR_FAULT 前禁止重新启动 */
    {
        heat_control_cfg_t c_ = default_cfg();
        heat_control_init(&c_);
        send_status(HEAT_STATUS_RUNNING);
        step(25.0f, &out);
        for (int k = 0; k < 3; k++) {
            heat_cmd_t f = {.type = HEAT_CMD_NTC_READ_FAIL};
            heat_control_send(&f);
            heat_control_step(500, 0.0f, false, &out);
        }
        CHECK(out.status == HEAT_STATUS_STOP && out.fault_active, "3 fails must latch fault");
        send_status(HEAT_STATUS_RUNNING);
        step(25.0f, &out);
        CHECK(out.status == HEAT_STATUS_STOP, "running must be rejected while fault latched");
        heat_cmd_t clr = {.type = HEAT_CMD_CLEAR_FAULT};
        heat_control_send(&clr);
        step(25.0f, &out);
        CHECK(!out.fault_active, "clear fault must unlatch");
        send_status(HEAT_STATUS_RUNNING);
        step(25.0f, &out);
        CHECK(out.status == HEAT_STATUS_RUNNING && out.power_percent > 0, "restart after clear");
    }
```

- [ ] **Step 2: 运行确认失败**

Run: `cd tests/host && bash run.sh`
Expected: 用例 12 失败（`intermittent fail must not stop`）。

- [ ] **Step 3: 修改控制层**

`app/service/heat_control.c`：
- `apply_cmd` 的 `HEAT_CMD_SET_STATUS` else 分支开头加 `if (s_ctl.fault_active) { break; }`。
- `heat_control_step()` 中 `while (queue_pop(&cmd)) { apply_cmd(&cmd, &o); }` 之后加：
  ```c
  if (temp_valid) {
      s_ctl.ntc_fail_count = 0;
  }
  ```
- `HEAT_CMD_CLEAR_FAULT` 分支保持不变（清零 `fault_active` 与 `ntc_fail_count`）。

- [ ] **Step 4: 修改服务层**

`app/app_config.h` 增加 `#define HEAT_NTC_RECOVER_COUNT 5`。

`app/service/heat_service.c` `heat_control_task()`：
- 增加局部 `uint8_t valid_after_fault = 0;`。
- `apply_output(&out)` 之后加：
  ```c
  if (out.fault_active) {
      if (temp_ok && ++valid_after_fault >= HEAT_NTC_RECOVER_COUNT) {
          valid_after_fault = 0;
          heat_cmd_t cc = {.type = HEAT_CMD_CLEAR_FAULT};
          (void)post_cmd(&cc);
      }
  } else {
      valid_after_fault = 0;
  }
  ```
- 删除原第 152-155 行 `if (ntc_fault) { bsp_ntc_clear_fault(); }`（BSP 层在下一次有效读数时会自行清除，控制层改由连续有效读数 + CLEAR_FAULT 恢复）。

- [ ] **Step 5: 运行测试与构建**

Run: `cd tests/host && bash run.sh`
Expected: 全部通过（用例 8 仍应通过，建议顺带加 `CHECK(out.fault_active, ...)`）。
Run: `cmake --build build/Debug && cmake --build build/DebugLog`
Expected: 零警告。

- [ ] **Step 6: 提交（仅在用户明确授权后）**

```bash
git add app/service/heat_control.c app/service/heat_service.c app/app_config.h tests/host/heat_control_test.c
git commit -m "fix: reset NTC fail count on valid read and require clear-fault before restart"
```

---

## Task 5: 初始化顺序拆分与返回值检查（P0-4）

**Files:**
- Modify: `app/service/key_service.h/.c`
- Modify: `app/service/heat_service.h/.c`
- Modify: `app/service/ble_service.h/.c`
- Modify: `components/protocol/modbus_slave.h/.c`
- Modify: `app/app_main.c:267-292`
- Modify: `tests/host/modbus_test.c`

**Interfaces:**
- `bool protocol_init(void);`（原 `void`）
- `bool key_service_init(void);`（原 `void`）与新增 `bool key_service_start(void);`
- `bool heat_task_init(void);`（保留）与新增 `bool heat_task_start(void);`
- `bool ble_service_start(void);`（替代原 `void ble_service_init(void)`）

- [ ] **Step 1: 写失败测试（协议初始化返回值）**

`tests/host/modbus_test.c` 顶部 `protocol_init();` 改为：

```c
    if (!protocol_init()) { printf("  FAIL protocol_init returned false\n"); fail = 1; }
```

- [ ] **Step 2: 修改协议初始化签名**

`components/protocol/modbus_slave.h`：`void protocol_init(void);` → `bool protocol_init(void);`。
`components/protocol/modbus_slave.c`：

```c
bool protocol_init(void) {
    if (g_reg_mutex == NULL) {
        const osMutexAttr_t attr = {
            .name = "reg_mtx", .attr_bits = osMutexRecursive,
            .cb_mem = &g_reg_mutex_mem, .cb_size = sizeof(g_reg_mutex_mem),
        };
        g_reg_mutex = osMutexNew(&attr);
    }
    return g_reg_mutex != NULL;
}
```

- [ ] **Step 3: 拆分三个服务的 init/start**

`app/service/key_service.c`：
- `bool key_service_init(void)`：只构造 `bsp_key_config_t` 并调用 `bsp_key_init(&cfg)`，返回 `== BSP_OK`；删除线程创建。
- 新增 `bool key_service_start(void)`：构造 `osThreadAttr_t attr` 并 `return osThreadNew(key_scan_task, NULL, &attr) != NULL;`。

`app/service/heat_service.c`：
- `bool heat_task_init(void)`：保留资源创建、`heat_indicator_init()`、`heat_control_init()`，删除末尾线程创建与 `destroy_resources()` 调用，成功 `return true;`。
- 新增 `bool heat_task_start(void)`：构造 `osThreadAttr_t attr`，`if (!osThreadNew(heat_control_task, NULL, &attr)) { destroy_resources(); return false; } return true;`。

`app/service/ble_service.c`：
- 将 `void ble_service_init(void)` 改为 `bool ble_service_start(void)`，末尾 `return osThreadNew(ble_task, NULL, &attr) != NULL;`。
- `app/service/ble_service.h` 同步声明。

- [ ] **Step 4: 重排 `app/app_main.c` 的 `task_init()`**

```c
void task_init(void) {
    if (!bsp_all_init()) {
        bsp_led_set_mode(BSP_LED_B, BSP_LED_MODE_ON, 0);
        return;
    }
    LOG_SET_WRITER(log_writer_to_bt401);

    if (!protocol_init() || !key_service_init() || !heat_task_init()) {
        bsp_led_set_mode(BSP_LED_B, BSP_LED_MODE_ON, 0);
        return;
    }

    key_service_set_handler(on_key_event);
    ble_service_set_frame_handler(on_ble_frame);
    heat_service_set_state_handler(on_heat_state);
    heat_service_set_upload_handler(on_heat_upload);
    protocol_set_tx(port_bt401_tx);
    protocol_set_rtc_writer(port_rtc_set_utc);
    protocol_register_write_callback(on_reg_write);
    protocol_register_read_callback(on_reg_read);

    if (!heat_task_start() || !key_service_start() || !ble_service_start()) {
        bsp_led_set_mode(BSP_LED_B, BSP_LED_MODE_ON, 0);
        return;
    }
}
```

（`on_reg_write` 的签名在 Task 10 改为返回 bool；本 Task 先保持 `void`，Task 10 再改。）

- [ ] **Step 5: 运行测试与三套构建**

Run: `cd tests/host && bash run.sh`；Expected: 全通过。
Run: `cmake --build build/Debug && cmake --build build/DebugLog && cmake --build build/Release`；Expected: 零警告。

- [ ] **Step 6: 真机验证（需硬件）**

冷启动 100 次（或复位 100 次），确认无丢首帧、无丢按键、无死机；DebugLog 下首条日志正常输出。

- [ ] **Step 7: 提交（仅在用户明确授权后）**

```bash
git add app/service/key_service.h app/service/key_service.c app/service/heat_service.h app/service/heat_service.c app/service/ble_service.h app/service/ble_service.c components/protocol/modbus_slave.h components/protocol/modbus_slave.c app/app_main.c tests/host/modbus_test.c
git commit -m "fix: register callbacks and ports before creating tasks"
```

---

## Task 6: 节拍改由控制任务计时 + 去重状态上报（P0-5）

**Files:**
- Modify: `app/service/heat_service.c:25-56,166-207,270-291`
- Modify: `app/app_main.c:256-265`
- Modify: `tests/host/heat_control_test.c`

**Interfaces:**
- `heat_runtime_t` 删除 `osTimerId_t tick_timer`，新增 `uint32_t last_tick_ms`。
- `heat_service.c` 不再创建/启停 1 Hz 定时器；`heat_status_set()` 只投递命令。
- `on_heat_state()` 只写日志，不再调用 `protocol_upload_heating_status()`（上传统一由 `upload_cb`）。

- [ ] **Step 1: 增加失败测试（到期后额外 tick 不再改变状态）**

在 `heat_control_test.c` 追加用例 14：

```c
    /* 14. 定时到期后继续 tick：必须保持 STOP、remain=0、power=0 */
    {
        heat_control_cfg_t c_ = default_cfg();
        heat_control_init(&c_);
        send_timer(1);
        send_status(HEAT_STATUS_RUNNING);
        step(25.0f, &out);
        for (int i = 0; i < 61; i++) { send_tick(); heat_control_step(0, 25.0f, true, &out); }
        for (int i = 0; i < 10; i++) {
            send_tick();
            step(25.0f, &out);
            CHECK(out.status == HEAT_STATUS_STOP, "must stay STOP after expiry");
            CHECK(out.remain_sec == 0 && out.power_percent == 0, "no output after expiry");
        }
    }
```

- [ ] **Step 2: 运行测试（本用例应已通过，用于锁住行为）**

Run: `cd tests/host && bash run.sh`；Expected: 通过（如果失败说明状态机回归）。

- [ ] **Step 3: 修改 `heat_service.c` 去除 tick 定时器**

- 删除 `tick_timer_cb()`、`StaticTimer_t s_tick_timer_cb`、`s_rt.tick_timer` 相关创建/销毁/启停代码。
- `create_resources()` 只创建队列和互斥量，返回 `(s_rt.cmd_queue != NULL) && (s_rt.mutex != NULL)`。
- `destroy_resources()` 只置空 `cmd_queue` 与 `mutex`。
- `heat_status_set()` 删除 `if (s_rt.tick_timer) {...}` 整段，投递命令成功即 `return true;`。
- `heat_control_task()` 开头初始化 `s_rt.last_tick_ms = osKernelGetTickCount();` 与局部 `HeatStatus prev_status = HEAT_STATUS_STOP;`；循环中在采样后、`heat_control_step()` 前插入（状态从 STOP 进入 RUNNING 的首个周期重置基准，避免首个 tick 提前）：
  ```c
  uint32_t now_ms = osKernelGetTickCount();
  heat_state_t snap;
  heat_control_snapshot(&snap);
  if (snap.status == HEAT_STATUS_RUNNING) {
      if (prev_status != HEAT_STATUS_RUNNING) {
          s_rt.last_tick_ms = now_ms;
      } else if ((uint32_t)(now_ms - s_rt.last_tick_ms) >= 1000U) {
          s_rt.last_tick_ms += 1000U;
          heat_cmd_t tc = {.type = HEAT_CMD_TICK_1S};
          (void)post_cmd(&tc);
      }
  } else {
      s_rt.last_tick_ms = now_ms;
  }
  prev_status = snap.status;
  ```
- `heat_service.c` 顶部 `#include "FreeRTOS.h"` 若仍需要静态分配类型则保留。

- [ ] **Step 4: 去除重复上报**

`app/app_main.c` `on_heat_state()` 删除 `protocol_upload_heating_status();` 一行，仅保留日志输出；`on_heat_upload()` 保持不变。

- [ ] **Step 5: 运行测试与构建**

Run: `cd tests/host && bash run.sh`；Expected: 全通过。
Run: `cmake --build build/Debug && cmake --build build/DebugLog && cmake --build build/Release`；Expected: 零警告。

- [ ] **Step 6: 真机验证（需硬件）**

设置 1 分钟定时并启动加热：到点后确认 `tick` 不再投递（可在 DebugLog 临时打点验证 10 s 内无 TICK 命令）、状态只上报一帧；重新启动后计时正常。

- [ ] **Step 7: 提交（仅在用户明确授权后）**

```bash
git add app/service/heat_service.c app/app_main.c tests/host/heat_control_test.c
git commit -m "fix: derive 1s tick in control task and remove duplicate status upload"
```

---

## Task 7: RTC 初始化与写入全部超时化（P1-1）

**Files:**
- Modify: `bsp/bsp_rtc.c:61-105,152-167`

**Interfaces:**
- 公共 API 不变；内部新增 `static bool rtc_wait_set(volatile uint32_t* reg, uint32_t mask, uint32_t timeout_ms)`。
- 失败时 `bsp_rtc_init()` 返回 `BSP_ERR_HW`/`BSP_ERR_TIMEOUT`，`bsp_rtc_set_utc()` 返回 `BSP_ERR_TIMEOUT`。

- [ ] **Step 1: 增加超时辅助函数与常量**

`bsp/bsp_rtc.c` 顶部增加：

```c
#define RTC_LSE_READY_TIMEOUT_MS 3000U
#define RTC_LSI_READY_TIMEOUT_MS 100U
#define RTC_FLAG_TIMEOUT_MS 100U

static bool rtc_wait_set(volatile uint32_t* reg, uint32_t mask, uint32_t timeout_ms) {
    uint32_t start = HAL_GetTick();
    while ((*reg & mask) == 0U) {
        if ((HAL_GetTick() - start) >= timeout_ms) {
            return false;
        }
    }
    return true;
}
```

- [ ] **Step 2: 替换 LSE/LSI/RSF/RTOFF/CNF 忙等**

`bsp_rtc_init()`：
- LSE 等待改为 `uint32_t start = HAL_GetTick(); while (__HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) == RESET) { if ((HAL_GetTick() - start) >= RTC_LSE_READY_TIMEOUT_MS) break; }`；若仍 `RESET` 再启用 LSI，并用 `RTC_LSI_READY_TIMEOUT_MS` 同样等待；仍失败 `return BSP_ERR_HW;`。
- 两处 RSF 等待改为 `if (!rtc_wait_set(&RTC->CRL, RTC_CRL_RSF, RTC_FLAG_TIMEOUT_MS)) { return BSP_ERR_HW; }`。
- RTOFF 等待改为 `if (!rtc_wait_set(&RTC->CRL, RTC_CRL_RTOFF, RTC_FLAG_TIMEOUT_MS)) { return BSP_ERR_HW; }`。
- 删除原 `timeout = 0xFFFF; while (...) ;` 轮询代码。

`bsp_rtc_set_utc()`：
- `SET_BIT(RTC->CRL, RTC_CRL_CNF);` 后 `if (!rtc_wait_set(&RTC->CRL, RTC_CRL_CNF, RTC_FLAG_TIMEOUT_MS)) { return BSP_ERR_TIMEOUT; }`。
- 写 `rtc_write_cnt(c); CLEAR_BIT(...);` 后 `if (!rtc_wait_set(&RTC->CRL, RTC_CRL_RTOFF, RTC_FLAG_TIMEOUT_MS)) { return BSP_ERR_TIMEOUT; }`。

- [ ] **Step 3: 构建与静态检查**

Run: `cmake --build build/Debug && cmake --build build/DebugLog && cmake --build build/Release`；Expected: 零警告。
用 `grep -n "while" bsp/bsp_rtc.c` 复核：不再存在无界 `while`。

- [ ] **Step 4: 真机验证（需硬件）**

装 LSE 的板子冷启动 ≤3 s 完成初始化且 `bsp_rtc_get_utc()` 每秒 +1；拔掉/不起振 LSE 时能退回 LSI 并正常启动；人为让 RTC 不计数时启动不会死等（返回 `BSP_ERR_HW`，进入蓝灯故障指示）。

- [ ] **Step 5: 提交（仅在用户明确授权后）**

```bash
git add bsp/bsp_rtc.c
git commit -m "fix: bound RTC startup and register waits with millisecond timeouts"
```

---

## Task 8: LED 并发保护 + 蜂鸣器单一归属（P1-2）

**Files:**
- Modify: `bsp/bsp_led.c:67-109`
- Modify: `app/service/heat_control.h:33-41`
- Modify: `app/service/heat_control.c:80-156`
- Modify: `app/service/heat_service.c:299-325`
- Modify: `tests/host/heat_control_test.c`

**Interfaces:**
- `heat_cmd_type_t` 末尾新增 `HEAT_CMD_BEEP`（放在 `HEAT_CMD_CLEAR_FAULT` 之后，避免改变既有枚举值）。
- `heat_indicator_beep()` 只允许加热任务（`apply_output`）调用；`heat_level_up/down` 改为投递 `HEAT_CMD_BEEP`。

- [ ] **Step 1: 写失败测试（`HEAT_CMD_BEEP`）**

在 `heat_control_test.c` 追加用例 15：

```c
    /* 15. 边界提示音通过控制命令产生一次 buzzer_beep 脉冲 */
    {
        heat_control_cfg_t c_ = default_cfg();
        heat_control_init(&c_);
        heat_cmd_t b = {.type = HEAT_CMD_BEEP};
        heat_control_send(&b);
        step(25.0f, &out);
        CHECK(out.buzzer_beep, "HEAT_CMD_BEEP must request beep");
        step(25.0f, &out);
        CHECK(!out.buzzer_beep, "beep must be one-shot");
    }
```

- [ ] **Step 2: 运行确认编译失败（`HEAT_CMD_BEEP` 未定义）**

Run: `cd tests/host && bash run.sh`
Expected: `heat_control_test.c` 编译报错 `HEAT_CMD_BEEP undeclared`。

- [ ] **Step 3: 实现命令与控制层处理**

`app/service/heat_control.h`：枚举末尾加 `HEAT_CMD_BEEP,`。
`app/service/heat_control.c` `apply_cmd()` 增加：

```c
    case HEAT_CMD_BEEP:
        out->buzzer_beep = true;
        break;
```

`app/service/heat_service.c`：
- `heat_level_up()` / `heat_level_down()` 中边界 `heat_indicator_beep(HEAT_BUZZER_BEEP_COUNT * 100U);` 替换为：
  ```c
  heat_cmd_t b = {.type = HEAT_CMD_BEEP};
  (void)post_cmd(&b);
  ```
  （调用点已在 `heat_service.c` 内，可直接访问 `post_cmd`）。

- [ ] **Step 4: LED 临界区保护**

`bsp/bsp_led.c` 顶部加：

```c
static uint32_t led_critical_enter(void) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    return primask;
}
static void led_critical_exit(uint32_t primask) {
    __set_PRIMASK(primask);
}
```

- `bsp_led_set_mode()`、`bsp_led_is_on()`、`bsp_led_poll()` 在参数检查通过后 `uint32_t pm = led_critical_enter(); ... led_critical_exit(pm);` 包住状态读写与 `led_hw_write`；`bsp_led_init/deinit` 仍在调度器启动前/停止时调用，可不加。
- 注意 `bsp_led_poll()` 的 `for` 循环与状态翻转全部位于临界区内（代码短，可接受）。

- [ ] **Step 5: 运行测试与三套构建**

Run: `cd tests/host && bash run.sh`；Expected: 全通过。
Run: `cmake --build build/Debug && cmake --build build/DebugLog && cmake --build build/Release`；Expected: 零警告。

- [ ] **Step 6: 提交（仅在用户明确授权后）**

```bash
git add bsp/bsp_led.c app/service/heat_control.h app/service/heat_control.c app/service/heat_service.c tests/host/heat_control_test.c
git commit -m "fix: serialize LED state updates and route beeps through heat task"
```

---

## Task 9: 按键事件异步任务（P1-3）

**Files:**
- Create: `app/app_event.h`
- Create: `app/app_event.c`
- Modify: `app/app_config.h:24-41`
- Modify: `app/app_main.c`（task_init）
- Modify: `CMakeLists.txt`（PROJECT_SOURCES 增加 `app/app_event.c`）

**Interfaces:**
- `typedef void (*app_key_handler_t)(uint8_t key_id, key_event_t event);`
- `bool app_event_init(app_key_handler_t handler);`
- `bool app_event_start(void);`
- `void app_event_post_key(uint8_t key_id, key_event_t event);`（与 `key_event_cb_t` 签名兼容，可直接注册给 `key_service_set_handler`）

- [ ] **Step 1: 新建 `app/app_event.h`**

```c
#ifndef APP_EVENT_H
#define APP_EVENT_H

#include <stdbool.h>
#include <stdint.h>

#include "key_service.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*app_key_handler_t)(uint8_t key_id, key_event_t event);

bool app_event_init(app_key_handler_t handler);
bool app_event_start(void);
void app_event_post_key(uint8_t key_id, key_event_t event);

#ifdef __cplusplus
}
#endif

#endif /* APP_EVENT_H */
```

- [ ] **Step 2: 新建 `app/app_event.c`**

包含 `"app_event.h"`、`"FreeRTOS.h"`、`"app_config.h"`、`"cmsis_os2.h"`、`<string.h>`。实现要点：

```c
typedef struct {
    uint8_t key_id;
    key_event_t event;
} app_key_msg_t;

static osMessageQueueId_t s_event_queue;
static StaticQueue_t s_queue_cb;
static uint8_t s_queue_buf[APP_EVENT_QUEUE_LEN * sizeof(app_key_msg_t)];
static StaticTask_t s_task_tcb;
static StackType_t s_task_stack[TASK_APP_EVENT_STACK / sizeof(StackType_t)];
static app_key_handler_t s_handler;
```

- `app_event_init(handler)`：保存 handler；用 `osMessageQueueNew(APP_EVENT_QUEUE_LEN, sizeof(app_key_msg_t), &qattr)` 创建静态队列（`cb_mem=&s_queue_cb`、`mq_mem=s_queue_buf`、`mq_size=sizeof(s_queue_buf)`）；返回 `s_event_queue != NULL`。
- `app_event_post_key(key_id, event)`：队列为空指针直接返回；构造消息，`(void)osMessageQueuePut(s_event_queue, &msg, 0, 0);`（零超时，绝不阻塞按键扫描任务）。
- `static void app_event_task(void* arg)`：循环 `osMessageQueueGet(s_event_queue, &msg, NULL, osWaitForever)`；取到后 `if (s_handler) { s_handler(msg.key_id, msg.event); }`。
- `app_event_start()`：静态 `osThreadAttr_t`（`name=TASK_APP_EVENT_NAME`、`cb_mem=&s_task_tcb`、`stack_mem=s_task_stack`、`stack_size=sizeof(s_task_stack)`、`priority=(osPriority_t)TASK_APP_EVENT_PRIORITY`）；返回 `osThreadNew(app_event_task, NULL, &attr) != NULL`。

`app/app_config.h` 增加：

```c
#define TASK_APP_EVENT_NAME "app_evt"
#define TASK_APP_EVENT_STACK 512
#define TASK_APP_EVENT_PRIORITY TASK_PRIO_EVT
#define APP_EVENT_QUEUE_LEN 8
```

- [ ] **Step 3: 接入 `app/app_main.c`**

- 包含 `"app_event.h"`。
- `task_init()` 中：`if (!app_event_init(on_key_event)) { 故障灯; return; }`；将 `key_service_set_handler(on_key_event)` 改为 `key_service_set_handler(app_event_post_key)`。
- 任务启动顺序：`if (!heat_task_start() || !app_event_start() || !key_service_start() || !ble_service_start()) { 故障灯; return; }`（与 Task 5 的初始化代码合并，保持先回调后任务）。

- [ ] **Step 4: 更新 `CMakeLists.txt`**

在 `PROJECT_SOURCES` 的 Service sources 区域加入 `app/app_event.c`。

- [ ] **Step 5: 构建与回归**

Run: `cd tests/host && bash run.sh`；Expected: 全通过。
Run: `cmake --build build/Debug && cmake --build build/DebugLog && cmake --build build/Release`；Expected: 零警告。

- [ ] **Step 6: 真机验证（需硬件）**

快速连按音乐/加热键，同时 BLE 持续收发：按键响应不因 UART 发送延迟；按键扫描周期保持 20 ms 节拍。

- [ ] **Step 7: 提交（仅在用户明确授权后）**

```bash
git add app/app_event.h app/app_event.c app/app_config.h app/app_main.c CMakeLists.txt
git commit -m "fix: dispatch key events asynchronously to avoid blocking key scan"
```

---

## Task 10: Modbus 帧长校验、UTC 规则与写回调结果（P1-4）

**Files:**
- Modify: `components/protocol/modbus_slave.h:27-63`
- Modify: `components/protocol/modbus_slave.c:153-206,256-348,410-508,537-570`
- Modify: `app/app_main.c:207-226`
- Modify: `tests/host/modbus_test.c`

**Interfaces:**
- `ProtocolResult` 末尾新增 `PROTOCOL_ERR_DEVICE_FAILURE,`
- `typedef bool (*RegisterWriteCallback)(RegisterID reg, uint16_t value);`（`false` 表示应用层拒绝/失败）
- `app_main.c` 的 `on_reg_write` 改为 `static bool on_reg_write(RegisterID reg, uint16_t value)`，返回各 `heat_*_set` 的结果；`REG_POWER_SWITCH` 执行后返回 `true`，`default` 返回 `true`。

- [ ] **Step 1: 更新 `tests/host/modbus_test.c` 写回调并增加失败用例**

- 将 `wr_cb` 改为：
  ```c
  static bool g_reject_write = false;
  static bool wr_cb(RegisterID reg, uint16_t v) {
      if (g_reject_write) { return false; }
      g_regs[reg] = v;
      return true;
  }
  ```
- 追加用例（放在现有 10 个用例之后、打印结果之前）：

```c
    /* 11. 0x03 尾部多 1 字节必须拒绝 */
    {
        uint8_t f[16]; uint16_t n;
        build_frame(f, &n, 0x01, 0x03, REG_HEATING_STATUS, 3); /* 8 字节，CRC 在 f[6..7] */
        f[6] = 0x00; /* 在 CRC 前追加 1 字节垃圾数据：载荷变 7 字节 */
        uint16_t crc = _calc_check_value(f, 7);
        f[7] = (uint8_t)(crc & 0xff); f[8] = (uint8_t)((crc >> 8) & 0xff);
        r = protocol_process_frame(f, 9, resp, &resp_len);
        if (r != PROTOCOL_ERR_INVALID_FRAME) { printf("  FAIL extra byte 03\n"); fail = 1; }
    }
    /* 12. 只写 UTC 低位（单寄存器写）必须拒绝 */
    {
        build_frame(req, &reqlen, 0x01, 0x06, REG_UTC_TIMESTAMP_LOW, 0x1234);
        r = protocol_process_frame(req, reqlen, resp, &resp_len);
        if (r != PROTOCOL_ERR_INVALID_VALUE) { printf("  FAIL utc low single\n"); fail = 1; }
    }
    /* 13. 0x10 从 UTC 低位起写 2 个寄存器必须拒绝 */
    {
        uint8_t f[16] = {0x01, 0x10, 0x00, REG_UTC_TIMESTAMP_LOW, 0x00, 0x02, 0x04, 0x12, 0x34, 0x56, 0x78};
        uint16_t crc = _calc_check_value(f, 11);
        f[11] = (uint8_t)(crc & 0xff); f[12] = (uint8_t)((crc >> 8) & 0xff);
        r = protocol_process_frame(f, 13, resp, &resp_len);
        if (r != PROTOCOL_ERR_INVALID_VALUE) { printf("  FAIL utc low multi\n"); fail = 1; }
    }
    /* 14. 写回调失败：返回设备失败 0x04 且寄存器不被脏写 */
    {
        build_frame(req, &reqlen, 0x01, 0x06, REG_HEATING_LEVEL, 2);
        g_reject_write = true;
        uint16_t before = register_read(REG_HEATING_LEVEL);
        r = protocol_process_frame(req, reqlen, resp, &resp_len);
        g_reject_write = false;
        uint16_t after = register_read(REG_HEATING_LEVEL);
        if (r != PROTOCOL_ERR_DEVICE_FAILURE || resp[1] != (uint8_t)(0x06 | 0x80) || resp[2] != 0x04 || after != before) {
            printf("  FAIL callback reject r=%d resp=%02X %02X reg %u->%u\n", r, resp[1], resp[2], before, after);
            fail = 1;
        }
    }
```

- [ ] **Step 2: 运行确认失败**

Run: `cd tests/host && bash run.sh`
Expected: 编译失败（`wr_cb` 返回类型不匹配 / `PROTOCOL_ERR_DEVICE_FAILURE` 未定义）。

- [ ] **Step 3: 修改协议头与实现**

`components/protocol/modbus_slave.h`：
- 枚举末尾加 `PROTOCOL_ERR_DEVICE_FAILURE,`
- 回调类型改为 `typedef bool (*RegisterWriteCallback)(RegisterID reg, uint16_t value);`，注释补充「返回 false 表示应用层拒绝/失败；协议层回 0x04 异常，且该寄存器保持原值」。

`components/protocol/modbus_slave.c`：
- 增加 `#define MODBUS_EXCEPTION_SLAVE_DEVICE_FAILURE 0x04`。
- `protocol_process_frame()`：
  - `0x03` 分支：`if (len < READ_FRAME_MIN_LEN)` → `if (len != READ_FRAME_MIN_LEN)`。
  - `0x10` 分支：取 `byte_count` 后 `if ((uint16_t)len != (uint16_t)(9U + byte_count)) { result = PROTOCOL_ERR_INVALID_FRAME; break; }`（替换原 `(7 + byte_count) > len`）。
  - 异常码 switch 增加 `case PROTOCOL_ERR_DEVICE_FAILURE: exception_code = MODBUS_EXCEPTION_SLAVE_DEVICE_FAILURE; break;`（放在 `INVALID_VALUE` 附近）。
- `internal_register_write()`：`default:` 分支改为：
  ```c
  uint16_t old = g_registers[reg];
  if (g_write_callback != NULL && !g_write_callback(reg, value)) {
      REG_UNLOCK();
      return PROTOCOL_ERR_DEVICE_FAILURE;
  }
  g_registers[reg] = value;
  (void)old;
  ```
  （可去掉 `old`；核心是先回调、成功后再落寄存器。）
- `handle_write_registers()`：
  - 阶段 1（预验证，不持锁）循环内对 UTC 寄存器：`if (reg == REG_UTC_TIMESTAMP_HIGH || reg == REG_UTC_TIMESTAMP_LOW) { if (!(start == REG_UTC_TIMESTAMP_HIGH && count >= 2)) { return PROTOCOL_ERR_INVALID_VALUE; } bytes_processed += 2; continue; }`。
  - 持锁写入阶段：若 `start == REG_UTC_TIMESTAMP_HIGH && count >= 2` 调 `process_utc_timestamp(start, count, data)`，失败则解锁返回 `PROTOCOL_ERR_INVALID_VALUE`；随后循环中非 UTC 寄存器：先调 `g_write_callback(reg, value)`，若返回 false 则解锁返回 `PROTOCOL_ERR_DEVICE_FAILURE`，成功后再 `g_registers[reg] = value;`；UTC 寄存器跳过。删除原阶段 3（解锁后的回调循环）。
- `process_utc_timestamp()`：先计算 `utc_full`，若 `g_rtc_set_fn != NULL` 先调用；失败直接 `return false;`（不写寄存器）；成功或未注入端口时再写 `g_registers[HIGH/LOW]` 并返回 true。
- `register_batch_write()`：同样改为回调成功后再写 `g_registers[reg]`；回调失败时解锁返回 `PROTOCOL_ERR_DEVICE_FAILURE`。

`app/app_main.c`：
- `static bool on_reg_write(RegisterID reg, uint16_t value)`，各分支 `return heat_status_set(...)` / `return heat_level_set(...)` / `return heat_timer_set(...)`；`REG_POWER_SWITCH` 若 value 非零调用 `do_power_off()` 后 `return true;`；`default: return true;`。

- [ ] **Step 4: 运行测试与三套构建**

Run: `cd tests/host && bash run.sh`；Expected: 全部通过（含新增 11~14）。
Run: `cmake --build build/Debug && cmake --build build/DebugLog && cmake --build build/Release`；Expected: 零警告。

- [ ] **Step 5: 提交（仅在用户明确授权后）**

```bash
git add components/protocol/modbus_slave.h components/protocol/modbus_slave.c app/app_main.c tests/host/modbus_test.c
git commit -m "fix: enforce Modbus frame bounds and propagate write callback failures"
```

---

## Task 11: 独立过温保护与 PID 积分上限（P1-5）

**Files:**
- Modify: `app/app_config.h:51-59`
- Modify: `app/service/heat_control.h:71-83`
- Modify: `app/service/heat_control.c:158-188,210-237`
- Modify: `app/service/heat_service.c:220-235,113-164`
- Modify: `tests/host/heat_control_test.c`

**Interfaces:**
- `heat_control_cfg_t` 末尾新增 `float max_temp_c;`（绝对上限，超过即锁存故障并停机）。
- 新增配置宏：`HEAT_MAX_TEMP_C 70.0f`、`HEAT_OVER_TEMP_HYST_C 5.0f`、`HEAT_PID_INTEGRAL_LIMIT` 由 `30.0f` 改为 `60.0f`。

- [ ] **Step 1: 更新测试默认配置并增加失败用例**

`tests/host/heat_control_test.c`：
- `default_cfg()` 中增加 `c.max_temp_c = 70.0f;` 与 `c.pid_integral_limit = 60.0f;`。
- 追加用例 16：

```c
    /* 16. 独立过温保护：>70°C 立即停机并锁存，清除前禁止重启 */
    {
        heat_control_cfg_t c_ = default_cfg();
        heat_control_init(&c_);
        send_status(HEAT_STATUS_RUNNING);
        step(25.0f, &out);
        step(80.0f, &out);
        CHECK(out.status == HEAT_STATUS_STOP && out.power_percent == 0, "over-temp must stop");
        CHECK(out.fault_active, "over-temp must latch fault");
        send_status(HEAT_STATUS_RUNNING);
        step(50.0f, &out);
        CHECK(out.status == HEAT_STATUS_STOP, "restart rejected while over-temp latched");
        heat_cmd_t clr = {.type = HEAT_CMD_CLEAR_FAULT};
        heat_control_send(&clr);
        step(50.0f, &out);
        CHECK(!out.fault_active, "clear fault after cooling");
        send_status(HEAT_STATUS_RUNNING);
        step(50.0f, &out);
        CHECK(out.status == HEAT_STATUS_RUNNING, "restart allowed after clear");
    }
```

- [ ] **Step 2: 运行确认失败**

Run: `cd tests/host && bash run.sh`
Expected: 编译失败（`max_temp_c` 字段不存在）。

- [ ] **Step 3: 实现过温保护与参数调整**

`app/app_config.h`：
- `#define HEAT_PID_INTEGRAL_LIMIT 60.0f`
- 增加 `#define HEAT_MAX_TEMP_C 70.0f`、`#define HEAT_OVER_TEMP_HYST_C 5.0f`。

`app/service/heat_control.h`：`heat_control_cfg_t` 末尾加 `float max_temp_c;`。

`app/service/heat_control.c`：
- `heat_control_init(NULL)` 默认配置：`s_ctl.cfg.pid_integral_limit = 60.0f; s_ctl.cfg.max_temp_c = 70.0f;`。
- `heat_control_step()`：在消费完命令队列、清零失败计数之后、PID 计算之前加：
  ```c
  if (temp_valid && temperature_c > s_ctl.cfg.max_temp_c) {
      s_ctl.fault_active = true;
      stop_locked();
  }
  ```
  （`stop_locked()` 会清空定时与 PID 并置 STOP；`fault_active` 保持 true。）

`app/service/heat_service.c`：
- `heat_task_init()` 配置：`cfg.pid_integral_limit = HEAT_PID_INTEGRAL_LIMIT;`（已存在）；新增 `cfg.max_temp_c = HEAT_MAX_TEMP_C;`。
- Task 4 的恢复条件改为：
  ```c
  if (out.fault_active) {
      bool cool_enough = temp_ok && temp < (HEAT_MAX_TEMP_C - HEAT_OVER_TEMP_HYST_C);
      if (cool_enough && ++valid_after_fault >= HEAT_NTC_RECOVER_COUNT) {
          valid_after_fault = 0;
          heat_cmd_t cc = {.type = HEAT_CMD_CLEAR_FAULT};
          (void)post_cmd(&cc);
      } else if (!cool_enough) {
          valid_after_fault = 0;
      }
  } else {
      valid_after_fault = 0;
  }
  ```

- [ ] **Step 4: 运行测试与三套构建**

Run: `cd tests/host && bash run.sh`；Expected: 全通过（用例 16 通过，原有用例不受影响）。
Run: `cmake --build build/Debug && cmake --build build/DebugLog && cmake --build build/Release`；Expected: 零警告。

- [ ] **Step 5: 提交（仅在用户明确授权后）**

```bash
git add app/app_config.h app/service/heat_control.h app/service/heat_control.c app/service/heat_service.c tests/host/heat_control_test.c
git commit -m "feat: add independent over-temperature shutdown and raise PID integral limit"
```

---

## Task 12: 默认任务静态化与 FreeRTOS 配置裁剪（P2-1 / P2-2）

**Files:**
- Modify: `Core/Src/freertos.c:48-58`
- Modify: `Core/Inc/FreeRTOSConfig.h:68-80`

**Interfaces:**
- 默认任务改为静态分配（`StaticTask_t` / `StackType_t`），不再从 heap_4 分配 256B 栈与 TCB。
- idle/timer 任务已由 CMSIS-RTOS2 封装层弱符号 `vApplicationGetIdleTaskMemory` / `vApplicationGetTimerTaskMemory` 提供静态内存（`Middlewares/Third_Party/FreeRTOS/Source/CMSIS_RTOS_V2/cmsis_os2.c:2459-2480`），本任务不重复定义。

- [ ] **Step 1: 默认任务静态化**

`Core/Src/freertos.c`：

```c
static StaticTask_t defaultTaskTCB;
static StackType_t defaultTaskStack[128];
const osThreadAttr_t defaultTask_attributes = {
    .name = "defaultTask",
    .cb_mem = &defaultTaskTCB,
    .cb_size = sizeof(defaultTaskTCB),
    .stack_mem = defaultTaskStack,
    .stack_size = sizeof(defaultTaskStack),
    .priority = (osPriority_t)1,
};
```

（`StackType_t` 为 4 字节，128 word = 512 B，与 Task 2 的栈大小一致；若 Task 2 最终实测调整，此处同步。）

- [ ] **Step 2: 裁剪未使用的跟踪与队列注册**

`Core/Inc/FreeRTOSConfig.h`：
- `#define configUSE_TRACE_FACILITY 1` → `0`
- `#define configQUEUE_REGISTRY_SIZE 8` → `0`
- 保持 `configMAX_PRIORITIES 56`（CMSIS 封装 `freertos_os2.h:293` 强校验 `== 56`），注释说明原因。

- [ ] **Step 3: 构建三套 preset 并比较尺寸**

Run: `cmake --build build/Debug && cmake --build build/DebugLog && cmake --build build/Release`
Expected: 零警告。
Run: `arm-none-eabi-size build/Release/LUNAR.elf build/DebugLog/LUNAR.elf`
Expected: Release bss 不高于基线 `10344`（默认任务静态化后 ucHeap 之外 bss 会略增、heap 可后续下调；若 bss 增加，记录增加量与原因），text 不高于基线 `35524` 或仅微增；记录新数值到交付摘要。

- [ ] **Step 4: 真机验证（需硬件）**

DebugLog 下打印 `xPortGetFreeHeapSize()` / `xPortGetMinimumEverFreeHeapSize()`，确认启动后堆余量 ≥ 900 B（默认任务不再占用 heap）且调度器正常启动；连续运行 24 h 无 HardFault。

- [ ] **Step 5: 提交（仅在用户明确授权后）**

```bash
git add Core/Src/freertos.c Core/Inc/FreeRTOSConfig.h
git commit -m "perf: make default task static and trim unused FreeRTOS features"
```

---

## Task 13: AT 解析精确匹配与小清理（P2-4 / P2-5）

**Files:**
- Modify: `components/protocol/at_parser.c:26-50`
- Modify: `app/service/ble_service.c:100-135`
- Create: `tests/host/at_parser_test.c`
- Modify: `tests/host/run.sh`
- Modify: `tests/host/README.md`

**Interfaces:**
- `at_parse_frame()` 签名不变；行为收紧：命令表必须长度与内容完全匹配；`TS+` 系列要求 `len == 5` 且后两位为 ASCII 数字。

- [ ] **Step 1: 写失败测试 `tests/host/at_parser_test.c`**

```c
#include <stdio.h>
#include <string.h>
#include "at_parser.h"

static int g_fail = 0;
#define CHECK(c, m) do { if (!(c)) { printf("  FAIL: %s (line %d)\n", m, __LINE__); g_fail = 1; } } while (0)

static at_parsed_cmd_t parse(const char* s) {
    return at_parse_frame((const uint8_t*)s, (uint16_t)strlen(s)).cmd;
}

int main(void) {
    CHECK(parse("QM+00") == AT_CMD_QM_OFF, "QM+00");
    CHECK(parse("QM+09") == AT_CMD_QM_OFF, "QM+09");
    CHECK(parse("QM+03") == AT_CMD_QM_MUSIC, "QM+03");
    CHECK(parse("TS+00") == AT_CMD_TS_BLINK, "TS+00");
    CHECK(parse("TS+01") == AT_CMD_TS_ON, "TS+01");
    CHECK(parse("TS+99") == AT_CMD_TS_ON, "TS+99");
    CHECK(parse("QM+00X") == AT_CMD_UNKNOWN, "QM+00 trailing junk");
    CHECK(parse("TS+011") == AT_CMD_UNKNOWN, "TS+011 too long");
    CHECK(parse("TS+0A") == AT_CMD_UNKNOWN, "TS+0A non-digit");
    CHECK(parse("TS+") == AT_CMD_UNKNOWN, "TS+ too short");
    CHECK(parse("AB+00") == AT_CMD_UNKNOWN, "unknown");
    printf(g_fail ? "\n== SOME AT TESTS FAILED ==\n" : "\n== ALL AT TESTS PASSED ==\n");
    return g_fail;
}
```

在 `tests/host/run.sh` 加入：

```bash
echo "=== AT 解析回归 ==="
"$CC" $CFLAGS -I"$ROOT/components/protocol" \
    at_parser_test.c "$ROOT/components/protocol/at_parser.c" -o at_parser_test
./at_parser_test
```

- [ ] **Step 2: 运行确认失败**

Run: `cd tests/host && bash run.sh`
Expected: `QM+00 trailing junk`、`TS+011 too long`、`TS+0A non-digit` 等断言失败。

- [ ] **Step 3: 修改 `at_parser.c` 与小清理**

`components/protocol/at_parser.c`：
- 表匹配条件 `if (pat_len <= len && memcmp(...) == 0)` 改为 `if (pat_len == len && memcmp(data, at_cmd_table[i].pattern, pat_len) == 0)`。
- TS 前缀分支改为：
  ```c
  if (len == 5 && data[0] == 'T' && data[1] == 'S' && data[2] == '+' &&
      data[3] >= '0' && data[3] <= '9' && data[4] >= '0' && data[4] <= '9') {
      result.cmd = AT_CMD_TS_ON;
      return result;
  }
  ```
  （`TS+00` 已在表中先匹配为 `AT_CMD_TS_BLINK`。）

`app/service/ble_service.c`：
- 删除 `static bool s_at_blink = false;` 及所有对其赋值的语句（`:101,116,121,125,129` 附近）。
- 修正 `ble_handle_at_frame()` 开头被截断的注释（`:107-110`），改为 `/* 去掉尾部 \r\n 后交给纯解析器 */`。

`tests/host/README.md`：补充 log / ntc / at_parser 套件说明与期望输出。

- [ ] **Step 4: 运行测试与三套构建**

Run: `cd tests/host && bash run.sh`；Expected: 全部套件通过。
Run: `cmake --build build/Debug && cmake --build build/DebugLog && cmake --build build/Release`；Expected: 零警告。

- [ ] **Step 5: 提交（仅在用户明确授权后）**

```bash
git add components/protocol/at_parser.c app/service/ble_service.c tests/host/at_parser_test.c tests/host/run.sh tests/host/README.md
git commit -m "fix: require exact AT command matches and drop unused blink state"
```

---

## 执行顺序与验收清单

1. 顺序：Task 1 → 2 → 3 → 4 → 5 → 6 → 7 → 8 → 9 → 10 → 11 → 12 → 13。Task 5 后 `app_main.c` 的 `task_init` 被 Task 9 继续修改；Task 4 的恢复条件被 Task 11 扩展；各 Task 开工前重新读取相关文件。
2. 每个 Task 结束的固定验收：
   - `cd tests/host && bash run.sh` 全部通过（任务内新增断言全部通过）。
   - `cmake --build build/Debug && cmake --build build/DebugLog && cmake --build build/Release` 零警告。
   - 记录改动文件、影响范围、验证输出；真机验证项标注「待硬件验证」。
3. 整体完成标准：
   - 所有 P0/P1 的自动化用例通过；新增 log/ntc/at_parser 套件接入 `run.sh`。
   - 真机 24 h 长稳：无栈溢出钩子、无 HardFault、无看门狗复位；NTC 稳态不误报；到温后不间歇停热；RTC 走时正常；Modbus 异常帧返回正确异常码。
   - Release 尺寸不劣于基线（`text 35524 / data 96 / bss 10344`），并记录最终数值。

## 已知限制与后续（不在本计划内）

- `configMAX_PRIORITIES` 因 CMSIS-RTOS v2 封装强校验必须保持 56，不能通过降该宏回收 RAM。
- Modbus 多寄存器写在中途回调失败时，之前已成功的寄存器与命令不会回滚（单寄存器写保证不脏写）；如需原子性需引入事务/预检机制，另立计划。
- 真实热模型的 PID 参数整定（阶跃仿真）建议在完成 Task 11 后单独进行，本计划只保证积分上限与过温安全兜底。
