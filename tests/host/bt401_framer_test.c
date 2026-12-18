#include <stdio.h>
#include <string.h>
#include "bt401_framer.h"
#include "crc16.h"

static int g_fail = 0;
#define CHECK(c, m) do { if (!(c)) { printf("  FAIL: %s (line %d)\n", m, __LINE__); g_fail = 1; } } while (0)
#define MAX_FRAMES 32
typedef struct {
    bt401_frame_type_t type[MAX_FRAMES];
    uint8_t data[MAX_FRAMES][BT401_FRAMER_MAX];
    uint16_t len[MAX_FRAMES];
    int count;
} collector_t;

static void collect(void* ctx, bt401_frame_type_t type, const uint8_t* data, uint16_t len) {
    collector_t* c = (collector_t*)ctx;
    if (c->count < MAX_FRAMES) {
        c->type[c->count] = type;
        memcpy(c->data[c->count], data, len);
        c->len[c->count] = len;
    }
    c->count++;
}
static void reset(bt401_framer_t* f, collector_t* c) { bt401_framer_init(f); memset(c, 0, sizeof(*c)); }
static const uint8_t RD[] = {0x01,0x03,0x00,0x01,0x00,0x02,0xCB,0x95};                 /* 8B 读保持 */
static const uint8_t WR[] = {0x01,0x10,0x00,0x07,0x00,0x02,0x04,0x00,0x01,0x00,0x02,0x48,0x62}; /* 13B 写多寄存器，byte_count=4 */

static bool frame_is(const collector_t* c, int idx, bt401_frame_type_t type, const uint8_t* data, uint16_t len) {
    return c->count > idx && c->type[idx] == type && c->len[idx] == len &&
           memcmp(c->data[idx], data, len) == 0;
}

