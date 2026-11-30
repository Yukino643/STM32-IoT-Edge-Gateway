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
    uint32_t pressure_pa;
    uint32_t sampled_ms;
} environment_sample_t;

typedef struct {
    uint32_t samples;
    uint32_t failures;
    uint32_t log_drops;
    aht20_bmp280_status_t last_error;
} environment_app_stats_t;

/* 由环境采样任务更新，供调试器查看。 */
extern volatile environment_app_stats_t environment_app_stats;

/* 仅在任务中调用。READY 时输出一份有效的 BMP280 气压样本。 */
environment_app_status_t environment_app_get_sample(environment_sample_t *output);
void environment_rtos_task(void *parameters);

#endif
