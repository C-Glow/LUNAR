/**
 * @file at_process.c
 * @brief AT命令解析器（查表精确匹配 + TS+XX 严格格式）
 * @version 2.0
 */

#include "at_parser.h"
#include <string.h>

/* 命令查找表 */
typedef struct {
    const char* pattern;
    at_parsed_cmd_t cmd;
} at_cmd_entry_t;

static const at_cmd_entry_t at_cmd_table[] = {
    {"QM+00", AT_CMD_QM_OFF},
    {"QM+09", AT_CMD_QM_OFF},
    {"QM+03", AT_CMD_QM_MUSIC},
    {"TS+00", AT_CMD_TS_BLINK},
};

#define AT_CMD_TABLE_SIZE (sizeof(at_cmd_table) / sizeof(at_cmd_table[0]))

/* 公共 API */
at_parse_result_t at_parse_frame(const uint8_t* data, uint16_t len) {
    at_parse_result_t result = {AT_CMD_NONE, (const char*)data, len};

    if (!data) {
        return result;
    }
    if (len < 4) {
        result.cmd = AT_CMD_UNKNOWN;
        return result;
    }

    /* 查表匹配 */
    for (uint8_t i = 0; i < AT_CMD_TABLE_SIZE; i++) {
        size_t pat_len = strlen(at_cmd_table[i].pattern);
        if (pat_len == len && memcmp(data, at_cmd_table[i].pattern, pat_len) == 0) {
            result.cmd = at_cmd_table[i].cmd;
            return result;
        }
    }

    /* TS+XX → 蓝牙常亮：必须恰好 5 字节且后两位为 ASCII 数字（TS+00 已由表命中） */
    if (len == 5 && data[0] == 'T' && data[1] == 'S' && data[2] == '+' &&
        data[3] >= '0' && data[3] <= '9' && data[4] >= '0' && data[4] <= '9') {
        result.cmd = AT_CMD_TS_ON;
        return result;
    }

    result.cmd = AT_CMD_UNKNOWN;
    return result;
}
