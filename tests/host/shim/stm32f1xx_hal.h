#ifndef STM32F1XX_HAL_SHIM_H
#define STM32F1XX_HAL_SHIM_H
#include <stdint.h>

typedef struct {
    int dummy;
} ADC_HandleTypeDef;

typedef enum {
    HAL_OK    = 0,
    HAL_ERROR = 1
} HAL_StatusTypeDef;

HAL_StatusTypeDef HAL_ADC_Start(ADC_HandleTypeDef* hadc);
HAL_StatusTypeDef HAL_ADC_Stop(ADC_HandleTypeDef* hadc);
HAL_StatusTypeDef HAL_ADC_PollForConversion(ADC_HandleTypeDef* hadc, uint32_t timeout);
uint32_t HAL_ADC_GetValue(ADC_HandleTypeDef* hadc);

#endif /* STM32F1XX_HAL_SHIM_H */
