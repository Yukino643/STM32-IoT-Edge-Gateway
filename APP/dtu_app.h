#ifndef DTU_APP_H
#define DTU_APP_H

#include <stdbool.h>
#include "stm32f4xx_hal.h"

#define DTU_REPORT_COUNT 4U

typedef struct {
    uint32_t sequence;
    uint32_t sent_ms;
    uint32_t pressure_pa;
    int16_t temperature_deci_c;
    uint16_t humidity_deci_pct;
    bool has_modbus;
    bool has_pressure;
} dtu_report_t;

typedef struct {
    uint32_t telemetry_started;
    uint32_t telemetry_format_errors;
    uint32_t pong_started;
    uint32_t rejected_lines;
    uint32_t reply_overflows;
    uint32_t rx_discontinuities;
    uint32_t rx_poll_errors;
    uint32_t backlog_dropped;
    uint32_t backlog_acked;
    uint32_t backlog_rng_errors;
} dtu_app_stats_t;

extern volatile dtu_app_stats_t dtu_app_stats;

HAL_StatusTypeDef dtu_app_init(void);
void dtu_app_poll(void);
bool dtu_app_next_report(uint32_t after, dtu_report_t *report);
void dtu_rtos_task(void *parameters);

#endif
