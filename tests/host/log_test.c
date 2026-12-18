/* 日志模块主机测试：writer 只接收已格式化缓冲，不再二次格式化 */
#include <stdio.h>
#include <string.h>

#include "log.h"
#include "cmsis_os2.h"

/* 与 modbus_test 同风格的最小互斥量桩 */
osMutexId_t osMutexNew(const osMutexAttr_t* a) {
    (void)a;
    return (void*)1;
}
osStatus_t osMutexAcquire(osMutexId_t m, uint32_t t) {
    (void)m;
    (void)t;
    return osOK;
}
osStatus_t osMutexRelease(osMutexId_t m) {
    (void)m;
    return osOK;
}

static char g_buf[160];
static uint32_t g_len;
static int g_calls;

static void capture(const char* buf, uint32_t len) {
    g_calls++;
    g_len = len;
    if (len < sizeof(g_buf)) {
        memcpy(g_buf, buf, len);
        g_buf[len] = '\0';
    }
}

int main(void) {
    int fail = 0;

    log_set_writer(capture);

    int n = log_printf("Temp: %d.%d PWM: %u%%\r\n", 25, 3, 80);
    const char* want = "Temp: 25.3 PWM: 80%\r\n";
    if (n != (int)strlen(want) || g_calls != 1 || g_len != strlen(want) || strcmp(g_buf, want) != 0) {
        printf("  FAIL normal format n=%d calls=%d len=%u\n", n, g_calls, g_len);
        fail = 1;
    }

    char big[300];
    memset(big, 'A', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    log_printf("%s", big);
    if (g_len != 127 || g_calls != 2) {
        printf("  FAIL truncation len=%u calls=%d\n", g_len, g_calls);
        fail = 1;
    }

    printf(fail ? "\n== SOME LOG TESTS FAILED ==\n" : "\n== ALL LOG TESTS PASSED ==\n");
    return fail;
}
