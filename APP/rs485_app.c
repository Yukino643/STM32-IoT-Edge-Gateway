#include "rs485_app.h"
#include "uart_app.h"

#define MODBUS_UNIT 1U
#define MODBUS_READ_HOLDING 0x03U
#define MODBUS_POLL_MS 1000U
#define MODBUS_FRAME_GAP_MS 5U
#define MODBUS_TX_TIMEOUT_MS 40U
#define MODBUS_RX_TIMEOUT_MS 300U
#define MODBUS_STALE_MS (3U * MODBUS_POLL_MS)

static TaskHandle_t rs485_task_handle;
static modbus_status_t latest_status;
static modbus_sample_t latest_sample;
volatile rs485_app_stats_t rs485_app_stats;

modbus_status_t rs485_app_get_sample(modbus_sample_t *output)
{
    if (output == NULL) {
        return MODBUS_INVALID_ARGUMENT;
    }
    taskENTER_CRITICAL();
    modbus_status_t status = latest_status;
    if (status == MODBUS_OK &&
        (uint32_t)(HAL_GetTick() - latest_sample.sampled_ms) >= MODBUS_STALE_MS) {
        status = MODBUS_STALE;
    }
    *output = status == MODBUS_STALE ? (modbus_sample_t){0} : latest_sample;
    taskEXIT_CRITICAL();
    return status;
}

static uint16_t modbus_crc(const uint8_t *data, size_t length)
{
    uint16_t crc = 0xFFFFU;
    for (size_t i = 0U; i < length; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0U; bit < 8U; ++bit) {
            crc = (uint16_t)((crc >> 1U) ^ ((crc & 1U) != 0U ? 0xA001U : 0U));
        }
    }
    return crc;
}

HAL_StatusTypeDef rs485_app_init(void)
{
    HAL_StatusTypeDef status = rs485_uart_init();
    if (status != HAL_OK) {
        return status;
    }
    return uart_rx_init_it(&huart3);
}

void HAL_UART_TxCpltCallback(UART_HandleTypeDef *uart)
{
    if (uart == &huart3) {
        /* TC 触发后，最后一个停止位已发送完毕。 */
        rs485_uart_set_tx(false);
        if (rs485_task_handle != NULL) {
            BaseType_t task_woken = pdFALSE;
            vTaskNotifyGiveFromISR(rs485_task_handle, &task_woken);
            portYIELD_FROM_ISR(task_woken);
        }
    }
}

static bool send_request(void)
{
    uint8_t request[] = {MODBUS_UNIT, MODBUS_READ_HOLDING, 0U, 0U, 0U, 1U, 0U, 0U};
    uint16_t crc = modbus_crc(request, sizeof(request) - 2U);
    request[6] = (uint8_t)crc;
    request[7] = (uint8_t)(crc >> 8U);

    (void)ulTaskNotifyTake(pdTRUE, 0U);
    rs485_uart_set_tx(true);
    if (uart_try_transmit_owned(&huart3, request, sizeof(request)) != HAL_OK) {
        rs485_uart_set_tx(false);
        ++rs485_app_stats.tx_start_errors;
        return false;
    }
    if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(MODBUS_TX_TIMEOUT_MS)) != 0U) {
        return true;
    }

    ++rs485_app_stats.tx_timeouts;
    rs485_uart_set_tx(false);
    if (HAL_UART_AbortTransmit(&huart3) != HAL_OK) {
        ++rs485_app_stats.tx_abort_errors;
    }
    return false;
}

static modbus_status_t read_response(uint16_t *value)
{
    uint8_t frame[7];
    size_t length = 0U;
    const TickType_t start = xTaskGetTickCount();
    TickType_t last_rx_tick = start;

    while ((TickType_t)(xTaskGetTickCount() - start) < pdMS_TO_TICKS(MODBUS_RX_TIMEOUT_MS)) {
        bool broken = false;
        if (uart_poll(&huart3, &broken) != HAL_OK || broken) {
            return MODBUS_UART_ERROR;
        }

        uint8_t byte;
        while (uart_read_byte(&huart3, &byte) == RB_OK) {
            if (length == sizeof(frame)) {
                return MODBUS_BAD_FRAME;
            }
            frame[length++] = byte;
            last_rx_tick = xTaskGetTickCount();
        }
        /* 9600 8E1 的 3.5 字符约 4 ms。完整帧还须经过空闲间隔。 */
        if (length != 0U &&
            (TickType_t)(xTaskGetTickCount() - last_rx_tick) >= pdMS_TO_TICKS(MODBUS_FRAME_GAP_MS)) {
            break;
        }
        vTaskDelay(1U);
    }

    if (length == 0U) {
        return MODBUS_NO_RESPONSE;
    }
    if ((length != 5U && length != sizeof(frame)) || frame[0] != MODBUS_UNIT ||
        (TickType_t)(xTaskGetTickCount() - last_rx_tick) < pdMS_TO_TICKS(MODBUS_FRAME_GAP_MS)) {
        return MODBUS_BAD_FRAME;
    }
    uint16_t received_crc = (uint16_t)frame[length - 2U] |
                            ((uint16_t)frame[length - 1U] << 8U);
    if (modbus_crc(frame, length - 2U) != received_crc) {
        return MODBUS_BAD_CRC;
    }
    if (length == 5U && frame[1] == (MODBUS_READ_HOLDING | 0x80U)) {
        *value = frame[2];
        return MODBUS_EXCEPTION;
    }
    if (length != sizeof(frame) || frame[1] != MODBUS_READ_HOLDING || frame[2] != 2U) {
        return MODBUS_BAD_FRAME;
    }

    *value = ((uint16_t)frame[3] << 8U) | frame[4];
    return MODBUS_OK;
}

