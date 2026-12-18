/**
 * @file bsp_bt401.h
 * @brief BT401 蓝牙模块驱动：UART DMA + IDLE 中断，字节环形缓冲 → 任务侧 bt401_framer 成帧
 *
 * TX 由内部互斥量串行化；RX 字节在 ISR 中写入字节环，任务侧非阻塞读取。
 */

#ifndef BSP_BT401_H
#define BSP_BT401_H

#include "bsp_common.h"
#include "stm32f1xx_hal.h"
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 3 个 DMA 缓冲平衡 RAM 占用与吞吐 */
#define BT401_DMA_BUF_SIZE 128
#define BT401_DMA_BUF_COUNT 3
#define BT401_RX_RING_SIZE 256 /* 2 的幂，≥2 个最大 DMA 块，吸收一次突发 */

/** BT401 配置 */
typedef struct {
    UART_HandleTypeDef* huart; /* USART3 */
} bsp_bt401_config_t;

/** 初始化 BT401 模块 */
bsp_status_t bsp_bt401_init(const bsp_bt401_config_t* config);

/** 反初始化，停止 DMA */
void bsp_bt401_deinit(void);

/** 发送原始字节（阻塞）；已由内部互斥量串行化。 */
bsp_status_t bsp_bt401_send(const uint8_t* buf, uint16_t len);

/** 格式化发送，返回实际字节数，<0 表示失败 */
int bsp_bt401_printf(const char* format, ...);

/** 阻塞等待接收数据（信号量），timeout_ms 超时返回 false */
bool bsp_bt401_wait_data(uint32_t timeout_ms);

/** 非阻塞读取最多 max_len 字节；返回实际字节数，0 表示当前为空；不跨上下文并发调用 */
uint16_t bsp_bt401_read_bytes(uint8_t* dst, uint16_t max_len);

/** 接收字节环溢出丢弃的字节数，诊断用 */
uint32_t bsp_bt401_get_overrun(void);

/** 因 TX 互斥超时被丢弃的发送次数 */
uint32_t bsp_bt401_get_tx_drop(void);

#ifdef __cplusplus
}
#endif

#endif /* BSP_BT401_H */
