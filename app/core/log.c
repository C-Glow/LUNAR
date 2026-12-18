/**
 * @file log.c
 * @brief 调试日志实现
 *
 * ENABLE_LOG=OFF 时本文件不参与编译，此处的 #if 为二次保护。
 */

#include "log.h"

#if LOG_ENABLE

#include "cmsis_os2.h"
#include "FreeRTOS.h"
#include <stddef.h>
#include <stdio.h>

static log_writer_t s_writer = NULL;
static osMutexId_t s_fmt_mtx = NULL;
static StaticSemaphore_t s_fmt_mtx_mem;

void log_set_writer(log_writer_t writer) {
    s_writer = writer;
    if (s_fmt_mtx == NULL) {
        const osMutexAttr_t attr = {
            .name      = "log_fmt",
            .attr_bits = 0U,
            .cb_mem    = &s_fmt_mtx_mem,
            .cb_size   = sizeof(s_fmt_mtx_mem),
        };
        s_fmt_mtx = osMutexNew(&attr);
    }
}

int log_printf(const char* fmt, ...) {
    if (!s_writer || !fmt) {
        return -1;
    }

    /* 写出器接不了 va_list，先本地格式化再转发 */
    char buf[128];
    va_list args;
    va_start(args, fmt);
    if (s_fmt_mtx != NULL) {
        (void)osMutexAcquire(s_fmt_mtx, osWaitForever);
    }
    int len = vsnprintf(buf, sizeof(buf), fmt, args);
    if (s_fmt_mtx != NULL) {
        (void)osMutexRelease(s_fmt_mtx);
    }
    va_end(args);

    if (len < 0) {
        return -1;
    }
    if ((size_t)len >= sizeof(buf)) {
        len = (int)sizeof(buf) - 1;
    }

    s_writer(buf, (uint32_t)len);
    return len;
}

#endif /* LOG_ENABLE */
