/**
 * @file bt401_framer.c
 * @brief BT401 共享串口字节流的任务侧成帧器（128 B 未消费窗口扫描）
 *
 * 成帧规则（决策 D2）：
 * - Modbus：首字节为 MODBUS_SLAVE_ADDR；功能码 0x03/0x06 定长 8 字节，
 *   0x10 为 9 + byte_count（byte_count 非 0 且总长 ≤ 128）；CRC16 低字节在前。
 * - AT：行首为可打印 ASCII（0x20..0x7E），到 "\r\n" 成行，输出含尾部 CRLF。
 *
 * 首字节消歧：MODBUS_SLAVE_ADDR 是控制字节（0x01），AT 行首只可能是可打印
 * ASCII，因此不依赖串口 IDLE 定时即可区分两类帧。
 * MODBUS_SLAVE_ADDR 必须保持非可打印字节，否则首字节分类规则需同步调整。
 *
 * 失败恢复：Modbus 候选非法/CRC 失败时按 i++ 滑窗重同步，不吞掉后续合法帧；
 * 超长 AT 行进入 at_overflow，丢弃到下一个 CRLF（含）为止。
 */

#include "bt401_framer.h"
#include "crc16.h"
#include "app_config.h"
#include <string.h>

/* 扫描窗口：消费已决字节并回调成帧，返回消费到的索引（等待态停在候选起点）。
 * suppress_until 仅抑制失败候选跨度内嵌套 0x01 的重复 bad_modbus 计数，
 * 不影响解析/恢复路径；它随本次扫描 pass 结束失效（见裁定 R2-1）。 */
static uint16_t framer_scan(bt401_framer_t* f, bt401_frame_cb_t cb, void* ctx) {
    uint16_t len = f->len;
    uint16_t i = 0;
    uint16_t suppress_until = 0;
    uint8_t* buf = f->buf;

    while (i < len) {
        if (f->at_overflow) {
            /* 丢弃超长行剩余部分直到 CRLF；窗口末尾的孤立 \r 保留等待下一块 */
            uint16_t j = i;
            while (j < len) {
                if (buf[j] == '\r') {
                    if (j + 1u < len) {
                        if (buf[j + 1u] == '\n') break; /* 终止符起点 */
                        /* \r 后随非 \n：不是终止符，继续丢弃 */
                    } else {
                        return j; /* 保留这 1 字节，等下一块判断 */
                    }
                }
                j++;
            }
            if (j < len) {
                i = (uint16_t)(j + 2u);
                f->at_overflow = false;
                continue; /* 终止符之后的字节恢复正常扫描 */
            }
            return len; /* 整窗无 CRLF：全部丢弃，仍在丢弃态 */
        }

        uint8_t b = buf[i];
        if (b == MODBUS_SLAVE_ADDR) {
            uint16_t rem = (uint16_t)(len - i);
            if (rem < 2u) break; /* 等功能码 */

            uint8_t func = buf[i + 1u];
            uint16_t frame_len;

            if (func == 0x03u || func == 0x06u) {
                frame_len = 8u;
            } else if (func == 0x10u) {
                if (rem < 7u) break; /* 等 0x10 头收齐以读取 byte_count */
                uint8_t byte_count = buf[i + 6u];
                if (byte_count == 0u || (uint16_t)(9u + byte_count) > BT401_FRAMER_MAX) {
                    if (i >= suppress_until) {
                        f->bad_modbus++;
                        suppress_until = (uint16_t)(i + 7u);
                    }
                    i++;
                    continue;
                }
                frame_len = (uint16_t)(9u + byte_count);
            } else {
                if (i >= suppress_until) {
                    f->bad_modbus++;
                    suppress_until = (uint16_t)(i + 2u);
                }
                i++;
                continue;
            }

            if (rem < frame_len) break; /* 等整帧收齐 */

            uint16_t crc = _calc_check_value(&buf[i], (uint32_t)frame_len - 2u);
            uint16_t recv = (uint16_t)(((uint16_t)buf[i + frame_len - 1u] << 8) |
                                       (uint16_t)buf[i + frame_len - 2u]);
            if (crc != recv) {
                if (i >= suppress_until) {
                    f->bad_modbus++;
                    suppress_until = (uint16_t)(i + frame_len);
                }
                i++; /* 滑窗重同步：失败帧内部仍可能藏着合法帧 */
                continue;
            }
            cb(ctx, BT401_FRAME_MODBUS, &buf[i], frame_len);
            i = (uint16_t)(i + frame_len);
            continue;
        }

        if (b >= 0x20u && b <= 0x7Eu) {
            /* AT 行候选：中间只允许可打印 ASCII 或合法 CRLF 终止符 */
            uint16_t j = i;
            bool bad = false;
            bool complete = false;
            while (j < len) {
                uint8_t c = buf[j];
                if (c >= 0x20u && c <= 0x7Eu) {
                    j++;
                    continue;
                }
                if (c == '\r') {
                    if (j + 1u < len) {
                        if (buf[j + 1u] == '\n') complete = true;
                        else bad = true;
                        break;
                    }
                    break; /* 末尾 \r：等下一块判断是否后随 \n */
                }
                bad = true; /* 孤立 \n、控制字节或 ≥0x80 */
                break;
            }

            if (bad) {
                f->bad_at++;
                i++;
                continue;
            }
            if (complete) {
                uint16_t line_len = (uint16_t)(j + 2u - i);
                if (line_len <= BT401_FRAMER_MAX) {
                    cb(ctx, BT401_FRAME_AT, &buf[i], line_len);
                    i = (uint16_t)(i + line_len);
                } else {
                    f->bad_at++;
                    i = (uint16_t)(j + 2u);
                }
                continue;
            }

            /* 未决：候选已占满整个窗口 → 即使末尾 \r 配对也超出 128 B，进入丢弃态 */
            if ((uint16_t)(len - i) == BT401_FRAMER_MAX) {
                f->bad_at++;
                f->at_overflow = true;
                /* 末尾若是 \r 则保留它等下一块判断 \n，避免吞掉之后的合法行 */
                i = (buf[len - 1u] == '\r') ? (uint16_t)(len - 1u) : len;
            }
            break; /* 等待更多字节 */
        }

        f->noise_bytes++;
        i++;
    }
    return i;
}

