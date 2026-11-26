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

static void log_i2c_scan(void)
{
    char message[UART_TX_CAPACITY];
    size_t used = sizeof("[ENV] I2C1 ACK") - 1U;
    memcpy(message, "[ENV] I2C1 ACK", used);
    unsigned found = 0U;
    unsigned stopped_at = 0U;
    HAL_StatusTypeDef status = HAL_OK;
    for (unsigned address = 0x08U; address <= 0x77U; ++address) {
        HAL_StatusTypeDef result = HAL_I2C_IsDeviceReady(&hi2c1, (uint16_t)(address << 1), 1U, 5U);
        if (result == HAL_OK) {
            ++found;
            /* The normal bus has only two devices. Leave room for the diagnostic suffix. */
            if (used + 3U < sizeof(message) - 32U) {
                int size = snprintf(message + used, sizeof(message) - used, " %02X", address);
                if (size != 3) {
                    ++environment_app_stats.log_drops;
                    return;
                }
                used += (size_t)size;
            }
        } else if (result != HAL_ERROR || HAL_I2C_GetError(&hi2c1) != HAL_I2C_ERROR_NONE) {
            stopped_at = address;
            status = result;
            break;
        }
    }
    int size = snprintf(message + used, sizeof(message) - used, " n=%u stop=%02X rc=%u\r\n",
                        found, stopped_at, (unsigned)status);
    send_log(message, sizeof(message), size < 0 ? size : (int)used + size);
}

static void log_sample(const aht20_bmp280_sample_t *reading, aht20_bmp280_status_t error,
                       const aht20_bmp280_t *sensor, aht20_bmp280_status_t aht_only)
{
    char message[UART_TX_CAPACITY];
    int size;
    if (error == AHT20_BMP280_OK || aht_only == AHT20_BMP280_OK) {
        int32_t t = reading->temperature_centi_c;
        unsigned long absolute_t = (unsigned long)(t < 0 ? -t : t);
        unsigned long h = reading->humidity_centi_pct;
        if (error == AHT20_BMP280_OK) {
            unsigned long p = reading->pressure_pa;
            size = snprintf(message, sizeof(message),
                            "[ENV] T=%s%lu.%02lu C H=%lu.%02lu %%RH P=%lu.%02lu hPa BMP=%s/%02X/58\r\n",
                            t < 0 ? "-" : "", absolute_t / 100UL, absolute_t % 100UL,
                            h / 100UL, h % 100UL, p / 100UL, p % 100UL,
                            sensor->bmp_uses_gpio ? "GPIO" : "HAL", (unsigned)(sensor->bmp_address >> 1));
            send_log(message, sizeof(message), size);
            return;
        }
        size = snprintf(message, sizeof(message),
                        "[ENV] AHT20 T=%s%lu.%02lu C H=%lu.%02lu %%RH P=unavailable\r\n",
                        t < 0 ? "-" : "", absolute_t / 100UL, absolute_t % 100UL,
                        h / 100UL, h % 100UL);
        send_log(message, sizeof(message), size);
    }
    if (error >= AHT20_BMP280_BMP_IO) {
        const bmp280_io_result_t *last = &sensor->bmp_last_io;
        if (sensor->bmp_gpio_attempted) {
            size = snprintf(message, sizeof(message),
                            "[ENV] BMP GPIO err=%u reg=%02X rc=%u 77=%u/%02X 76=%u/%02X\r\n",
                            (unsigned)error, (unsigned)last->reg, (unsigned)sensor->bmp_gpio_result,
                            (unsigned)sensor->bmp_gpio_probe[0], (unsigned)sensor->bmp_gpio_id[0],
                            (unsigned)sensor->bmp_gpio_probe[1], (unsigned)sensor->bmp_gpio_id[1]);
            send_log(message, sizeof(message), size);
            return;
        }
        const bmp280_io_result_t *first = &sensor->bmp_probe[0];
        const bmp280_io_result_t *second = &sensor->bmp_probe[1];
        /* Each probe shows address-only status, read status, error mask and chip ID. */
        if (second->address != 0U) {
            size = snprintf(message, sizeof(message),
                            "[ENV] BMP err=%u aht=%u addr=%02X reg=%02X rc=%u hal=%lX 77=%u/%u/%lX/%02X 76=%u/%u/%lX/%02X\r\n",
                            (unsigned)error, (unsigned)aht_only, (unsigned)last->address, (unsigned)last->reg,
                            (unsigned)last->status, (unsigned long)last->hal_error,
                            (unsigned)sensor->bmp_address_probe[0], (unsigned)first->status,
                            (unsigned long)first->hal_error, (unsigned)first->id,
                            (unsigned)sensor->bmp_address_probe[1], (unsigned)second->status,
                            (unsigned long)second->hal_error, (unsigned)second->id);
        } else {
            size = snprintf(message, sizeof(message),
                            "[ENV] BMP err=%u aht=%u addr=%02X reg=%02X rc=%u hal=%lX 77=%u/%u/%lX/%02X 76=-\r\n",
                            (unsigned)error, (unsigned)aht_only, (unsigned)last->address, (unsigned)last->reg,
                            (unsigned)last->status, (unsigned long)last->hal_error,
                            (unsigned)sensor->bmp_address_probe[0], (unsigned)first->status,
                            (unsigned long)first->hal_error, (unsigned)first->id);
        }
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
    bool scanned = false;
    const TickType_t period = pdMS_TO_TICKS(ENVIRONMENT_PERIOD_MS);
    configASSERT(period > 0U);

    wait_ms(ENVIRONMENT_POWER_ON_MS);
    TickType_t last_wake = xTaskGetTickCount();
    for (;;) {
        aht20_bmp280_sample_t reading = {0};
        aht20_bmp280_status_t status = AHT20_BMP280_OK;
        if (!initialized) {
            status = aht20_bmp280_init(&sensor, &hi2c1, wait_ms);
        }
        if (status == AHT20_BMP280_OK) {
            status = aht20_bmp280_read(&sensor, &reading);
        }
        initialized = (status == AHT20_BMP280_OK);
        aht20_bmp280_status_t aht_only = AHT20_BMP280_INVALID_ARGUMENT;
        if (status >= AHT20_BMP280_BMP_IO) {
            aht_only = aht20_bmp280_read_aht20(&hi2c1, wait_ms, &reading);
            if (!scanned) {
                scanned = true;
                log_i2c_scan();
            }
        }

        /* BMP 失败时也发布有效的温湿度。I2C 和日志均在临界区外。 */
        const bool have_sample = initialized || aht_only == AHT20_BMP280_OK;
        taskENTER_CRITICAL();
        if (have_sample) {
            latest = (environment_sample_t){
                .reading = reading,
                .sampled_ms = HAL_GetTick(),
                .pressure_valid = initialized
            };
            latest_status = ENVIRONMENT_APP_READY;
        } else {
            latest_status = ENVIRONMENT_APP_SENSOR_ERROR;
        }
        taskEXIT_CRITICAL();

        environment_app_stats.last_error = status;
        if (have_sample) {
            ++environment_app_stats.samples;
        }
        if (status != AHT20_BMP280_OK) {
            ++environment_app_stats.failures;
        }
        log_sample(&reading, status, &sensor, aht_only);

        if (xTaskDelayUntil(&last_wake, period) == pdFALSE) {
            last_wake = xTaskGetTickCount();
            vTaskDelay(1U);
        }
    }
}
