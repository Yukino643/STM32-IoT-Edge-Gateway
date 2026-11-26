#ifndef OLED_APP_H
#define OLED_APP_H

#include "bsp_system.h"

#define OLED_ANGLE_PERIOD_MS 20U
/* 外设初始化后调用；原调度器每1ms调用oled_task，不在ISR里绘制。 */
void oled_app_init(void);
void oled_task(void);
uint32_t oled_app_get_errors(void);
HAL_StatusTypeDef oled_app_get_status(void);
void oled_rtos_task(void *pvParameters);

#endif
