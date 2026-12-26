#include "led_app.h"
#include "environment_app.h"
#include "expansion_led.h"
#include "rs485_app.h"

#define LED_TOGGLE_PERIOD_MS 100U
#define LED_STARTUP_GRACE_MS 3000U
#define LED_BREATH_HALF_MS 1200U
#define LED_FLASH_HALF_MS 100U

static bool led_on;
static bool health_monitoring;
static bool expansion_fault;
static uint32_t last_toggle_ms;

void led_app_init(void)
{
    led_on = false;
    led_init();
    led_set(led_on);
    expansion_led_init();
    last_toggle_ms = HAL_GetTick();
}

static bool local_fault(void)
{
    environment_sample_t environment;
    modbus_sample_t modbus;
    const HAL_StatusTypeDef display_status = tft_app_get_status();
    return environment_app_get_sample(&environment) != ENVIRONMENT_APP_READY ||
           rs485_app_get_sample(&modbus) != MODBUS_OK ||
           display_status == HAL_ERROR || display_status == HAL_TIMEOUT;
}

void led_app_task(void)
{
    uint32_t now = HAL_GetTick();
    if ((uint32_t)(now - last_toggle_ms) >= LED_TOGGLE_PERIOD_MS) {
        last_toggle_ms = now;
        led_on = !led_on;
        led_set(led_on);
        health_monitoring |= now >= LED_STARTUP_GRACE_MS;
        expansion_fault = health_monitoring && local_fault();
    }

    if (expansion_fault) {
        expansion_led_set_brightness((now / LED_FLASH_HALF_MS) % 2U == 0U ? UINT8_MAX : 0U);
    } else {
        const uint32_t cycle = 2U * LED_BREATH_HALF_MS;
        const uint32_t phase = now % cycle;
        const uint32_t ramp = phase <= LED_BREATH_HALF_MS ? phase : cycle - phase;
        const uint32_t level = UINT8_MAX * ramp * ramp / (LED_BREATH_HALF_MS * LED_BREATH_HALF_MS);
        expansion_led_set_brightness((uint8_t)level);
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


