#include "dtu_app.h"
#include "uart_app.h"

#if __has_include("dtu_telemetry_local.h")
#include "dtu_telemetry_local.h"
#endif

#ifdef DTU_GATEWAY_TOKEN
#include "environment_app.h"
#include "rs485_app.h"
#endif

#define DTU_POLL_MS 2U
#define DTU_TELEMETRY_PERIOD_MS 1000U
#define DTU_RS485_PERIOD_MS 2000U
#define DTU_TX_GAP_MS 200U
#define DTU_MAX_PENDING_REPLIES 8U

static const uint8_t ping[] = "ping-mqtt";
static const uint8_t pong[] = "pong-f407";

static uint8_t dma_rx[UART_RX_CAPACITY];
static uint8_t line[sizeof(ping)];
static size_t line_size;
static bool discard_line;
static uint8_t pending_replies;
static uint32_t last_tx_ms;
#ifdef DTU_GATEWAY_TOKEN
static uint32_t last_telemetry_ms;
static uint32_t last_rs485_ms;
static bool have_sent_modbus;
static uint32_t last_sent_modbus_ms;
static bool have_sent_pressure;
static uint32_t last_sent_pressure_ms;
#define DTU_JSON "{\"device_id\":\"gateway-01\",\"token\":\"" DTU_GATEWAY_TOKEN "\""
#define DTU_ENV_METRICS DTU_JSON ",\"temperature\":%s%u.%u,\"humidity\":%u.%u"
#define DTU_RS485_JSON DTU_JSON ",\"rs485\":{\"station\":%u,\"status\":\"%s\""
_Static_assert(sizeof(DTU_JSON ",\"temperature\":-273.15,\"humidity\":100.00,\"pressure_hpa\":1100.00}\n") <=
               UART_TX_CAPACITY, "Environment frame must fit the USART2 TX buffer");
_Static_assert(sizeof(DTU_JSON ",\"rs485\":{\"station\":247,\"status\":\"ok\",\"raw\":65535,\"age_ms\":4294967295}}\n") <=
               UART_TX_CAPACITY, "RS485 frame must fit the USART2 TX buffer");
#endif

/* 由 DTU 任务更新，供调试器查看。 */
volatile dtu_app_stats_t dtu_app_stats;

HAL_StatusTypeDef dtu_app_init(void)
{
    HAL_StatusTypeDef status = uart_rx_init_dma(&huart2, dma_rx, sizeof(dma_rx));
    if (status == HAL_OK) {
        last_tx_ms = HAL_GetTick();
#ifdef DTU_GATEWAY_TOKEN
        last_telemetry_ms = last_tx_ms;
        last_rs485_ms = last_tx_ms;
#endif
    }
    return status;
}

static void accept_byte(uint8_t byte)
{
    if (byte == '\n') {
        if (!discard_line) {
            size_t length = line_size;
            if (length > 0U && line[length - 1U] == '\r') {
                --length;
            }
            if (length == sizeof(ping) - 1U && memcmp(line, ping, length) == 0) {
                if (pending_replies < DTU_MAX_PENDING_REPLIES) {
                    ++pending_replies;
                } else {
                    ++dtu_app_stats.reply_overflows;
                }
            } else if (length != 0U) {
                ++dtu_app_stats.rejected_lines;
            }
        }
        line_size = 0U;
        discard_line = false;
    } else if (!discard_line) {
#ifdef DTU_GATEWAY_TOKEN
        if (line_size == 0U && byte == '{') {
            /* 服务端 JSON 回执按换行分帧，与文本 ping 指令分开处理。 */
            discard_line = true;
            return;
        }
#endif
        if (line_size < sizeof(line)) {
            line[line_size++] = byte;
        } else {
            ++dtu_app_stats.rejected_lines;
            discard_line = true;
        }
    }
}

static void poll_rx(void)
{
    bool broken = false;
    HAL_StatusTypeDef status = uart_poll(&huart2, &broken);
    if (broken) {
        /* 丢字节后，等下一处行界再恢复解析。 */
        line_size = 0U;
        discard_line = true;
        ++dtu_app_stats.rx_discontinuities;
    }
    if (status != HAL_OK) {
        ++dtu_app_stats.rx_poll_errors;
        return;
    }

    for (size_t remaining = UART_RX_CAPACITY; remaining != 0U; --remaining) {
        uint8_t byte;
        if (uart_read_byte(&huart2, &byte) != RB_OK) {
            break;
        }
        accept_byte(byte);
    }
}

#ifdef DTU_GATEWAY_TOKEN
static int format_environment(char *payload, size_t capacity, const modbus_sample_t *sample,
                              const environment_sample_t *pressure)
{
    if (sample == NULL) {
        const unsigned long p = pressure->pressure_pa;
        return snprintf(payload, capacity, DTU_JSON ",\"pressure_hpa\":%lu.%02lu}\n",
                        p / 100UL, p % 100UL);
    }

    const int t = sample->temperature_deci_c;
    const unsigned h = sample->humidity_deci_pct;
    const char *sign = t < 0 ? "-" : "";
    const unsigned absolute_t = (unsigned)(t < 0 ? -t : t);
    if (pressure != NULL) {
        const unsigned long p = pressure->pressure_pa;
        return snprintf(payload, capacity, DTU_ENV_METRICS ",\"pressure_hpa\":%lu.%02lu}\n",
                        sign, absolute_t / 10U, absolute_t % 10U, h / 10U, h % 10U,
                        p / 100UL, p % 100UL);
    }
    return snprintf(payload, capacity, DTU_ENV_METRICS "}\n",
                    sign, absolute_t / 10U, absolute_t % 10U, h / 10U, h % 10U);
}

