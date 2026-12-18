#include <stdio.h>
#include <string.h>
#include "byte_ring.h"

static int g_fail = 0;
#define CHECK(c, m) do { if (!(c)) { printf("  FAIL: %s (line %d)\n", m, __LINE__); g_fail = 1; } } while (0)

static uint8_t g_storage[8];

int main(void) {
    byte_ring_t r;
    uint8_t out[8];

    /* 1. 基本写读 + 回绕 */
    byte_ring_init(&r, g_storage, sizeof(g_storage));
    CHECK(byte_ring_used(&r) == 0 && byte_ring_free(&r) == 8, "init empty");
    CHECK(byte_ring_write(&r, (const uint8_t*)"abcde", 5), "write 5");
    CHECK(byte_ring_used(&r) == 5 && byte_ring_free(&r) == 3, "used 5");
    CHECK(byte_ring_read(&r, out, 3) == 3 && memcmp(out, "abc", 3) == 0, "partial read");
    CHECK(byte_ring_write(&r, (const uint8_t*)"fgh", 3), "write wrap tail");
    CHECK(byte_ring_read(&r, out, 8) == 5 && memcmp(out, "defgh", 5) == 0, "drain");

    /* 2. 顺序保持 */
    byte_ring_init(&r, g_storage, sizeof(g_storage));
    int seq_ok = 1;
    for (uint8_t i = 0; i < 12; i++) {
        uint8_t v = 0;
        if (!byte_ring_write(&r, &i, 1) || byte_ring_read(&r, &v, 1) != 1 || v != i) { seq_ok = 0; break; }
    }
    CHECK(seq_ok, "sequential");

    /* 3. 满时整段拒绝：已有数据不变，丢弃字节/事件计数正确 */
    byte_ring_init(&r, g_storage, sizeof(g_storage));
    CHECK(byte_ring_write(&r, (const uint8_t*)"12345678", 8), "fill");
    CHECK(!byte_ring_write(&r, (const uint8_t*)"XYZ", 3), "full reject");
    CHECK(byte_ring_dropped(&r) == 3 && byte_ring_overflow_events(&r) == 1, "drop counters");
    CHECK(byte_ring_read(&r, out, 8) == 8 && memcmp(out, "12345678", 8) == 0, "intact after drop");

    /* 3b. 空间不足但非空：同样整段拒绝 */
    byte_ring_init(&r, g_storage, sizeof(g_storage));
    (void)byte_ring_write(&r, (const uint8_t*)"123456", 6);
    CHECK(!byte_ring_write(&r, (const uint8_t*)"ABC", 3), "partial space reject");
    CHECK(byte_ring_used(&r) == 6 && byte_ring_dropped(&r) == 3, "used unchanged");

    /* 4. 单调 uint16 索引回绕：读写超过 65536 字节仍正确 */
    byte_ring_init(&r, g_storage, sizeof(g_storage));
    int wrap_ok = 1;
    for (uint32_t i = 0; i < 70000; i++) {
        uint8_t v = (uint8_t)(i * 7u), got = 0;
        if (!byte_ring_write(&r, &v, 1) || byte_ring_read(&r, &got, 1) != 1 || got != v) { wrap_ok = 0; break; }
    }
    CHECK(wrap_ok && byte_ring_dropped(&r) == 0, "uint16 index wrap");

    /* 5. 无效句柄与空参数防御 */
    byte_ring_init(NULL, g_storage, sizeof(g_storage));
    CHECK(byte_ring_used(NULL) == 0 && byte_ring_free(NULL) == 0, "null ring state");
    CHECK(!byte_ring_write(NULL, (const uint8_t*)"x", 1), "null ring write");
    CHECK(byte_ring_read(NULL, out, 1) == 0, "null ring read");
    CHECK(byte_ring_dropped(NULL) == 0 && byte_ring_overflow_events(NULL) == 0, "null ring counters");

    memset(&r, 0xA5, sizeof(r));
    byte_ring_init(&r, NULL, sizeof(g_storage));
    CHECK(r.buf == NULL && r.size == 0 && r.head == 0 && r.tail == 0 &&
          r.dropped_bytes == 0 && r.drop_events == 0, "init null storage clears");
    CHECK(byte_ring_used(&r) == 0 && byte_ring_free(&r) == 0, "null storage ring unavailable");
    CHECK(!byte_ring_write(&r, (const uint8_t*)"x", 1) && byte_ring_read(&r, out, 1) == 0,
          "null storage access rejected");
    CHECK(byte_ring_dropped(&r) == 0 && byte_ring_overflow_events(&r) == 0, "null storage counters");

    memset(&r, 0xA5, sizeof(r));
    byte_ring_init(&r, g_storage, 0);
    CHECK(r.buf == NULL && r.size == 0 && r.head == 0 && r.tail == 0 &&
          r.dropped_bytes == 0 && r.drop_events == 0, "init zero size clears");

    byte_ring_init(&r, g_storage, sizeof(g_storage));
    CHECK(byte_ring_write(&r, (const uint8_t*)"x", 0), "zero write accepted");
    CHECK(byte_ring_used(&r) == 0 && r.head == 0 && r.tail == 0 &&
          byte_ring_dropped(&r) == 0 && byte_ring_overflow_events(&r) == 0, "zero write no effect");
    CHECK(byte_ring_read(&r, out, 0) == 0 && r.tail == 0, "zero read no effect");

    CHECK(!byte_ring_write(&r, NULL, 1), "null src rejected");
    CHECK(byte_ring_used(&r) == 0 && byte_ring_dropped(&r) == 0 &&
          byte_ring_overflow_events(&r) == 0, "null src no effect");
    CHECK(byte_ring_read(&r, NULL, 1) == 0 && byte_ring_used(&r) == 0, "null dst rejected");

    /* 6. 单次写入量大于容量：空环整段拒绝 */
    byte_ring_init(&r, g_storage, sizeof(g_storage));
    CHECK(!byte_ring_write(&r, (const uint8_t*)"123456789", 9), "oversize reject");
    CHECK(byte_ring_used(&r) == 0 && byte_ring_free(&r) == 8 &&
          byte_ring_dropped(&r) == 9 && byte_ring_overflow_events(&r) == 1,
          "oversize drop counters");

    /* 7. 非 2 的幂容量：读端跨末尾回绕 */
    uint8_t small_storage[5];
    byte_ring_init(&r, small_storage, sizeof(small_storage));
    CHECK(byte_ring_write(&r, (const uint8_t*)"abc", 3) &&
          byte_ring_read(&r, out, 2) == 2 && memcmp(out, "ab", 2) == 0,
          "non-pow2 partial read");
    CHECK(byte_ring_write(&r, (const uint8_t*)"def", 3), "non-pow2 wrap write");
    CHECK(byte_ring_used(&r) == 4 && byte_ring_free(&r) == 1, "non-pow2 used/free");
    CHECK(byte_ring_read(&r, out, 5) == 4 && memcmp(out, "cdef", 4) == 0,
          "non-pow2 wrap read");

    printf(g_fail ? "\n== SOME BYTE RING TESTS FAILED ==\n" : "\n== ALL BYTE RING TESTS PASSED ==\n");
    return g_fail;
}
