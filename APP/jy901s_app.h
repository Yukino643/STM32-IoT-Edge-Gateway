#ifndef JY901S_APP_H
#define JY901S_APP_H

#include "bsp_system.h"

#define JY901S_PRINT_PERIOD_MS 200U
#define JY901S_OFFLINE_MS 1000U

typedef struct {
    uint32_t rx_bytes;
    uint32_t rx_overflows;
    uint32_t uart_errors;
    uint32_t rx_restart_errors;
    uint32_t tx_errors;
    uint32_t tx_timeouts;
    uint32_t format_errors;
    uint32_t last_angle_ms;
    jy901s_stats_t protocol;
} jy901s_app_stats_t;

/* USART1 初始化后调用；失败由调用者处理。重复初始化返回 HAL_BUSY。 */
HAL_StatusTypeDef jy901s_app_init(void);
/* 主循环任务，周期 1 ms；调用外部收发驱动并解析，周期输出由 uart_proc 负责。 */
void jy901s_task(void);
/* 以下接口只在主循环使用。STALE 表示角度超过 1 秒未更新。 */
jy901s_status_t jy901s_app_get_angle(jy901s_angle_t *angle);
jy901s_status_t jy901s_app_get_stats(jy901s_app_stats_t *stats);

void jy901s_rtos_task(void *pvParameters);

#endif
