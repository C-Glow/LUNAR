#ifndef BYTE_RING_H
#define BYTE_RING_H

#include <stdbool.h>
#include <stdint.h>

/*
 * 单生产者/单消费者（SPSC）约定：write 只在 ISR/单生产者调用，
 * read 只在同一消费任务调用；不得跨上下文并发调用。
 *
 * 容量须在 1..32767 之间，使 uint16_t 索引差能表示全部占用字节数。
 */
typedef struct {
    uint8_t* buf;
    uint16_t size;
    volatile uint16_t head;        /* 生产者（ISR）写 */
    volatile uint16_t tail;        /* 消费者（任务）写 */
    volatile uint32_t dropped_bytes;
    volatile uint32_t drop_events;
} byte_ring_t;

void     byte_ring_init(byte_ring_t* ring, uint8_t* storage, uint16_t size);
uint16_t byte_ring_used(const byte_ring_t* ring);   /* (uint16_t)(head - tail) */
uint16_t byte_ring_free(const byte_ring_t* ring);   /* size - used */
bool     byte_ring_write(byte_ring_t* ring, const uint8_t* src, uint16_t len);
uint16_t byte_ring_read(byte_ring_t* ring, uint8_t* dst, uint16_t max_len);
uint32_t byte_ring_dropped(const byte_ring_t* ring);
uint32_t byte_ring_overflow_events(const byte_ring_t* ring);

#endif /* BYTE_RING_H */
