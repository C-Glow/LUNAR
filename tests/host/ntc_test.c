/* NTC 驱动主机测试：用脚本化 ADC 原始值验证卡死/开路/短路判定 */
#include <stdio.h>

#include "bsp_ntc.h"

static uint32_t g_raw = 2047;
static ADC_HandleTypeDef g_adc;

HAL_StatusTypeDef HAL_ADC_Start(ADC_HandleTypeDef* h) {
    (void)h;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_ADC_Stop(ADC_HandleTypeDef* h) {
    (void)h;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_ADC_PollForConversion(ADC_HandleTypeDef* h, uint32_t t) {
    (void)h;
    (void)t;
    return HAL_OK;
}
uint32_t HAL_ADC_GetValue(ADC_HandleTypeDef* h) {
    (void)h;
    return g_raw;
}

static int g_fail = 0;
#define CHECK(c, m)                                                                                                    \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("  FAIL: %s (line %d)\n", m, __LINE__);                                                             \
            g_fail = 1;                                                                                                \
        }                                                                                                              \
    } while (0)

static void reset(void) {
    bsp_ntc_deinit();
    bsp_ntc_config_t cfg = {.hadc = &g_adc, .temp_offset = 0.0f};
    CHECK(bsp_ntc_init(&cfg) == BSP_OK, "init");
}

int main(void) {
    float t;

    /* A: 稳态 ±1 LSB 噪声 300 s 不得报卡死 */
    reset();
    for (int i = 0; i < 600; i++) {
        g_raw = 2047U + (uint32_t)(i & 1);
        CHECK(bsp_ntc_read(&t) == BSP_OK, "steady read ok");
        CHECK(!bsp_ntc_is_fault(), "steady must not fault");
    }

    /* B: 原始样本恒定 80 次（40 s）必须判卡死 */
    reset();
    g_raw = 2047;
    int faulted = 0;
    for (int i = 0; i < 80; i++) {
        if (bsp_ntc_read(&t) == BSP_ERR_HW) {
            faulted = 1;
            break;
        }
    }
    CHECK(faulted == 1, "constant raw must fault");
    CHECK(bsp_ntc_is_fault(), "fault flag must be set");

    /* C: 开路 4095 即时故障 */
    reset();
    g_raw = 4095;
    CHECK(bsp_ntc_read(&t) == BSP_ERR_HW, "open circuit");

    /* D: 短路 0 即时故障 */
    reset();
    g_raw = 0;
    CHECK(bsp_ntc_read(&t) == BSP_ERR_HW, "short circuit");

    printf(g_fail ? "\n== SOME NTC TESTS FAILED ==\n" : "\n== ALL NTC TESTS PASSED ==\n");
    return g_fail;
}
