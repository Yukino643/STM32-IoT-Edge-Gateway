#ifndef ENVIRONMENT_APP_H
#define ENVIRONMENT_APP_H

#include "aht20_bmp280.h"

typedef enum {
    ENVIRONMENT_APP_NO_SAMPLE = 0,
    ENVIRONMENT_APP_READY,
    ENVIRONMENT_APP_SENSOR_ERROR,
    ENVIRONMENT_APP_STALE,
    ENVIRONMENT_APP_INVALID_ARGUMENT
} environment_app_status_t;

typedef struct {
    aht20_bmp280_sample_t reading;
    uint32_t sampled_ms;
    bool pressure_valid;
} environment_sample_t;

typedef struct {
    uint32_t samples;
    uint32_t failures;
    uint32_t log_drops;
    aht20_bmp280_status_t last_error;
} environment_app_stats_t;

/* 由环境采样任务更新，供调试器查看。 */
extern volatile environment_app_stats_t environment_app_stats;

/* 仅在任务中调用。READY 表示温湿度有效，气压由 pressure_valid 标记。 */
environment_app_status_t environment_app_get_sample(environment_sample_t *output);
void environment_rtos_task(void *parameters);

#endif