int main(void) {
    bt401_framer_t f;
    collector_t c;

    /* 1. 单条 AT 行一次喂入 */
    reset(&f, &c);
    bt401_framer_feed(&f, (const uint8_t*)"OK\r\n", 4, 0, collect, &c);
    CHECK(c.count == 1, "#1 count==1");
    CHECK(c.type[0] == BT401_FRAME_AT, "#1 type AT");
    CHECK(c.len[0] == 4 && memcmp(c.data[0], "OK\r\n", 4) == 0, "#1 content");
    CHECK(f.bad_modbus == 0 && f.bad_at == 0 && f.noise_bytes == 0, "#1 counters zero");
    CHECK(f.len == 0 && !f.at_overflow, "#1 window empty");

    /* 2. AT 行逐字节喂入（跨 feed 保留未完成行，不依赖超时） */
    reset(&f, &c);
    for (uint16_t k = 0; k < 7; k++) {
        bt401_framer_feed(&f, (const uint8_t*)"AT+TS\r\n" + k, 1, k, collect, &c);
        if (k < 6) CHECK(c.count == 0, "#2 partial line not emitted");
    }
    CHECK(c.count == 1 && c.type[0] == BT401_FRAME_AT, "#2 single AT");
    CHECK(c.len[0] == 7 && memcmp(c.data[0], "AT+TS\r\n", 7) == 0, "#2 content");
    CHECK(f.bad_modbus == 0 && f.bad_at == 0 && f.noise_bytes == 0, "#2 counters zero");

    /* 3. 一次喂入两条 AT 行（粘包） */
    reset(&f, &c);
    bt401_framer_feed(&f, (const uint8_t*)"OK\r\nTS+01\r\n", 11, 0, collect, &c);
    CHECK(c.count == 2, "#3 two AT");
    CHECK(frame_is(&c, 0, BT401_FRAME_AT, (const uint8_t*)"OK\r\n", 4), "#3 first OK");
    CHECK(frame_is(&c, 1, BT401_FRAME_AT, (const uint8_t*)"TS+01\r\n", 7), "#3 second TS+01");

    /* 4. Modbus 03 定长 8 字节 */
    reset(&f, &c);
    bt401_framer_feed(&f, RD, sizeof(RD), 0, collect, &c);
    CHECK(c.count == 1 && c.type[0] == BT401_FRAME_MODBUS, "#4 single MODBUS");
    CHECK(c.len[0] == 8 && memcmp(c.data[0], RD, 8) == 0, "#4 content RD");
    CHECK(f.bad_modbus == 0 && f.bad_at == 0 && f.noise_bytes == 0, "#4 counters zero");
    CHECK(f.len == 0, "#4 window empty");

    /* 5. Modbus 10 变长 9+byte_count = 13 字节 */
    reset(&f, &c);
    bt401_framer_feed(&f, WR, sizeof(WR), 0, collect, &c);
    CHECK(c.count == 1 && c.type[0] == BT401_FRAME_MODBUS, "#5 single MODBUS");
    CHECK(c.len[0] == 13 && memcmp(c.data[0], WR, 13) == 0, "#5 content WR");
    CHECK(f.bad_modbus == 0 && f.bad_at == 0 && f.noise_bytes == 0, "#5 counters zero");

    /* 6. RD + "OK\r\n" + WR 一次喂入（混合粘包） */
    uint8_t mixed[25];
    memcpy(mixed, RD, sizeof(RD));
    memcpy(mixed + sizeof(RD), "OK\r\n", 4);
    memcpy(mixed + sizeof(RD) + 4, WR, sizeof(WR));
    reset(&f, &c);
    bt401_framer_feed(&f, mixed, sizeof(mixed), 0, collect, &c);
    CHECK(c.count == 3, "#6 three frames");
    CHECK(frame_is(&c, 0, BT401_FRAME_MODBUS, RD, 8), "#6 first MODBUS=RD");
    CHECK(frame_is(&c, 1, BT401_FRAME_AT, (const uint8_t*)"OK\r\n", 4), "#6 second AT=OK");
    CHECK(frame_is(&c, 2, BT401_FRAME_MODBUS, WR, 13), "#6 third MODBUS=WR");
    CHECK(f.len == 0 && f.bad_modbus == 0 && f.bad_at == 0 && f.noise_bytes == 0, "#6 clean state");

    /* 7. 同 #6 的 25 字节逐字节喂入 */
    reset(&f, &c);
    for (uint16_t k = 0; k < sizeof(mixed); k++) {
        bt401_framer_feed(&f, &mixed[k], 1, k, collect, &c);
    }
    CHECK(c.count == 3, "#7 three frames");
    CHECK(frame_is(&c, 0, BT401_FRAME_MODBUS, RD, 8), "#7 first MODBUS=RD");
    CHECK(frame_is(&c, 1, BT401_FRAME_AT, (const uint8_t*)"OK\r\n", 4), "#7 second AT=OK");
    CHECK(frame_is(&c, 2, BT401_FRAME_MODBUS, WR, 13), "#7 third MODBUS=WR");
    CHECK(f.len == 0 && f.bad_modbus == 0 && f.bad_at == 0 && f.noise_bytes == 0, "#7 clean state");

    /* 8. 非协议噪声字节丢弃后仍能识别 RD */
    reset(&f, &c);
    const uint8_t noise3[] = {0x00, 0xFF, 0xAA};
    bt401_framer_feed(&f, noise3, sizeof(noise3), 0, collect, &c);
    bt401_framer_feed(&f, RD, sizeof(RD), 1, collect, &c);
    CHECK(c.count == 1 && frame_is(&c, 0, BT401_FRAME_MODBUS, RD, 8), "#8 one MODBUS=RD");
    CHECK(f.noise_bytes == 3, "#8 noise_bytes==3");

    /* 9. 坏 CRC 候选后紧跟合法 RD 不被吞掉 */
    reset(&f, &c);
    const uint8_t bad_crc[] = {0x01, 0x03, 0x00, 0x01, 0xFF, 0x02, 0xCB, 0x95};
    bt401_framer_feed(&f, bad_crc, sizeof(bad_crc), 0, collect, &c);
    CHECK(c.count == 0, "#9 bad frame not emitted");
    bt401_framer_feed(&f, RD, sizeof(RD), 1, collect, &c);
    CHECK(c.count == 1 && frame_is(&c, 0, BT401_FRAME_MODBUS, RD, 8), "#9 only MODBUS=RD");
    CHECK(f.bad_modbus == 1, "#9 bad_modbus==1");
    /* 两个 0x01 均为候选起点不计 noise；其余 03,00,FF,02,CB,95 共 6 字节 */
    CHECK(f.noise_bytes == 6, "#9 noise_bytes==6");

    /* 10. 不支持的功能码 0x04：拒绝候选，后续 AT 正常成行 */
    reset(&f, &c);
    const uint8_t bad_func[] = {0x01, 0x04, 0x00, 0x00};
    bt401_framer_feed(&f, bad_func, sizeof(bad_func), 0, collect, &c);
    CHECK(c.count == 0, "#10 bad func not emitted");
    CHECK(f.bad_modbus == 1, "#10 bad_modbus==1");
    CHECK(f.noise_bytes == 3, "#10 trailing control bytes counted as noise");
    bt401_framer_feed(&f, (const uint8_t*)"OK\r\n", 4, 1, collect, &c);
    CHECK(c.count == 1 && frame_is(&c, 0, BT401_FRAME_AT, (const uint8_t*)"OK\r\n", 4), "#10 AT=OK");
    CHECK(f.bad_modbus == 1, "#10 bad_modbus stays 1");

    /* 11. 10 功能码 byte_count=0 与 0xFC（9+252=261>128）均非法拒绝 */
    reset(&f, &c);
    const uint8_t bc0[] = {0x01, 0x10, 0x00, 0x07, 0x00, 0x01, 0x00};
    bt401_framer_feed(&f, bc0, sizeof(bc0), 0, collect, &c);
    CHECK(c.count == 0, "#11 byte_count=0 not emitted");
    bt401_framer_feed(&f, (const uint8_t*)"OK\r\n", 4, 1, collect, &c);
    CHECK(c.count == 1 && frame_is(&c, 0, BT401_FRAME_AT, (const uint8_t*)"OK\r\n", 4), "#11 AT after bc=0");
    CHECK(f.bad_modbus == 1, "#11 bad_modbus==1 (byte_count=0)");
    CHECK(f.noise_bytes == 5, "#11 noise_bytes==5 (byte_count=0)");
    CHECK(f.len == 0, "#11 window clean after bc=0");

    reset(&f, &c);
    const uint8_t bcfc[] = {0x01, 0x10, 0x00, 0x07, 0x00, 0x01, 0xFC};
    bt401_framer_feed(&f, bcfc, sizeof(bcfc), 0, collect, &c);
    CHECK(c.count == 0, "#11 byte_count=0xFC not emitted");
    bt401_framer_feed(&f, (const uint8_t*)"OK\r\n", 4, 1, collect, &c);
    CHECK(c.count == 1 && frame_is(&c, 0, BT401_FRAME_AT, (const uint8_t*)"OK\r\n", 4), "#11 AT after bc=0xFC");
    CHECK(f.bad_modbus == 1, "#11 bad_modbus==1 (byte_count=0xFC)");
    CHECK(f.noise_bytes == 5, "#11 noise_bytes==5 (byte_count=0xFC)");
    CHECK(f.len == 0, "#11 window clean after bc=0xFC");

    /* 12. 半截 Modbus 候选：空闲超时丢弃首字节并重扫；AT 不受超时影响 */
    reset(&f, &c);
    const uint8_t half[] = {0x01, 0x03, 0x00};
    bt401_framer_feed(&f, half, sizeof(half), 0, collect, &c);
    bt401_framer_timeout(&f, 40, 50, collect, &c);
    CHECK(c.count == 0, "#12 timeout(40) count==0");
    CHECK(f.bad_modbus == 0 && f.len == 3, "#12 timeout(40) window still pending");
    bt401_framer_timeout(&f, 60, 50, collect, &c);
    CHECK(f.bad_modbus == 1, "#12 timeout(60) bad_modbus==1");
    CHECK(c.count == 0 && f.len == 0, "#12 timeout(60) discarded remainder");
    bt401_framer_feed(&f, (const uint8_t*)"OK\r\n", 4, 61, collect, &c);
    CHECK(c.count == 1 && frame_is(&c, 0, BT401_FRAME_AT, (const uint8_t*)"OK\r\n", 4), "#12 final AT=OK");
    CHECK(f.bad_modbus == 1, "#12 bad_modbus stays 1");

    /* 13. 合法半帧在空闲窗口内续传成功，不被超时丢弃 */
    reset(&f, &c);
    bt401_framer_feed(&f, RD, 3, 0, collect, &c);
    CHECK(c.count == 0 && f.len == 3, "#13 partial frame held");
    bt401_framer_feed(&f, RD + 3, 5, 30, collect, &c);
    CHECK(c.count == 1 && frame_is(&c, 0, BT401_FRAME_MODBUS, RD, 8), "#13 resumed MODBUS=RD");
    bt401_framer_timeout(&f, 40, 50, collect, &c);
    CHECK(c.count == 1 && f.bad_modbus == 0 && f.len == 0, "#13 timeout no effect after emit");

    /* 14. 超长 AT 行（130 'A' + "OK\r\n"，134 B）：丢弃到下一个 \r\n，尾部残片不得成行 */
    reset(&f, &c);
    uint8_t longline[134];
    memset(longline, 'A', 130);
    memcpy(longline + 130, "OK\r\n", 4);
    bt401_framer_feed(&f, longline, sizeof(longline), 0, collect, &c);
    CHECK(c.count == 0, "#14 first feed count==0");
    CHECK(f.bad_at == 1, "#14 bad_at==1");
    CHECK(!f.at_overflow && f.len == 0, "#14 overflow cleared on CRLF, window empty");
    bt401_framer_feed(&f, (const uint8_t*)"TS+01\r\n", 7, 1, collect, &c);
    CHECK(c.count == 1 && frame_is(&c, 0, BT401_FRAME_AT, (const uint8_t*)"TS+01\r\n", 7), "#14 second feed AT=TS+01");
    CHECK(f.bad_at == 1, "#14 bad_at stays 1");

    /* 15. 起始/空行 CRLF 计入 noise，不产生空帧 */
    reset(&f, &c);
    bt401_framer_feed(&f, (const uint8_t*)"\r\n", 2, 0, collect, &c);
    CHECK(c.count == 0, "#15 empty line not emitted");
    CHECK(f.noise_bytes == 2 && f.bad_at == 0 && f.bad_modbus == 0, "#15 CRLF counted as noise");
    bt401_framer_feed(&f, (const uint8_t*)"OK\r\n", 4, 1, collect, &c);
    CHECK(c.count == 1 && frame_is(&c, 0, BT401_FRAME_AT, (const uint8_t*)"OK\r\n", 4), "#15 only AT=OK");

    /* 16. 160 B > 128 B 窗口：一次喂入 20 份 RD，分块循环与窗口回压 */
    reset(&f, &c);
    uint8_t big[20 * 8];
    for (int k = 0; k < 20; k++) memcpy(big + k * 8, RD, 8);
    bt401_framer_feed(&f, big, sizeof(big), 0, collect, &c);
    CHECK(c.count == 20, "#16 twenty MODBUS frames");
    bool all_rd = true;
    for (int k = 0; k < 20 && k < c.count; k++) {
        if (c.type[k] != BT401_FRAME_MODBUS || c.len[k] != 8 || memcmp(c.data[k], RD, 8) != 0) all_rd = false;
    }
    CHECK(all_rd, "#16 all frames equal RD");
    CHECK(f.len == 0 && f.bad_modbus == 0 && f.bad_at == 0 && f.noise_bytes == 0, "#16 clean state");

    /* ---- 补充边界用例（不替代以上 16 条） ---- */

    /* E1. 空参数与 len==0：不更新时标、不扫描 */
    reset(&f, &c);
    bt401_framer_init(&f);
    f.last_rx_ms = 1234;
    bt401_framer_feed(&f, NULL, 4, 99, collect, &c);
    bt401_framer_feed(&f, NULL, 0, 99, collect, &c);
    bt401_framer_feed(&f, (const uint8_t*)"OK\r\n", 0, 99, collect, &c);
    bt401_framer_feed(&f, (const uint8_t*)"OK\r\n", 4, 99, NULL, &c);
    bt401_framer_feed(NULL, (const uint8_t*)"OK\r\n", 4, 99, collect, &c);
    CHECK(c.count == 0 && f.len == 0 && f.last_rx_ms == 1234, "E1 invalid feed is no-op");
    bt401_framer_timeout(&f, 2000, 50, collect, &c);
    bt401_framer_timeout(NULL, 2000, 50, collect, &c);
    bt401_framer_timeout(&f, 2000, 50, NULL, &c);
    CHECK(c.count == 0 && f.bad_modbus == 0, "E1 timeout on empty window is no-op");

    /* E2. 32 位毫秒回绕：无符号差值比较 */
    reset(&f, &c);
    bt401_framer_feed(&f, half, sizeof(half), 0xFFFFFFF0u, collect, &c);
    bt401_framer_timeout(&f, 0x00000021u, 50, collect, &c); /* elapsed = 0x31 = 49 */
    CHECK(f.bad_modbus == 0 && f.len == 3, "E2 wrap elapsed 49 no trigger");
    bt401_framer_timeout(&f, 0x00000022u, 50, collect, &c); /* elapsed = 0x32 = 50 */
    CHECK(f.bad_modbus == 1 && f.len == 0, "E2 wrap elapsed 50 triggers");
    CHECK(f.noise_bytes == 2, "E2 remainder noise counted");

    /* E3. idle_ms==0 不触发超时 */
    reset(&f, &c);
    bt401_framer_feed(&f, half, sizeof(half), 10, collect, &c);
    bt401_framer_timeout(&f, 1000, 0, collect, &c);
    CHECK(f.bad_modbus == 0 && f.len == 3, "E3 idle_ms==0 never times out");

    /* E4. at_overflow 期间 \r 落在窗口末字节：保留并等下一块；后随非 \n 则继续丢弃 */
    reset(&f, &c);
    uint8_t a128[128];
    memset(a128, 'A', sizeof(a128));
    bt401_framer_feed(&f, a128, sizeof(a128), 0, collect, &c);
    CHECK(f.at_overflow && f.bad_at == 1 && c.count == 0 && f.len == 0, "E4 overflow entered");
    uint8_t mid[127];
    memset(mid, 'B', 126);
    mid[126] = '\r';
    bt401_framer_feed(&f, mid, sizeof(mid), 1, collect, &c);
    CHECK(f.at_overflow && f.len == 1 && f.buf[0] == '\r', "E4 trailing CR preserved");
    bt401_framer_feed(&f, (const uint8_t*)"\n", 1, 2, collect, &c);
    CHECK(!f.at_overflow && f.len == 0 && c.count == 0, "E4 CRLF across chunks clears overflow");
    bt401_framer_feed(&f, (const uint8_t*)"OK\r\n", 4, 3, collect, &c);
    CHECK(c.count == 1 && frame_is(&c, 0, BT401_FRAME_AT, (const uint8_t*)"OK\r\n", 4), "E4 AT after overflow");

    reset(&f, &c);
    bt401_framer_feed(&f, a128, sizeof(a128), 0, collect, &c);
    bt401_framer_feed(&f, mid, sizeof(mid), 1, collect, &c);
    bt401_framer_feed(&f, (const uint8_t*)"X", 1, 2, collect, &c); /* \r 后不是 \n → 不再是终止符起点 */
    CHECK(f.at_overflow && f.len == 0, "E4 CR followed by non-LF keeps discarding");
    bt401_framer_feed(&f, (const uint8_t*)"OK\r\n", 4, 3, collect, &c);
    CHECK(c.count == 0 && !f.at_overflow && f.len == 0, "E4 line tail discarded through CRLF");
    bt401_framer_feed(&f, (const uint8_t*)"TS+01\r\n", 7, 4, collect, &c);
    CHECK(c.count == 1 && frame_is(&c, 0, BT401_FRAME_AT, (const uint8_t*)"TS+01\r\n", 7), "E4 next line emitted");
    CHECK(f.bad_at == 1, "E4 bad_at stays 1");

    /* E5. 10 功能码边界：byte_count=119 → L=128 合法；byte_count=120 → L=129 拒绝 */
    reset(&f, &c);
    uint8_t big10[128];
    big10[0] = 0x01; /* MODBUS_SLAVE_ADDR */
    big10[1] = 0x10;
    big10[2] = 0x00;
    big10[3] = 0x01;
    big10[4] = 0x00;
    big10[5] = 0x77;
    big10[6] = 119;
    for (int k = 0; k < 119; k++) big10[7 + k] = (uint8_t)(k * 3 + 1);
    uint16_t crc = _calc_check_value(big10, 126);
    big10[126] = (uint8_t)(crc & 0xFFu);
    big10[127] = (uint8_t)(crc >> 8);
    bt401_framer_feed(&f, big10, sizeof(big10), 0, collect, &c);
    CHECK(c.count == 1 && c.type[0] == BT401_FRAME_MODBUS && c.len[0] == 128 &&
          memcmp(c.data[0], big10, 128) == 0, "E5 L=128 frame emitted");
    CHECK(f.bad_modbus == 0 && f.len == 0, "E5 clean state");

    reset(&f, &c);
    const uint8_t bc128[] = {0x01, 0x10, 0x00, 0x07, 0x00, 0x01, 0x80}; /* 9+128=137>128 */
    bt401_framer_feed(&f, bc128, sizeof(bc128), 0, collect, &c);
    bt401_framer_feed(&f, (const uint8_t*)"OK\r\n", 4, 1, collect, &c);
    CHECK(f.bad_modbus == 1, "E5 byte_count=128 rejected");
    CHECK(c.count == 1 && frame_is(&c, 0, BT401_FRAME_AT, (const uint8_t*)"OK\r\n", 4), "E5 AT after rejected 0x10");

    /* E6. AT 行满窗口 128 B（126 可打印 + CRLF）恰好成行 */
    reset(&f, &c);
    uint8_t maxline[128];
    memset(maxline, 'Z', 126);
    maxline[126] = '\r';
    maxline[127] = '\n';
    bt401_framer_feed(&f, maxline, sizeof(maxline), 0, collect, &c);
    CHECK(c.count == 1 && c.type[0] == BT401_FRAME_AT && c.len[0] == 128 &&
          memcmp(c.data[0], maxline, 128) == 0, "E6 128-byte AT line emitted");
    CHECK(f.bad_at == 0 && f.len == 0, "E6 clean state");

    /* E7. AT 候选占满 128 B 且末字节为 \r：进入丢弃态并保留 \r，配对 \n 后下一行正常成行 */
    reset(&f, &c);
    uint8_t full_cr[128];
    memset(full_cr, 'A', 127);
    full_cr[127] = '\r';
    bt401_framer_feed(&f, full_cr, sizeof(full_cr), 0, collect, &c);
    CHECK(c.count == 0, "E7 127A+CR not emitted");
    CHECK(f.bad_at == 1 && f.at_overflow, "E7 overflow entered");
    CHECK(f.len == 1 && f.buf[0] == '\r', "E7 trailing CR preserved");
    bt401_framer_feed(&f, (const uint8_t*)"\nOK\r\n", 5, 1, collect, &c);
    CHECK(!f.at_overflow && c.count == 1 && frame_is(&c, 0, BT401_FRAME_AT, (const uint8_t*)"OK\r\n", 4),
          "E7 CRLF closes overflow and next line emitted");

    printf(g_fail ? "\n== SOME FRAMER TESTS FAILED ==\n" : "\n== ALL FRAMER TESTS PASSED ==\n");
    return g_fail;
}
