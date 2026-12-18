#include "byte_ring.h"

#include <string.h>

void byte_ring_init(byte_ring_t* ring, uint8_t* storage, uint16_t size) {
    if (ring == NULL) {
        return;
    }

    ring->buf = (storage != NULL && size > 0) ? storage : NULL;
    ring->size = (storage != NULL && size > 0) ? size : 0;
    ring->head = 0;
    ring->tail = 0;
    ring->dropped_bytes = 0;
    ring->drop_events = 0;
}

uint16_t byte_ring_used(const byte_ring_t* ring) {
    if (ring == NULL || ring->buf == NULL || ring->size == 0) {
        return 0;
    }

    return (uint16_t)(ring->head - ring->tail);
}

uint16_t byte_ring_free(const byte_ring_t* ring) {
    if (ring == NULL || ring->buf == NULL || ring->size == 0) {
        return 0;
    }

    return (uint16_t)(ring->size - byte_ring_used(ring));
}

bool byte_ring_write(byte_ring_t* ring, const uint8_t* src, uint16_t len) {
    if (ring == NULL || ring->buf == NULL || ring->size == 0) {
        return false;
    }
    if (len == 0) {
        return true;
    }
    if (src == NULL) {
        return false;
    }

    if (len > byte_ring_free(ring)) {
        ring->dropped_bytes += (uint32_t)len;
        ring->drop_events += 1u;
        return false;
    }

    uint16_t offset = (uint16_t)(ring->head % ring->size);
    uint16_t first = (uint16_t)(ring->size - offset);
    if (len <= first) {
        memcpy(&ring->buf[offset], src, len);
    } else {
        memcpy(&ring->buf[offset], src, first);
        memcpy(ring->buf, src + first, (size_t)(len - first));
    }
    ring->head = (uint16_t)(ring->head + len);
    return true;
}

uint16_t byte_ring_read(byte_ring_t* ring, uint8_t* dst, uint16_t max_len) {
    if (ring == NULL || ring->buf == NULL || ring->size == 0 || dst == NULL) {
        return 0;
    }
    if (max_len == 0) {
        return 0;
    }

    uint16_t used = byte_ring_used(ring);
    uint16_t n = (max_len < used) ? max_len : used;
    if (n == 0) {
        return 0;
    }

    uint16_t offset = (uint16_t)(ring->tail % ring->size);
    uint16_t first = (uint16_t)(ring->size - offset);
    if (n <= first) {
        memcpy(dst, &ring->buf[offset], n);
    } else {
        memcpy(dst, &ring->buf[offset], first);
        memcpy(dst + first, ring->buf, (size_t)(n - first));
    }
    ring->tail = (uint16_t)(ring->tail + n);
    return n;
}

uint32_t byte_ring_dropped(const byte_ring_t* ring) {
    if (ring == NULL || ring->buf == NULL || ring->size == 0) {
        return 0;
    }

    return ring->dropped_bytes;
}

uint32_t byte_ring_overflow_events(const byte_ring_t* ring) {
    if (ring == NULL || ring->buf == NULL || ring->size == 0) {
        return 0;
    }

    return ring->drop_events;
}
