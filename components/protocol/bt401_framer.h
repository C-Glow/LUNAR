/**
 * @file bt401_framer.h
 * @brief BT401 共享串口字节流的任务侧成帧器（128 B 未消费窗口）
 *
 * 首字节消歧：MODBUS_SLAVE_ADDR 是控制字节（0x01），AT 行首只可能是可打印
 * ASCII（0x20..0x7E），因此按首字节即可区分两类帧，不依赖串口 IDLE 定时。
 * MODBUS_SLAVE_ADDR 必须保持非可打印字节。
 *
 * 成帧规则：Modbus 03/06 定长 8 字节，10 为 9+byte_count（byte_count 非 0 且
 * 总长 ≤ 128）且 CRC16 低字节在前；AT 行到 "\r\n" 结束，输出保留尾部 CRLF。
 */

#ifndef BT401_FRAMER_H
#define BT401_FRAMER_H

#include <stdbool.h>
#include <stdint.h>

#define BT401_FRAMER_MAX 128u

typedef enum {
    BT401_FRAME_AT = 0,
    BT401_FRAME_MODBUS = 1,
} bt401_frame_type_t;

/* Modbus 输出含 2 字节 CRC；AT 输出含尾部 \r\n，与旧 ble_handle_at_frame 入参一致 */
typedef void (*bt401_frame_cb_t)(void* ctx, bt401_frame_type_t type, const uint8_t* data, uint16_t len);

typedef struct {
    uint8_t  buf[BT401_FRAMER_MAX];  /* 未消费字节窗口 */
    uint16_t len;                    /* 窗口内有效字节数 */
    uint32_t last_rx_ms;             /* 最近一次 feed(len>0) 的毫秒时标 */
    uint32_t bad_modbus;             /* 功能码/长度/CRC 非法或超时放弃的候选数 */
    uint32_t bad_at;                 /* 含非法字节/超长/溢出丢弃的 AT 候选数 */
    uint32_t noise_bytes;            /* 丢弃的非协议字节数 */
    bool     at_overflow;            /* 正在丢弃超长 AT 行剩余部分直到 \r\n */
} bt401_framer_t;

void bt401_framer_init(bt401_framer_t* f);
void bt401_framer_feed(bt401_framer_t* f, const uint8_t* data, uint16_t len, uint32_t now_ms,
                       bt401_frame_cb_t cb, void* ctx);
void bt401_framer_timeout(bt401_framer_t* f, uint32_t now_ms, uint32_t idle_ms,
                          bt401_frame_cb_t cb, void* ctx);

#endif /* BT401_FRAMER_H */
