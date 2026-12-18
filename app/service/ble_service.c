/**
 * @file ble_service.c
 * @brief BLE服务：帧分发 + AT命令 (CMSIS-RTOS v2)
 * @version 4.1
 */

#include "ble_service.h"
/* 静态分配类型（StaticTask_t / StaticQueue_t / StaticSemaphore_t / StaticTimer_t）
 * 定义在 FreeRTOS.h 中，CMSIS-RTOS2 头文件不转出。 */
#include "FreeRTOS.h"

#include "app_config.h"
#include "log.h"
#include "app_handles.h"
#include "bsp_bt401.h"
#include "bt401_framer.h"
#include "at_parser.h"
#include "bsp_led.h"

#include <string.h>

#ifndef AT_BT_NAME
#define AT_BT_NAME "LUNAR"
#endif
#ifndef AT_BLE_NAME
#define AT_BLE_NAME "LUNAR_BLE"
#endif

/* 无帧时的等待上限：给喂狗留出节拍，也让统计日志有机会输出 */
#define BLE_RX_WAIT_MS 1000U

/* Modbus 候选半帧空闲超过该值即放弃，避免吞掉随后到达的 AT 行；字节时间 87 µs@115200 */
#define BT401_RX_IDLE_TIMEOUT_MS 50U

/* 帧统计仅用于周期性诊断日志；日志关闭时整块剔除，避免只写不读的死变量 */
#if LOG_IS_ENABLED
typedef struct {
    uint32_t total, modbus, at;
} frame_stats_t;

static frame_stats_t s_stats;
#endif

static ble_frame_cb_t s_frame_cb = NULL;

void ble_service_set_frame_handler(ble_frame_cb_t cb) {
    s_frame_cb = cb;
}

/* ---- 静态资源 ---- */
static bt401_framer_t s_framer;
static uint8_t s_rx_chunk[64];
static StaticTask_t s_ble_tcb;
static StackType_t s_ble_stack[TASK_BLE_STACK / sizeof(StackType_t)];

static void on_framer_frame(void* ctx, bt401_frame_type_t type, const uint8_t* data, uint16_t len) {
    (void)ctx;
    bool is_modbus = (type == BT401_FRAME_MODBUS);
#if LOG_IS_ENABLED
    s_stats.total++;
    if (is_modbus) {
        s_stats.modbus++;
    } else {
        s_stats.at++;
    }
#endif
    if (s_frame_cb) {
        s_frame_cb(data, len, is_modbus);
    }
}

/* ---- BLE帧处理任务 ---- */
static void ble_task(void* arg) {
    (void)arg;
    bt401_framer_init(&s_framer);
    bt_start();
    for (;;) {
#ifdef HAL_IWDG_MODULE_ENABLED
        HAL_IWDG_Refresh(&hiwdg);
#endif
        if (bsp_bt401_wait_data(BLE_RX_WAIT_MS)) {
            uint16_t n;
            while ((n = bsp_bt401_read_bytes(s_rx_chunk, (uint16_t)sizeof(s_rx_chunk))) > 0) {
                bt401_framer_feed(&s_framer, s_rx_chunk, n, osKernelGetTickCount(), on_framer_frame, NULL);
            }
        }
        bt401_framer_timeout(&s_framer, osKernelGetTickCount(), BT401_RX_IDLE_TIMEOUT_MS, on_framer_frame, NULL);
#if LOG_IS_ENABLED
        if ((s_stats.total % 60000) == 59999) {
            uint32_t unknown = s_framer.noise_bytes + s_framer.bad_at + s_framer.bad_modbus;
            LOG_PRINTF("BLE: F=%lu M=%lu A=%lu U=%lu Ov=%lu Dp=%lu Free=%u\r\n", s_stats.total, s_stats.modbus,
                       s_stats.at, unknown, bsp_bt401_get_overrun(), bsp_bt401_get_tx_drop(),
                       osThreadGetStackSpace(osThreadGetId()));
        }
#endif
    }
}

/* AT 命令执行（原在 at_parser.c，含硬件操作，属 BSP 职责，不应留在 protocol 层） */

