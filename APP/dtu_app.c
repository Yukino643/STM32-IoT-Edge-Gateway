#include "dtu_app.h"
#include "uart_app.h"
#include <stdlib.h>

#if __has_include("dtu_telemetry_local.h")
#include "dtu_telemetry_local.h"
#endif

#ifdef DTU_GATEWAY_TOKEN
#include "environment_app.h"
#endif

#define DTU_POLL_MS 2U
#define DTU_TELEMETRY_PERIOD_MS 1000U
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
static bool have_sent_sample;
static uint32_t last_sent_sample_ms;
#define DTU_ENV_JSON "{\"device_id\":\"gateway-01\",\"token\":\"" DTU_GATEWAY_TOKEN "\""
#define DTU_ENV_METRICS DTU_ENV_JSON ",\"temperature\":%s%ld.%02ld,\"humidity\":%lu.%02lu"
_Static_assert(sizeof(DTU_ENV_JSON ",\"temperature\":-273.15,\"humidity\":100.00,\"pressure_hpa\":1100.00}\n") <=
               UART_TX_CAPACITY, "Environment frame must fit the USART2 TX buffer");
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
static int format_environment(char *payload, size_t capacity, const environment_sample_t *sample)
{
    long t = sample->reading.temperature_centi_c;
    unsigned long h = sample->reading.humidity_centi_pct;
    const char *sign = t < 0L ? "-" : "";
    const long absolute_t = labs(t);
    if (sample->pressure_valid) {
        const unsigned long p = sample->reading.pressure_pa;
        return snprintf(payload, capacity, DTU_ENV_METRICS ",\"pressure_hpa\":%lu.%02lu}\n",
                        sign, absolute_t / 100L, absolute_t % 100L, h / 100UL, h % 100UL,
                        p / 100UL, p % 100UL);
    }
    return snprintf(payload, capacity, DTU_ENV_METRICS "}\n",
                    sign, absolute_t / 100L, absolute_t % 100L, h / 100UL, h % 100UL);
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
    if (!have_reply && (uint32_t)(now - last_telemetry_ms) < DTU_TELEMETRY_PERIOD_MS) {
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
    environment_sample_t sample;
#endif
    if (have_reply) {
        status = uart_try_transmit_owned(&huart2, pong, sizeof(pong) - 1U);
#ifdef DTU_GATEWAY_TOKEN
    } else {
        char payload[UART_TX_CAPACITY];
        if (environment_app_get_sample(&sample) != ENVIRONMENT_APP_READY ||
            (have_sent_sample && sample.sampled_ms == last_sent_sample_ms)) {
            last_telemetry_ms = now;
            return;
        }
        int length = format_environment(payload, sizeof(payload), &sample);
        if (length <= 0 || (size_t)length >= sizeof(payload)) {
            ++dtu_app_stats.telemetry_format_errors;
            last_telemetry_ms = now;
            return;
        }
        status = uart_try_transmit_owned(&huart2, (const uint8_t *)payload, (uint16_t)length);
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
            last_sent_sample_ms = sample.sampled_ms;
            have_sent_sample = true;
            last_telemetry_ms = now;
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
