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