static int format_rs485(char *payload, size_t capacity)
{
    modbus_sample_t sample;
    const modbus_status_t status = rs485_app_get_sample(&sample);
    const char *state;
    switch (status) {
    case MODBUS_OK:
        /* 兼容现有 RS485 状态接口，raw 保留温度寄存器的原始位模式。 */
        return snprintf(payload, capacity, DTU_RS485_JSON ",\"raw\":%u,\"age_ms\":%lu}}\n",
                        (unsigned)RS485_MODBUS_UNIT, "ok", (unsigned)(uint16_t)sample.temperature_deci_c,
                        (unsigned long)(uint32_t)(HAL_GetTick() - sample.sampled_ms));
    case MODBUS_WAITING:
        state = "waiting";
        break;
    case MODBUS_NO_RESPONSE:
        state = "timeout";
        break;
    case MODBUS_STALE:
        state = "stale";
        break;
    default:
        state = "error";
        break;
    }
    return snprintf(payload, capacity, DTU_RS485_JSON "}}\n", (unsigned)RS485_MODBUS_UNIT, state);
}
#endif

void dtu_app_poll(void)
{
    poll_rx();

    uint32_t now = HAL_GetTick();
    bool have_reply = pending_replies != 0U;
    if ((uint32_t)(now - last_tx_ms) < DTU_TX_GAP_MS) {
        return;
    }
#ifdef DTU_GATEWAY_TOKEN
    const bool environment_due = (uint32_t)(now - last_telemetry_ms) >= DTU_TELEMETRY_PERIOD_MS;
    const bool rs485_due = (uint32_t)(now - last_rs485_ms) >= DTU_RS485_PERIOD_MS;
    if (!have_reply && !environment_due && !rs485_due) {
        return;
    }
#else
    if (!have_reply) {
        return;
    }
#endif

    /* 拉开发送间隔，供 DTU 分开打包短消息。 */
    HAL_StatusTypeDef status;
#ifdef DTU_GATEWAY_TOKEN
    modbus_sample_t sample;
    environment_sample_t pressure;
    bool send_modbus = false;
    bool send_pressure = false;
#endif
    if (have_reply) {
        status = uart_try_transmit_owned(&huart2, pong, sizeof(pong) - 1U);
#ifdef DTU_GATEWAY_TOKEN
    } else {
        char payload[UART_TX_CAPACITY];
        if (environment_due) {
            send_modbus = rs485_app_get_sample(&sample) == MODBUS_OK &&
                          (!have_sent_modbus || sample.sampled_ms != last_sent_modbus_ms);
            send_pressure = environment_app_get_sample(&pressure) == ENVIRONMENT_APP_READY &&
                            (!have_sent_pressure || pressure.sampled_ms != last_sent_pressure_ms);
            if (!send_modbus && !send_pressure) {
                last_telemetry_ms = now;
            }
        }
        const bool send_environment = send_modbus || send_pressure;
        if (!send_environment && !rs485_due) {
            return;
        }
        uint32_t *last_report_ms = send_environment ? &last_telemetry_ms : &last_rs485_ms;
        const int length = send_environment ? format_environment(payload, sizeof(payload),
                                                                  send_modbus ? &sample : NULL,
                                                                  send_pressure ? &pressure : NULL)
                                            : format_rs485(payload, sizeof(payload));
        if (length <= 0 || (size_t)length >= sizeof(payload)) {
            ++dtu_app_stats.telemetry_format_errors;
            *last_report_ms = now;
            return;
        }
        status = uart_try_transmit_owned(&huart2, (const uint8_t *)payload, (uint16_t)length);
        if (status != HAL_BUSY) {
            *last_report_ms = now;
        }
#endif
    }
    if (status != HAL_BUSY) {
        last_tx_ms = now;
    }
    if (status == HAL_OK) {
        if (have_reply) {
            --pending_replies;
            ++dtu_app_stats.pong_started;
#ifdef DTU_GATEWAY_TOKEN
        } else {
            if (send_modbus) {
                last_sent_modbus_ms = sample.sampled_ms;
                have_sent_modbus = true;
            }
            if (send_pressure) {
                last_sent_pressure_ms = pressure.sampled_ms;
                have_sent_pressure = true;
            }
            ++dtu_app_stats.telemetry_started;
#endif
        }
    }
}

void dtu_rtos_task(void *parameters)
{
    (void)parameters;
    const TickType_t period = pdMS_TO_TICKS(DTU_POLL_MS);
    TickType_t last_wake = xTaskGetTickCount();
    configASSERT(period > 0U);

    for (;;) {
        dtu_app_poll();
        if (xTaskDelayUntil(&last_wake, period) == pdFALSE) {
            last_wake = xTaskGetTickCount();
            vTaskDelay(1U);
        }
    }
}
