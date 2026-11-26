#ifndef LED_APP_H
#define LED_APP_H

#include "bsp_system.h"

void led_app_init(void);
void led_app_task(void);
void led_rtos_task(void *pvParameters);

#endif