void ble_handle_at_frame(const uint8_t* data, uint16_t len) {
    if (!data || len < 4) {
        return;
    }
    /* 去掉尾部 \r\n 后交给纯解析器 */
    at_parse_result_t r = at_parse_frame(data, (uint16_t)(len - 2));

    switch (r.cmd) {
    case AT_CMD_QM_OFF:
        bsp_led_set_mode(BSP_LED_BT, BSP_LED_MODE_OFF, 0);
        bsp_led_set_mode(BSP_LED_MUSIC, BSP_LED_MODE_OFF, 0);
        break;
    case AT_CMD_QM_MUSIC:
        bsp_led_set_mode(BSP_LED_MUSIC, BSP_LED_MODE_ON, 0);
        bsp_led_set_mode(BSP_LED_BT, BSP_LED_MODE_OFF, 0);
        break;
    case AT_CMD_TS_BLINK:
        bsp_led_set_mode(BSP_LED_BT, BSP_LED_MODE_BLINK, 500);
        break;
    case AT_CMD_TS_ON:
        bsp_led_set_mode(BSP_LED_BT, BSP_LED_MODE_ON, 0);
        break;
    default:
        break;
    }
}

/* ---- AT命令接口 ---- */
/* 固定命令直接用静态字面量发送，避免在按键等小栈任务上叠加格式化缓冲 */
static void ble_send_text(const char* s) {
    (void)bsp_bt401_send((const uint8_t*)s, (uint16_t)strlen(s));
}

void bt_start(void) {
    ble_send_text("AT+BD" AT_BT_NAME "\r\n");
    osDelay(100);
    ble_send_text("AT+BM" AT_BLE_NAME "\r\n");
    osDelay(100);
    ble_send_text("AT+CG01\r\n");
    osDelay(50);
    ble_send_text("AT+CK00\r\n");
    osDelay(50);
    ble_send_text("AT+B200\r\n");
    osDelay(50);
    ble_send_text("AT+CR00\r\n");
    osDelay(50);
    ble_send_text("AT+CN00\r\n");
    osDelay(50);
    ble_mode(BT_MODE_BT);
    osDelay(50);
}

void music_switch(void) {
    ble_send_text("AT+CB\r\n");
}
void music_next(void) {
    ble_send_text("AT+CC\r\n");
}
void music_prev(void) {
    ble_send_text("AT+CD\r\n");
}

void music_volume_control(volume_dir_t dir) {
    if (dir == VOL_DIR_UP) {
        ble_send_text("AT+CE\r\n");
    }
    if (dir == VOL_DIR_DOWN) {
        ble_send_text("AT+CF\r\n");
    }
}

void music_volume_set(uint8_t vol) {
    if (vol <= 30) {
        char cmd[] = "AT+CA00\r\n";
        cmd[5]        = (char)('0' + vol / 10U);
        cmd[6]        = (char)('0' + vol % 10U);
        ble_send_text(cmd);
    }
}

void ble_mode(bt_mode_t mode) {
    const char* c = NULL;
    switch (mode) {
    case BT_MODE_OFF:
        c = "AT+CM08\r\n";
        bsp_led_set_mode(BSP_LED_BT, BSP_LED_MODE_OFF, 0);
        bsp_led_set_mode(BSP_LED_MUSIC, BSP_LED_MODE_OFF, 0);
        break;
    case BT_MODE_BT:
        c = "AT+CM01\r\n";
        bsp_led_set_mode(BSP_LED_BT, BSP_LED_MODE_ON, 0);
        break;
    case BT_MODE_MUSIC:
        c = "AT+CM04\r\n";
        bsp_led_set_mode(BSP_LED_MUSIC, BSP_LED_MODE_ON, 0);
        break;
    default:
        return;
    }
    ble_send_text(c);
}

void ble_query(void) {
    ble_send_text("AT+QM?\r\n");
    osDelay(50);
    ble_send_text("AT+TS\r\n");
    osDelay(50);
}

bool ble_service_start(void) {
    const osThreadAttr_t attr = {
        .name       = TASK_BLE_NAME,
        .cb_mem     = &s_ble_tcb,
        .cb_size    = sizeof(s_ble_tcb),
        .stack_mem  = s_ble_stack,
        .stack_size = sizeof(s_ble_stack),
        .priority   = (osPriority_t)TASK_BLE_PRIORITY,
    };
    return osThreadNew(ble_task, NULL, &attr) != NULL;
}
