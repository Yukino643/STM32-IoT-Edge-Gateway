#include "key_app.h"
#include "buzzer.h"
#include "expansion_key.h"

#define KEY_PRESSED_TEXT "KEY PA15 PRESSED\r\n"
#define KEY_RELEASED_TEXT "KEY PA15 RELEASED\r\n"
#define KEY_CLICK_MS 30U
#define KEY_CLICK_BUZZER_MODE BUZZER_PASSIVE_PWM

static uint32_t dropped_events;
static uint32_t click_started_ms;
static bool click_active;
static bool click_pending;

void key_app_init(void)
{
    dropped_events = 0U;
    key_init();
    expansion_key_init();
    if (buzzer_init(KEY_CLICK_BUZZER_MODE) != HAL_OK) {
        Error_Handler();
    }
}

static void key_click_poll(bool pressed)
{
    const uint32_t now = HAL_GetTick();
    click_pending |= pressed;
    if (click_active) {
        if (now - click_started_ms >= KEY_CLICK_MS) {
            buzzer_set(false);
            click_active = false;
        }
    } else if (click_pending) {
        click_pending = false;
        click_started_ms = now;
        click_active = true;
        buzzer_set(true);
    }
}

void key_app_task(void)
{
    static const tft_key_t screen_keys[] = {TFT_KEY_UP, TFT_KEY_DOWN, TFT_KEY_OK, TFT_KEY_BACK};
    key_event_t event = key_scan_event();
    const expansion_key_events_t expansion = expansion_key_scan();
    key_click_poll(event == KEY_EVENT_PRESSED || expansion.pressed != 0U);

    for (unsigned i = 0U; i < sizeof(screen_keys) / sizeof(screen_keys[0]); ++i) {
        if ((expansion.pressed & (1U << i)) != 0U && !tft_app_post_key(screen_keys[i])) {
            ++dropped_events;
        }
    }

    const char *text;
    uint16_t length;

    if (event == KEY_EVENT_PRESSED) {
        if (!tft_app_post_key(TFT_KEY_NEXT_PAGE)) {
            ++dropped_events;
        }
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
