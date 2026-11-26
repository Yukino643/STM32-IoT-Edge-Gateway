#ifndef KEY_APP_H
#define KEY_APP_H

#include "bsp_system.h"

void key_app_init(void);
void key_app_task(void);
uint32_t key_app_get_dropped_events(void);
void key_rtos_task(void *pvParameters);

#endif
