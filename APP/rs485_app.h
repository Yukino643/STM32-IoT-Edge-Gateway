#ifndef RS485_APP_H
#define RS485_APP_H

#include "usart.h"

#define RS485_MODBUS_UNIT 1U

typedef enum {
    MODBUS_WAITING = 0,
    MODBUS_OK,
    MODBUS_NO_RESPONSE,
    MODBUS_BAD_FRAME,
    MODBUS_BAD_CRC,
    MODBUS_EXCEPTION,
    MODBUS_BAD_VALUE,
    MODBUS_UART_ERROR,
    MODBUS_TX_ERROR,
    MODBUS_STALE,
    MODBUS_INVALID_ARGUMENT
} modbus_status_t;

typedef struct {
    uint32_t sampled_ms;
    uint32_t uart_rx_faults;
    int16_t temperature_deci_c;
    uint16_t humidity_deci_pct;
    uint8_t exception_code;
} modbus_sample_t;

typedef struct {
    uint32_t rx_faults;
    uint32_t replies;
    uint32_t response_timeouts;
    uint32_t frame_errors;
    uint32_t crc_errors;
    uint32_t exceptions;
    uint32_t log_drops;
    uint32_t tx_start_errors;
    uint32_t tx_timeouts;
    uint32_t tx_abort_errors;
} rs485_app_stats_t;

/* Initialize once before starting the scheduler. */
HAL_StatusTypeDef rs485_app_init(void);
void rs485_rtos_task(void *parameters);
/* Task context. OK supplies the reading, EXCEPTION the code, UART_ERROR RX flags. */
modbus_status_t rs485_app_get_sample(modbus_sample_t *output);

extern volatile rs485_app_stats_t rs485_app_stats;

#endif
