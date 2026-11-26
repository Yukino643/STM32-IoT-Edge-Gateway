#ifndef DTU_APP_H
#define DTU_APP_H

#include "stm32f4xx_hal.h"

typedef struct {
    uint32_t telemetry_started;
    uint32_t telemetry_format_errors;
    uint32_t pong_started;
    uint32_t rejected_lines;
    uint32_t reply_overflows;
    uint32_t rx_discontinuities;
    uint32_t rx_poll_errors;
} dtu_app_stats_t;

extern volatile dtu_app_stats_t dtu_app_stats;

HAL_StatusTypeDef dtu_app_init(void);
void dtu_app_poll(void);
void dtu_rtos_task(void *parameters);

#endif
