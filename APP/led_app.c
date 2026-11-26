#include "led_app.h"

#define LED_TOGGLE_PERIOD_MS 100U

static bool led_on;
static uint32_t last_toggle_ms;

void led_app_init(void)
{
    led_on = false;
    led_init();
    led_set(led_on);
    last_toggle_ms = HAL_GetTick();
}

void led_app_task(void)
{
    uint32_t now = HAL_GetTick();
    if ((uint32_t)(now - last_toggle_ms) >= LED_TOGGLE_PERIOD_MS) {
        last_toggle_ms = now;
        led_on = !led_on;
        led_set(led_on);
    }
}


void led_rtos_task(void *pvParameters)
{
    (void)pvParameters;

    const TickType_t period = pdMS_TO_TICKS(10U);
    TickType_t last_wake = xTaskGetTickCount();

    configASSERT(period > 0U);

    for (;;) {
        led_app_task();
        freertos_sample_resources();

        /* 按计划唤醒；执行超时时重新计时，避免连续补跑旧周期。 */
        if (xTaskDelayUntil(&last_wake, period) == pdFALSE) {
            last_wake = xTaskGetTickCount();
            vTaskDelay(1U);
        }
    }
}


