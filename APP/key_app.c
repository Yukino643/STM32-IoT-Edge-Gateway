#include "key_app.h"

#define KEY_PRESSED_TEXT "KEY PA15 PRESSED\r\n"
#define KEY_RELEASED_TEXT "KEY PA15 RELEASED\r\n"
static uint32_t dropped_events;

void key_app_init(void)
{
    dropped_events = 0U;
    key_init();
}

void key_app_task(void)
{
    key_event_t event = key_scan_event();
    const char *text;
    uint16_t length;

    if (event == KEY_EVENT_PRESSED) {
        tft_app_next_animation();
        text = KEY_PRESSED_TEXT;
        length = (uint16_t)(sizeof(KEY_PRESSED_TEXT) - 1U);
    } else if (event == KEY_EVENT_RELEASED) {
        text = KEY_RELEASED_TEXT;
        length = (uint16_t)(sizeof(KEY_RELEASED_TEXT) - 1U);
    } else {
        return;
    }

    /* 队列满时记录丢失，按键扫描和切换动画继续运行。 */
    if (uart_transmit(&huart1, (const uint8_t *)text, length) != HAL_OK) {
        ++dropped_events;
    }
}

uint32_t key_app_get_dropped_events(void)
{
    return dropped_events;
}

void key_rtos_task(void *pvParameters)
{
    (void)pvParameters;

    const TickType_t period = pdMS_TO_TICKS(10U);
    TickType_t last_wake = xTaskGetTickCount();

    configASSERT(period > 0U);

    for (;;) {
        key_app_task();

        /* 按计划唤醒；执行超时时重新计时，避免连续补跑旧周期。 */
        if (xTaskDelayUntil(&last_wake, period) == pdFALSE) {
            last_wake = xTaskGetTickCount();
            vTaskDelay(1U);
        }
    }
}