/* 扫描并压缩窗口：feed 的每个分块 pass 与 timeout 的重扫共用同一入口 */
static uint16_t framer_scan_compact(bt401_framer_t* f, bt401_frame_cb_t cb, void* ctx) {
    uint16_t consumed = framer_scan(f, cb, ctx);
    if (consumed > 0u) {
        memmove(f->buf, &f->buf[consumed], (size_t)(f->len - consumed));
        f->len = (uint16_t)(f->len - consumed);
    }
    return consumed;
}

void bt401_framer_init(bt401_framer_t* f) {
    if (!f) return;
    memset(f, 0, sizeof(*f));
}

void bt401_framer_feed(bt401_framer_t* f, const uint8_t* data, uint16_t len, uint32_t now_ms,
                       bt401_frame_cb_t cb, void* ctx) {
    if (!f || !cb || (!data && len > 0u)) return;
    if (len == 0u) return; /* 等待态保持，不刷新时标、不扫描 */
    f->last_rx_ms = now_ms;

    /* 输入可能大于 128 B 窗口：每次拷入不超剩余容量，扫描压缩后再拷下一块 */
    uint32_t pos = 0;
    while (pos < len) {
        uint32_t capacity = (uint32_t)BT401_FRAMER_MAX - (uint32_t)f->len;
        if (capacity > 0u) {
            uint32_t left = (uint32_t)len - pos;
            uint32_t take = (left < capacity) ? left : capacity;
            memcpy(&f->buf[f->len], &data[pos], (size_t)take);
            f->len = (uint16_t)(f->len + take);
            pos += take;
        }
        uint16_t consumed = framer_scan_compact(f, cb, ctx);
        if (consumed == 0u && f->len == BT401_FRAMER_MAX) {
            /* 满窗且候选仍在等待（无空间再拷入）时退出，避免死循环 */
            break;
        }
    }
}

void bt401_framer_timeout(bt401_framer_t* f, uint32_t now_ms, uint32_t idle_ms,
                          bt401_frame_cb_t cb, void* ctx) {
    if (!f || !cb || idle_ms == 0u) return;
    if (f->len == 0u || f->buf[0] != MODBUS_SLAVE_ADDR) return;
    /* 无符号差值比较，兼容 32 位毫秒计数回绕 */
    if ((uint32_t)(now_ms - f->last_rx_ms) < idle_ms) return;

    f->bad_modbus++;
    memmove(f->buf, &f->buf[1], (size_t)(f->len - 1u));
    f->len--;
    /* 丢弃首字节后剩余窗口可能含 AT 行或新帧，重扫并回调 */
    (void)framer_scan_compact(f, cb, ctx);
}
