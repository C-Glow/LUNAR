/**
 * @file    bsp_led.c
 * @brief   LED 驱动实现（静态分配）
 * @version 2.1
 */

#include "bsp_led.h"

typedef struct {
    bsp_led_hw_t hw;
    bsp_led_mode_t mode;
    uint32_t interval_ms;
    uint32_t elapsed;
    bool state;
} led_ctrl_t;

struct bsp_led_s {
    led_ctrl_t leds[BSP_LED_COUNT];
    bool initialized;
};

static struct bsp_led_s s_inst;
static bool s_inited = false;

/* LED 状态由多个任务并发更新（按键/协议/控制任务），用临界区串行化 */
static uint32_t led_critical_enter(void) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    return primask;
}
static void led_critical_exit(uint32_t primask) {
    __set_PRIMASK(primask);
}

static inline GPIO_PinState led_active_pin(uint8_t i, bool on) {
    return on ? s_inst.leds[i].hw.active_level :
                (s_inst.leds[i].hw.active_level == GPIO_PIN_SET ? GPIO_PIN_RESET : GPIO_PIN_SET);
}

static void led_hw_write(uint8_t i, bool on) {
    HAL_GPIO_WritePin(s_inst.leds[i].hw.port, s_inst.leds[i].hw.pin, led_active_pin(i, on));
    s_inst.leds[i].state = on;
}

bsp_status_t bsp_led_init(const bsp_led_config_t* config) {
    if (!config || !config->hw_table || config->count == 0) {
        return BSP_ERR_PARAM;
    }
    if (s_inited) {
        return BSP_ERR_BUSY;
    }

    for (uint8_t i = 0; i < config->count && i < BSP_LED_COUNT; i++) {
        s_inst.leds[i].hw          = config->hw_table[i];
        s_inst.leds[i].mode        = BSP_LED_MODE_OFF;
        s_inst.leds[i].interval_ms = 500;
        s_inst.leds[i].elapsed     = 0;
        led_hw_write(i, false);
    }

    s_inst.initialized = true;
    s_inited           = true;
    return BSP_OK;
}

void bsp_led_deinit(void) {
    if (!s_inited) {
        return;
    }
    for (uint8_t i = 0; i < BSP_LED_COUNT; i++) {
        led_hw_write(i, false);
    }
    s_inst.initialized = false;
    s_inited           = false;
}

bsp_status_t bsp_led_set_mode(uint8_t index, bsp_led_mode_t mode, uint32_t interval_ms) {
    if (!s_inited || index >= BSP_LED_COUNT) {
        return BSP_ERR_NOTINIT;
    }

    uint32_t pm = led_critical_enter();
    s_inst.leds[index].mode    = mode;
    s_inst.leds[index].elapsed = 0;

    switch (mode) {
    case BSP_LED_MODE_ON:
        led_hw_write(index, true);
        break;
    case BSP_LED_MODE_BLINK:
        s_inst.leds[index].interval_ms = (interval_ms > 0) ? interval_ms : 500;
        led_hw_write(index, true);
        break;
    default:
        led_hw_write(index, false);
        break;
    }
    led_critical_exit(pm);
    return BSP_OK;
}

bool bsp_led_is_on(uint8_t index) {
    if (!s_inited || index >= BSP_LED_COUNT) {
        return false;
    }
    uint32_t pm   = led_critical_enter();
    bool state    = s_inst.leds[index].state;
    led_critical_exit(pm);
    return state;
}

void bsp_led_poll(uint32_t elapsed_ms) {
    if (!s_inited || !elapsed_ms) {
        return;
    }

    uint32_t pm = led_critical_enter();
    for (uint8_t i = 0; i < BSP_LED_COUNT; i++) {
        if (s_inst.leds[i].mode != BSP_LED_MODE_BLINK) {
            continue;
        }
        s_inst.leds[i].elapsed += elapsed_ms;
        if (s_inst.leds[i].elapsed >= s_inst.leds[i].interval_ms) {
            s_inst.leds[i].elapsed -= s_inst.leds[i].interval_ms;
            led_hw_write(i, !s_inst.leds[i].state);
        }
    }
    led_critical_exit(pm);
}
