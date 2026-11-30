#include "rs485_app.h"
#include "uart_app.h"

#define MODBUS_READ_HOLDING 0x03U
#define KTH2_TEMPERATURE_REGISTER 0x0300U
#define KTH2_REGISTER_COUNT 2U
#define KTH2_DATA_BYTES (2U * KTH2_REGISTER_COUNT)
#define MODBUS_REPLY_BYTES (3U + KTH2_DATA_BYTES + 2U)
#define MODBUS_EXCEPTION_BYTES 5U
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
    uint8_t request[] = {
        RS485_MODBUS_UNIT, MODBUS_READ_HOLDING,
        (uint8_t)(KTH2_TEMPERATURE_REGISTER >> 8U), (uint8_t)KTH2_TEMPERATURE_REGISTER,
        0U, KTH2_REGISTER_COUNT, 0U, 0U
    };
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

static modbus_status_t decode_response(const uint8_t *frame, size_t length, modbus_sample_t *sample)
{
    if ((length != MODBUS_EXCEPTION_BYTES && length != MODBUS_REPLY_BYTES) ||
        frame[0] != RS485_MODBUS_UNIT) {
        return MODBUS_BAD_FRAME;
    }
    const uint16_t received_crc = (uint16_t)frame[length - 2U] |
                                  ((uint16_t)frame[length - 1U] << 8U);
    if (modbus_crc(frame, length - 2U) != received_crc) {
        return MODBUS_BAD_CRC;
    }
    if (length == MODBUS_EXCEPTION_BYTES && frame[1] == (MODBUS_READ_HOLDING | 0x80U)) {
        sample->exception_code = frame[2];
        return MODBUS_EXCEPTION;
    }
    if (length != MODBUS_REPLY_BYTES || frame[1] != MODBUS_READ_HOLDING || frame[2] != KTH2_DATA_BYTES) {
        return MODBUS_BAD_FRAME;
    }

    const uint16_t raw_temperature = ((uint16_t)frame[3] << 8U) | frame[4];
    const uint16_t humidity = ((uint16_t)frame[5] << 8U) | frame[6];
    /* 按 16 位补码解码，避免把超出范围的无符号数直接转为有符号类型。 */
    const int32_t temperature = raw_temperature < 0x8000U
                                ? (int32_t)raw_temperature : (int32_t)raw_temperature - 65536L;
    if (temperature < -400 || temperature > 850 || humidity > 1000U) {
        return MODBUS_BAD_VALUE;
    }
    sample->temperature_deci_c = (int16_t)temperature;
    sample->humidity_deci_pct = humidity;
    return MODBUS_OK;
}

static modbus_status_t read_response(modbus_sample_t *sample)
{
    uint8_t frame[MODBUS_REPLY_BYTES];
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
        /* 9600 8N1 下，3.5 个字符约 3.65 ms，保留 5 ms 的收帧间隔。 */
        if (length != 0U &&
            (TickType_t)(xTaskGetTickCount() - last_rx_tick) >= pdMS_TO_TICKS(MODBUS_FRAME_GAP_MS)) {
            break;
        }
        vTaskDelay(1U);
    }

    if (length == 0U) {
        return MODBUS_NO_RESPONSE;
    }
    if ((TickType_t)(xTaskGetTickCount() - last_rx_tick) < pdMS_TO_TICKS(MODBUS_FRAME_GAP_MS)) {
        return MODBUS_BAD_FRAME;
    }
    return decode_response(frame, length, sample);
}

static void report(modbus_status_t status, modbus_sample_t sample)
{
    if (status == MODBUS_OK) {
        sample.sampled_ms = HAL_GetTick();
    } else if (status == MODBUS_UART_ERROR) {
        uart_stats_t transport;
        sample.uart_rx_faults = UART_RX_FAULT_POLL;
        if (uart_get_stats(&huart3, &transport) == HAL_OK && transport.last_rx_faults != 0U) {
            sample.uart_rx_faults = transport.last_rx_faults;
        }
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
        length = snprintf(message, sizeof(message), "[KTH2-R] T_x10=%d H_x10=%u\r\n",
                          (int)sample.temperature_deci_c, (unsigned)sample.humidity_deci_pct);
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
        length = snprintf(message, sizeof(message), "[MODBUS] id=1 exception=0x%02X\r\n",
                          (unsigned)sample.exception_code);
        break;
    case MODBUS_BAD_VALUE:
        ++rs485_app_stats.frame_errors;
        length = snprintf(message, sizeof(message), "[KTH2-R] measurement out of range\r\n");
        break;
    case MODBUS_TX_ERROR:
        length = snprintf(message, sizeof(message), "[MODBUS] id=1 UART TX error\r\n");
        break;
    case MODBUS_UART_ERROR:
    default:
        ++rs485_app_stats.rx_faults;
        length = snprintf(message, sizeof(message), "[MODBUS] id=1 UART RX error=0x%03lX\r\n",
                          (unsigned long)sample.uart_rx_faults);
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
        modbus_sample_t sample = {0};
        bool broken = false;
        if (uart_poll(&huart3, &broken) != HAL_OK || broken) {
            report(MODBUS_UART_ERROR, sample);
        } else {
            uint8_t byte;
            if (uart_read_byte(&huart3, &byte) == RB_OK) {
                for (size_t remaining = UART_RX_CAPACITY - 1U; remaining != 0U; --remaining) {
                    if (uart_read_byte(&huart3, &byte) != RB_OK) {
                        break;
                    }
                }
                report(MODBUS_BAD_FRAME, sample);
            } else if (send_request()) {
                const modbus_status_t status = read_response(&sample);
                report(status, sample);
            } else {
                report(MODBUS_TX_ERROR, sample);
            }
        }
        if (xTaskDelayUntil(&next_poll, period) == pdFALSE) {
            next_poll = xTaskGetTickCount();
            vTaskDelay(pdMS_TO_TICKS(MODBUS_FRAME_GAP_MS));
        }
    }
}
