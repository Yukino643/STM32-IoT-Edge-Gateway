#include "jy901s_app.h"

/* 应用只持有协议结果；接收队列、中断、收发恢复由 APP/uart_app 维护。 */
static bool initialized;
static bool have_angle;
static jy901s_angle_t angle;
static uint32_t last_angle_ms;
static uint32_t format_errors;

HAL_StatusTypeDef jy901s_app_init(void)
{
    if (initialized) {
        return HAL_BUSY;
    }
    jy901s_init();
    have_angle = false;
    last_angle_ms = 0U;
    format_errors = 0U;
    HAL_StatusTypeDef status = uart_rx_init_dma(&huart1, uart_rx_dma_buffer, sizeof(uart_rx_dma_buffer));
    initialized = (status == HAL_OK);
    return status;
}

jy901s_status_t jy901s_app_get_angle(jy901s_angle_t *output)
{
    if (output == NULL) {
        return JY901S_INVALID_ARGUMENT;
    }
    /* 一次拷贝整帧，避免读到不同帧的角度和时间戳。 */
    taskENTER_CRITICAL();
    const bool valid = have_angle;
    const uint32_t sampled_ms = last_angle_ms;
    const uint32_t now = HAL_GetTick();
    if (valid) {
        *output = angle;
    }
    taskEXIT_CRITICAL();

    if (!valid) {
        return JY901S_NO_DATA;
    }
    return ((uint32_t)(now - sampled_ms) > JY901S_OFFLINE_MS)
        ? JY901S_STALE : JY901S_OK;
}

jy901s_status_t jy901s_app_get_stats(jy901s_app_stats_t *output)
{
    if (output == NULL) {
        return JY901S_INVALID_ARGUMENT;
    }
    if (!initialized) {
        return JY901S_NO_DATA;
    }
    uart_stats_t transport;
    if (uart_get_stats(&huart1, &transport) != HAL_OK) {
        return JY901S_INVALID_ARGUMENT;
    }
    output->rx_bytes = transport.rx_bytes;
    output->rx_overflows = transport.rx_overflows;
    output->uart_errors = transport.uart_errors;
    output->rx_restart_errors = transport.rx_restart_errors;
    output->tx_errors = transport.tx_errors;
    output->tx_timeouts = transport.tx_timeouts;
    taskENTER_CRITICAL();
    output->format_errors = format_errors;
    output->last_angle_ms = last_angle_ms;
    jy901s_status_t status = jy901s_get_stats(&output->protocol);
    taskEXIT_CRITICAL();
    return status;
}

void jy901s_task(void)
{
    if (!initialized) {
        return;
    }
    bool broken = false;
    HAL_StatusTypeDef transport = uart_poll(&huart1, &broken);
    if (broken) {
        jy901s_reset_parser();
    }
    /* 恢复失败由串口应用模块计数并在下一次任务重试，本次不解析受损字节流。 */
    if (transport != HAL_OK) {
        return;
    }
    for (uint32_t budget = 0U; budget < UART_RX_CAPACITY; ++budget) {
        uint8_t byte;
        ringbuffer_status_t received = uart_read_byte(&huart1, &byte);
        if (received == RB_EMPTY || received == RB_NOT_READY) {
            break;
        }
        if (received != RB_OK) {
            ++format_errors;
            jy901s_reset_parser();
            break;
        }
        jy901s_status_t status = jy901s_input_byte(byte);
        if (status != JY901S_OK && status != JY901S_NO_DATA && status != JY901S_BAD_CHECKSUM) {
            ++format_errors;
        }
        jy901s_angle_t new_angle;
        if (jy901s_get_angle(&new_angle) == JY901S_OK) {
            taskENTER_CRITICAL();
            angle = new_angle;
            last_angle_ms = HAL_GetTick();
            have_angle = true;
            taskEXIT_CRITICAL();
        }
    }
}

void jy901s_rtos_task(void *pvParameters)
{
    (void)pvParameters;

    const TickType_t period = pdMS_TO_TICKS(2U);
    TickType_t last_wake = xTaskGetTickCount();

    configASSERT(period > 0U);

    for (;;) {
        /* 完成一次显示处理，内部仍沿用原来的刷新判断。 */
        jy901s_task();

        /* 超期时阻塞至少一个 tick，避免连续补跑占满 CPU。 */
        if (xTaskDelayUntil(&last_wake, period) == pdFALSE) {
            last_wake = xTaskGetTickCount();
            vTaskDelay(1U);
        }
    }
}
