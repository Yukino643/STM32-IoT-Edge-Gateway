#include "environment_app.h"
#include "uart_app.h"

#define ENVIRONMENT_PERIOD_MS 2000U
#define ENVIRONMENT_STALE_MS (3U * ENVIRONMENT_PERIOD_MS)
#define ENVIRONMENT_POWER_ON_MS 100U

static environment_sample_t latest;
static environment_app_status_t latest_status;
volatile environment_app_stats_t environment_app_stats;

environment_app_status_t environment_app_get_sample(environment_sample_t *output)
{
    if (output == NULL) {
        return ENVIRONMENT_APP_INVALID_ARGUMENT;
    }

    taskENTER_CRITICAL();
    environment_app_status_t status = latest_status;
    if (status == ENVIRONMENT_APP_READY) {
        if ((uint32_t)(HAL_GetTick() - latest.sampled_ms) > ENVIRONMENT_STALE_MS) {
            status = ENVIRONMENT_APP_STALE;
        } else {
            *output = latest;
        }
    }
    taskEXIT_CRITICAL();
    return status;
}

static void wait_ms(uint32_t ms)
{
    /* 多等一拍，避免转换等待因调用时已接近 tick 边界而不足。 */
    vTaskDelay(pdMS_TO_TICKS(ms) + 1U);
}

static void send_log(const char *message, size_t capacity, int size)
{
    if (size <= 0 || (size_t)size >= capacity ||
        uart_transmit(&huart1, (const uint8_t *)message, (uint16_t)size) != HAL_OK) {
        ++environment_app_stats.log_drops;
    }
}

static void log_sample(uint32_t pressure_pa, aht20_bmp280_status_t error,
                       const aht20_bmp280_t *sensor)
{
    char message[UART_TX_CAPACITY];
    int size;
    if (error == AHT20_BMP280_OK) {
        const unsigned long p = pressure_pa;
        size = snprintf(message, sizeof(message),
                        "[ENV] P=%lu.%02lu hPa BMP=GPIO/%02X/58\r\n", p / 100UL, p % 100UL,
                        (unsigned)(sensor->bmp_address >> 1));
    } else if (error >= AHT20_BMP280_BMP_IO) {
        size = snprintf(message, sizeof(message),
                        "[ENV] BMP GPIO err=%u reg=%02X rc=%u 77=%u/%02X 76=%u/%02X\r\n",
                        (unsigned)error, (unsigned)sensor->bmp_last_io.reg, (unsigned)sensor->bmp_gpio_result,
                        (unsigned)sensor->bmp_gpio_probe[0], (unsigned)sensor->bmp_gpio_id[0],
                        (unsigned)sensor->bmp_gpio_probe[1], (unsigned)sensor->bmp_gpio_id[1]);
    } else {
        size = snprintf(message, sizeof(message), "[ENV] sensor error=%u\r\n", (unsigned)error);
    }
    send_log(message, sizeof(message), size);
}

void environment_rtos_task(void *parameters)
{
    (void)parameters;
    aht20_bmp280_t sensor;
    bool initialized = false;
    const TickType_t period = pdMS_TO_TICKS(ENVIRONMENT_PERIOD_MS);
    configASSERT(period > 0U);

    wait_ms(ENVIRONMENT_POWER_ON_MS);
    TickType_t last_wake = xTaskGetTickCount();
    for (;;) {
        uint32_t pressure_pa = 0U;
        aht20_bmp280_status_t status = AHT20_BMP280_OK;
        if (!initialized) {
            status = aht20_bmp280_init_pressure(&sensor, &hi2c1, wait_ms);
        }
        if (status == AHT20_BMP280_OK) {
            status = aht20_bmp280_read_pressure(&sensor, &pressure_pa);
        }
        initialized = (status == AHT20_BMP280_OK);

        /* I2C 和日志均在临界区外。 */
        taskENTER_CRITICAL();
        if (initialized) {
            latest = (environment_sample_t){
                .pressure_pa = pressure_pa,
                .sampled_ms = HAL_GetTick()
            };
            latest_status = ENVIRONMENT_APP_READY;
        } else {
            latest_status = ENVIRONMENT_APP_SENSOR_ERROR;
        }
        taskEXIT_CRITICAL();

        environment_app_stats.last_error = status;
        if (initialized) {
            ++environment_app_stats.samples;
        } else {
            ++environment_app_stats.failures;
        }
        log_sample(pressure_pa, status, &sensor);

        if (xTaskDelayUntil(&last_wake, period) == pdFALSE) {
            last_wake = xTaskGetTickCount();
            vTaskDelay(1U);
        }
    }
}
