#include "oled_app.h"

#define OLED_RETRY_MS 1000U

static uint32_t last_update;
static uint32_t retry_since;
static uint32_t app_errors;
static bool retry_required;
static HAL_StatusTypeDef app_status;
static char angle_text[3][17];

static void failed(HAL_StatusTypeDef status, uint32_t now)
{
    app_status = status;
    ++app_errors;
    retry_required = true;
    retry_since = now;
}

void oled_app_init(void)
{
    app_errors = 0U;
    last_update = HAL_GetTick() - OLED_ANGLE_PERIOD_MS;
    retry_required = false;
    HAL_StatusTypeDef status = oled_init();
    app_status = status == HAL_OK ? HAL_BUSY : status;
    if (status != HAL_OK) {
        failed(status, HAL_GetTick());
    }
}

static bool format_angle(size_t row, const char *label, float degrees)
{
    float scaled = degrees * 100.0f;
    long value = (long)(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
    unsigned long absolute = (unsigned long)(value < 0L ? -value : value);
    int count = snprintf(angle_text[row], sizeof(angle_text[row]), "%s %c%3lu.%02lu",
                         label, value < 0L ? '-' : '+', absolute / 100UL, absolute % 100UL);
    return count > 0 && (size_t)count < sizeof(angle_text[row]);
}

static HAL_StatusTypeDef draw_angles(void)
{
    jy901s_angle_t angle;
    jy901s_status_t sensor = jy901s_app_get_angle(&angle);
    const char *header = sensor == JY901S_OK ? "JY901S | LIVE   deg" :
                         sensor == JY901S_STALE ? "JY901S | STALE  deg" : "JY901S | NO DATA";
    if (sensor == JY901S_OK) {
        if (!format_angle(0U, "Roll ", angle.roll) ||
            !format_angle(1U, "Pitch", angle.pitch) ||
            !format_angle(2U, "Yaw  ", angle.yaw)) {
            return HAL_ERROR;
        }
    } else {
        memcpy(angle_text[0], "Roll   ---.--", sizeof("Roll   ---.--"));
        memcpy(angle_text[1], "Pitch  ---.--", sizeof("Pitch  ---.--"));
        memcpy(angle_text[2], "Yaw    ---.--", sizeof("Yaw    ---.--"));
    }
    HAL_StatusTypeDef status = oled_clear();
    if (status != HAL_OK) { return status; }
    status = oled_text(0U, 0U, header, 8U);
    for (size_t i = 0U; status == HAL_OK && i < 3U; ++i) {
        status = oled_text(0U, (uint8_t)(2U + i * 2U), angle_text[i], 16U);
    }
    return status == HAL_OK ? oled_present() : status;
}

void oled_task(void)
{
    uint32_t now = HAL_GetTick();
    if (retry_required) {
        if ((uint32_t)(now - retry_since) < OLED_RETRY_MS) { return; }
        HAL_StatusTypeDef status = oled_init();
        if (status != HAL_OK) { failed(status, now); return; }
        retry_required = false;
        app_status = HAL_BUSY;
        last_update = now - OLED_ANGLE_PERIOD_MS;
    }
    HAL_StatusTypeDef status = oled_poll();
    if (status == HAL_BUSY) { return; }
    if (status != HAL_OK) { failed(status, now); return; }
    app_status = HAL_OK;
    if ((uint32_t)(now - last_update) < OLED_ANGLE_PERIOD_MS) { return; }
    /* 一帧使用同一份角度快照；忙时不排队旧帧，恢复后直接显示最新值。 */
    last_update = now;
    status = draw_angles();
    if (status != HAL_OK) { failed(status, now); }
}


void oled_rtos_task(void *pvParameters)
{
    (void)pvParameters;

    const TickType_t period = pdMS_TO_TICKS(2U);
    TickType_t last_wake = xTaskGetTickCount();

    configASSERT(period > 0U);

    for (;;) {
        /* 完成一次显示处理，内部仍沿用原来的刷新判断。 */
        oled_task();

        /* 超期时阻塞至少一个 tick，避免连续补跑占满 CPU。 */
        if (xTaskDelayUntil(&last_wake, period) == pdFALSE) {
            last_wake = xTaskGetTickCount();
            vTaskDelay(1U);
        }
    }
}

uint32_t oled_app_get_errors(void) { return app_errors; }
HAL_StatusTypeDef oled_app_get_status(void) { return app_status; }
