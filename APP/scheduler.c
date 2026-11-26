#include "scheduler.h"

/* 与参考工程一致，由 scheduler.h 引入 bsp_system.h。 */
uint8_t task_num;

typedef struct {
    void (*task_func)(void);
    uint32_t rate_ms;
    uint32_t last_run;
} task_t;

static task_t scheduler_task[] = {
    {key_app_task, 1U, 0U},
    {led_app_task, 1U, 0U},
    {uart_proc, 1U, 0U},
    {tft_task, 1U, 0U},
};

_Static_assert(sizeof(scheduler_task) / sizeof(scheduler_task[0]) <= UINT8_MAX,
               "scheduler task count exceeds uint8_t");

void scheduler_init(void)
{
    uint32_t now = HAL_GetTick();
    task_num = (uint8_t)(sizeof(scheduler_task) / sizeof(scheduler_task[0]));
    for (uint8_t i = 0U; i < task_num; ++i) {
        scheduler_task[i].last_run = now;
    }
}

void scheduler_run(void)
{
    for (uint8_t i = 0U; i < task_num; ++i) {
        uint32_t now = HAL_GetTick();
        /* 无符号差值允许毫秒计数回绕；延误时不连续补跑，避免任务风暴。 */
        if ((uint32_t)(now - scheduler_task[i].last_run) >= scheduler_task[i].rate_ms) {
            scheduler_task[i].last_run = now;
            scheduler_task[i].task_func();
        }
    }
}