static void report(modbus_status_t status, uint16_t value)
{
    modbus_sample_t sample = {0};
    if (status == MODBUS_OK) {
        sample.raw = value;
        sample.sampled_ms = HAL_GetTick();
    } else if (status == MODBUS_EXCEPTION) {
        sample.exception_code = (uint8_t)value;
    }
    taskENTER_CRITICAL();
    latest_sample = sample;
    latest_status = status;
    taskEXIT_CRITICAL();

    char message[70];
    int length;
    switch (status) {
    case MODBUS_OK:
        ++rs485_app_stats.replies;
        length = snprintf(message, sizeof(message), "[MODBUS] id=1 reg=0 raw=%u\r\n", (unsigned)value);
        break;
    case MODBUS_NO_RESPONSE:
        ++rs485_app_stats.response_timeouts;
        length = snprintf(message, sizeof(message), "[MODBUS] id=1 response timeout\r\n");
        break;
    case MODBUS_BAD_FRAME:
        ++rs485_app_stats.frame_errors;
        length = snprintf(message, sizeof(message), "[MODBUS] id=1 invalid frame\r\n");
        break;
    case MODBUS_BAD_CRC:
        ++rs485_app_stats.crc_errors;
        length = snprintf(message, sizeof(message), "[MODBUS] id=1 CRC error\r\n");
        break;
    case MODBUS_EXCEPTION:
        ++rs485_app_stats.exceptions;
        length = snprintf(message, sizeof(message), "[MODBUS] id=1 exception=0x%02X\r\n", (unsigned)value);
        break;
    case MODBUS_TX_ERROR:
        length = snprintf(message, sizeof(message), "[MODBUS] id=1 UART TX error\r\n");
        break;
    case MODBUS_UART_ERROR:
    default:
        ++rs485_app_stats.rx_faults;
        length = snprintf(message, sizeof(message), "[MODBUS] id=1 UART RX error\r\n");
        break;
    }

    if (length <= 0 || (size_t)length >= sizeof(message) ||
        uart_transmit(&huart1, (const uint8_t *)message, (uint16_t)length) != HAL_OK) {
        ++rs485_app_stats.log_drops;
    }
}

void rs485_rtos_task(void *parameters)
{
    (void)parameters;
    rs485_task_handle = xTaskGetCurrentTaskHandle();
    TickType_t next_poll = xTaskGetTickCount();
    const TickType_t period = pdMS_TO_TICKS(MODBUS_POLL_MS);

    for (;;) {
        /* 清理上一轮的迟到字节，留出总线空闲窗口再发下一条请求。 */
        bool broken = false;
        if (uart_poll(&huart3, &broken) != HAL_OK || broken) {
            report(MODBUS_UART_ERROR, 0U);
        } else {
            uint8_t byte;
            if (uart_read_byte(&huart3, &byte) == RB_OK) {
                for (size_t remaining = UART_RX_CAPACITY - 1U; remaining != 0U; --remaining) {
                    if (uart_read_byte(&huart3, &byte) != RB_OK) {
                        break;
                    }
                }
                report(MODBUS_BAD_FRAME, 0U);
            } else if (send_request()) {
                uint16_t value = 0U;
                modbus_status_t status = read_response(&value);
                report(status, value);
            } else {
                report(MODBUS_TX_ERROR, 0U);
            }
        }
        if (xTaskDelayUntil(&next_poll, period) == pdFALSE) {
            next_poll = xTaskGetTickCount();
            vTaskDelay(pdMS_TO_TICKS(MODBUS_FRAME_GAP_MS));
        }
    }
}
