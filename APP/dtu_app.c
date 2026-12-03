#include "dtu_app.h"
#include "uart_app.h"

#ifdef GATEWAY_OTA_SIGNATURE_PROBE
#include "../ota/signature_probe.h"
#endif
#ifdef GATEWAY_OTA_TRIAL_APP
#include "../ota/trial_app.h"
#endif

#if defined(GATEWAY_OTA_REMOTE_CANDIDATE) || defined(GATEWAY_DTU_FLASH_CREDENTIAL)
#define DTU_FLASH_CREDENTIAL
#include "../ota/flash_layout.h"
#elif !defined(GATEWAY_OTA_DOWNLOAD_IMAGE) && __has_include("dtu_telemetry_local.h")
#include "dtu_telemetry_local.h"
#endif
#if defined(DTU_GATEWAY_TOKEN) || defined(DTU_FLASH_CREDENTIAL)
#define DTU_TELEMETRY_ENABLED
#endif

#ifdef GATEWAY_OTA_TRANSPORT_PROBE
#ifndef DTU_GATEWAY_TOKEN
#error The OTA transport probe requires local DTU credentials.
#endif
#include "../ota/transport_probe.h"
#endif
#ifdef GATEWAY_OTA_FLASH_PROBE
#include "../ota/flash_probe.h"
#endif
#ifdef GATEWAY_OTA_DOWNLOAD_PROBE
#if !defined(DTU_GATEWAY_TOKEN) && !defined(GATEWAY_OTA_AB)
#error The OTA download probe requires local DTU credentials.
#endif
#include "../ota/download_probe.h"
#endif
#ifdef GATEWAY_OTA_REMOTE_SOURCE
#include "../ota/remote_update.h"
#endif

#ifdef DTU_TELEMETRY_ENABLED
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

#ifdef GATEWAY_OTA_AB
static uint8_t dma_rx[512U];
static uint8_t dtu_rx_storage[16384U];
_Static_assert(OTA_DOWNLOAD_WINDOW_BLOCKS * (OTA_DOWNLOAD_LINE_BYTES + 1U) + UART_RX_CAPACITY <=
               sizeof(dtu_rx_storage), "USART2 RX must hold a burst and a telemetry reply");
#else
static uint8_t dma_rx[UART_RX_CAPACITY];
#endif
#ifdef GATEWAY_OTA_TRANSPORT_PROBE
static uint8_t line[OTA_PROBE_LINE_BYTES + 1U]; /* Optional trailing CR. */
static ota_probe_t ota_probe;
static bool ota_probe_finished;
static const char *ota_probe_log;
#elif defined(GATEWAY_OTA_DOWNLOAD_PROBE)
static uint8_t line[OTA_DOWNLOAD_LINE_BYTES + 1U]; /* Optional trailing CR. */
static ota_download_t ota_download;
static uint32_t download_last_report;
static bool download_started_reported;
static bool download_finished_reported;
#ifdef GATEWAY_OTA_REMOTE_SOURCE
static uint32_t download_finished_at;
#define DTU_OTA_SLOT_FIELD ",\"ota_slot\":\"B\""
#else
#define DTU_OTA_SLOT_FIELD ""
#endif
_Static_assert(sizeof(line) + 1U <= UART_RX_CAPACITY, "OTA response must fit DMA RX");
#else
static uint8_t line[sizeof(ping)];
#endif
static size_t line_size;
static bool discard_line;
static uint8_t pending_replies;
static uint32_t last_tx_ms;
#ifdef DTU_TELEMETRY_ENABLED
static uint32_t last_telemetry_ms;
static uint32_t last_rs485_ms;
static bool have_sent_modbus;
static uint32_t last_sent_modbus_ms;
static bool have_sent_pressure;
static uint32_t last_sent_pressure_ms;
#define DTU_JSON_PREFIX "{\"device_id\":\"gateway-01\",\"token\":\""
#ifdef DTU_FLASH_CREDENTIAL
#define DTU_JSON DTU_JSON_PREFIX "%.48s\""
#define DTU_TOKEN_ARG (const char *)OTA_DTU_CREDENTIAL_BASE,
#define DTU_TOKEN_MAX OTA_DTU_CREDENTIAL_BYTES
#else
#define DTU_JSON DTU_JSON_PREFIX DTU_GATEWAY_TOKEN "\""
#define DTU_TOKEN_ARG
#define DTU_TOKEN_MAX (sizeof(DTU_GATEWAY_TOKEN) - 1U)
#endif
#define DTU_ENV_METRICS DTU_JSON ",\"temperature\":%s%u.%u,\"humidity\":%u.%u"
#define DTU_RS485_JSON DTU_JSON ",\"rs485\":{\"station\":%u,\"status\":\"%s\""
_Static_assert(sizeof(DTU_JSON_PREFIX "\"" ",\"temperature\":-273.15,\"humidity\":100.00,\"pressure_hpa\":1100.00}\n") + DTU_TOKEN_MAX <=
               UART_TX_CAPACITY, "Environment frame must fit the USART2 TX buffer");
_Static_assert(sizeof(DTU_JSON_PREFIX "\"" ",\"rs485\":{\"station\":247,\"status\":\"ok\",\"raw\":65535,\"age_ms\":4294967295}}\n") + DTU_TOKEN_MAX <=
               UART_TX_CAPACITY, "RS485 frame must fit the USART2 TX buffer");
#endif

/* 由 DTU 任务更新，供调试器查看。 */
volatile dtu_app_stats_t dtu_app_stats;

static dtu_report_t reports[DTU_REPORT_COUNT];
static uint32_t report_sequence;

bool dtu_app_next_report(uint32_t after, dtu_report_t *report)
{
    bool available = false;
    taskENTER_CRITICAL();
    const uint32_t pending = report_sequence - after;
    if (pending != 0U) {
        const uint32_t sequence = pending > DTU_REPORT_COUNT
            ? report_sequence - DTU_REPORT_COUNT + 1U : after + 1U;
        *report = reports[(sequence - 1U) % DTU_REPORT_COUNT];
        available = true;
    }
    taskEXIT_CRITICAL();
    return available;
}

HAL_StatusTypeDef dtu_app_init(void)
{
#ifdef GATEWAY_OTA_AB
    HAL_StatusTypeDef status = uart_rx_init_dma(&huart2, dma_rx, sizeof(dma_rx),
                                               dtu_rx_storage, sizeof(dtu_rx_storage));
#else
    HAL_StatusTypeDef status = uart_rx_init_dma(&huart2, dma_rx, sizeof(dma_rx), NULL, 0U);
#endif
    if (status == HAL_OK) {
        last_tx_ms = HAL_GetTick();
#ifdef GATEWAY_OTA_TRANSPORT_PROBE
        ota_probe_init(&ota_probe, last_tx_ms);
#endif
#ifdef GATEWAY_OTA_DOWNLOAD_PROBE
        ota_download_init(&ota_download, last_tx_ms);
        download_last_report = 0U;
        download_started_reported = false;
        download_finished_reported = false;
#endif
#ifdef DTU_TELEMETRY_ENABLED
        last_telemetry_ms = last_tx_ms;
        last_rs485_ms = last_tx_ms;
#endif
    }
    return status;
}

#ifdef GATEWAY_OTA_TRANSPORT_PROBE
static void accept_ota_probe(size_t length)
{
    if (!ota_probe_finished && ota_probe_receive(&ota_probe, line, length) &&
        ota_probe.block == OTA_PROBE_BLOCK_COUNT) {
        ota_probe_finished = true;
        if (ota_probe_crc32(ota_probe.image, sizeof(ota_probe.image)) != 0x05202171U) {
            ota_probe_log = "[OTA] RAM test failed: total CRC mismatch\r\n";
            return;
        }
#ifdef GATEWAY_OTA_FLASH_PROBE
        ota_probe_log = ota_flash_probe_run(ota_probe.image);
#else
        ota_probe_log = "[OTA] RAM test OK: 3 blocks, 48 bytes, CRC=05202171\r\n";
#endif
    }
}

static bool request_ota_probe(uint32_t now)
{
    if (ota_probe_finished) {
        return false;
    }
    switch (ota_probe_next(&ota_probe, now)) {
    case OTA_PROBE_WAITING:
        return false;
    case OTA_PROBE_TIMEOUT:
        ota_probe_finished = true;
        ota_probe_log = "[OTA] RAM test failed: block timeout\r\n";
        return false;
    case OTA_PROBE_REQUEST:
        break;
    }

    static const uint8_t frames[][sizeof(DTU_JSON ",\"ota_probe\":0}\n")] = {
        DTU_JSON ",\"ota_probe\":0}\n",
        DTU_JSON ",\"ota_probe\":1}\n",
        DTU_JSON ",\"ota_probe\":2}\n",
    };
    _Static_assert(sizeof(frames[0]) <= UART_TX_CAPACITY, "OTA request must fit USART2 TX");
    _Static_assert(sizeof(frames) / sizeof(frames[0]) == OTA_PROBE_BLOCK_COUNT, "Missing OTA request");
    const HAL_StatusTypeDef status = uart_try_transmit_owned(&huart2, frames[ota_probe.block],
                                                            sizeof(frames[0]) - 1U);
    if (status == HAL_BUSY) {
        return false;
    }
    ota_probe_sent(&ota_probe, now);
    last_tx_ms = now;
    return true;
}
#endif

#ifdef GATEWAY_OTA_DOWNLOAD_PROBE
static void request_ota_download(uint32_t now)
{
#ifdef GATEWAY_OTA_REMOTE_SOURCE
    if (!ota_remote_can_download()) {
        return;
    }
#ifdef GATEWAY_OTA_AB
    if (ota_download.state != OTA_DOWNLOAD_ACTIVE && ota_download.state != OTA_DOWNLOAD_OK &&
        (uint32_t)(now - ota_download.request_ms) >= 30000U) {
        ota_remote_abort();
        ota_download_init(&ota_download, now);
        download_started_reported = false;
        download_finished_reported = false;
        download_last_report = 0U;
    }
#else
    if (ota_download.size == 0U &&
        (ota_download.state == OTA_DOWNLOAD_UNAVAILABLE || ota_download.state == OTA_DOWNLOAD_TIMEOUT) &&
        (uint32_t)(now - ota_download.request_ms) >= 30000U) {
        ota_download_init(&ota_download, now);
        download_finished_reported = false;
    }
#endif
#endif
    if (!ota_download_request_due(&ota_download, now)) {
        return;
    }
#ifdef GATEWAY_OTA_AB
    char payload[UART_TX_CAPACITY];
    const char slot = ota_remote_target_slot();
    const int length = ota_download.size == 0U ?
        snprintf(payload, sizeof(payload), DTU_JSON ",\"ab\":\"%c\",\"v\":%lu,\"run\":%lu}\n",
                 DTU_TOKEN_ARG slot, (unsigned long)ota_remote_version_floor(),
                 (unsigned long)ota_remote_running_version()) :
        snprintf(payload, sizeof(payload), DTU_JSON ",\"ab\":\"%c\",\"at\":%lu,\"crc\":\"%08lx\",\"n\":%u,\"w\":%u}\n",
                 DTU_TOKEN_ARG slot, (unsigned long)ota_download.received,
                 (unsigned long)ota_download.expected_crc, (unsigned)OTA_DOWNLOAD_BLOCK_BYTES,
                 (unsigned)OTA_DOWNLOAD_WINDOW_BLOCKS);
#else
    char payload[sizeof(DTU_JSON DTU_OTA_SLOT_FIELD ",\"ota_offset\":393215,\"ota_crc\":\"ffffffff\"}\n")];
    _Static_assert(sizeof(payload) <= UART_TX_CAPACITY, "OTA request must fit USART2 TX");
    const int length = ota_download.size == 0U ?
        snprintf(payload, sizeof(payload), DTU_JSON DTU_OTA_SLOT_FIELD ",\"ota_download\":true}\n") :
        snprintf(payload, sizeof(payload), DTU_JSON DTU_OTA_SLOT_FIELD ",\"ota_offset\":%lu,\"ota_crc\":\"%08lx\"}\n",
                 (unsigned long)ota_download.received, (unsigned long)ota_download.expected_crc);
#endif
    if (length <= 0 || (size_t)length >= sizeof(payload)) {
        ota_download.state = OTA_DOWNLOAD_FORMAT_ERROR;
        return;
    }
    const HAL_StatusTypeDef sent = uart_try_transmit_owned(&huart2, (const uint8_t *)payload, (uint16_t)length);
    if (sent != HAL_BUSY) {
        ota_download_requested(&ota_download, now);
        last_tx_ms = now;
    }
}

static void report_ota_download(void)
{
#ifdef GATEWAY_OTA_REMOTE_SOURCE
    if (download_finished_reported && ota_download.state == OTA_DOWNLOAD_OK &&
        (uint32_t)(HAL_GetTick() - download_finished_at) >= 200U) {
        NVIC_SystemReset();
    }
#endif
    static const char *const result[] = {
        [OTA_DOWNLOAD_ACTIVE] = "progress",
        [OTA_DOWNLOAD_OK] = "OK",
        [OTA_DOWNLOAD_TIMEOUT] = "failed: response timeout",
        [OTA_DOWNLOAD_UNAVAILABLE] = "failed: image unavailable or changed",
        [OTA_DOWNLOAD_BAD_CRC] = "failed: total CRC mismatch",
        [OTA_DOWNLOAD_FORMAT_ERROR] = "failed: request format",
        [OTA_DOWNLOAD_FLASH_ERROR] = "failed: Flash",
    };
    const bool finished = ota_download.state != OTA_DOWNLOAD_ACTIVE;
    if (download_finished_reported || (!finished && (ota_download.size == 0U ||
        (download_started_reported && ota_download.received - download_last_report < 16384U)))) {
        return;
    }
    char message[UART_TX_CAPACITY];
#ifdef GATEWAY_OTA_WRITE_PROBE
    const char *const operation = "A Flash";
    const char *const status = ota_download.state == OTA_DOWNLOAD_FLASH_ERROR ?
        ota_write_status_text(ota_download.flash_status) : result[ota_download.state];
#elif defined(GATEWAY_OTA_REMOTE_SOURCE)
#ifdef GATEWAY_OTA_AB
    const char *const operation = ota_remote_target_slot() == 'A' ? "A OTA" : "B OTA";
    if (ota_download.state == OTA_DOWNLOAD_UNAVAILABLE && ota_download.size == 0U) {
        return;
    }
#else
    const char *const operation = "B OTA";
#endif
    const char *const status = ota_download.state == OTA_DOWNLOAD_FLASH_ERROR ?
        "failed: release authorization or Flash" : result[ota_download.state];
#else
    const char *const operation = "Download";
    const char *const status = result[ota_download.state];
#endif
    const int length = snprintf(message, sizeof(message), "[OTA] %s %s: %lu/%lu bytes, CRC=%08lx expected=%08lx\r\n",
                                operation, status, (unsigned long)ota_download.received,
                                (unsigned long)ota_download.size, (unsigned long)ota_download.crc,
                                (unsigned long)ota_download.expected_crc);
    if (length > 0 && (size_t)length < sizeof(message) &&
        uart_transmit(&huart1, (const uint8_t *)message, (uint16_t)length) == HAL_OK) {
        download_started_reported = true;
        download_last_report = ota_download.received;
        download_finished_reported = finished;
#ifdef GATEWAY_OTA_REMOTE_SOURCE
        download_finished_at = HAL_GetTick();
#endif
    }
}
#endif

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
#ifdef GATEWAY_OTA_TRANSPORT_PROBE
            } else if (length >= 5U && memcmp(line, "OTA1 ", 5U) == 0) {
                accept_ota_probe(length);
#elif defined(GATEWAY_OTA_DOWNLOAD_PROBE)
            } else if (length >= 5U && memcmp(line, OTA_DOWNLOAD_TAG, 5U) == 0) {
                ota_download_receive(&ota_download, line, length, HAL_GetTick());
#endif
            } else if (length != 0U) {
                ++dtu_app_stats.rejected_lines;
            }
        }
        line_size = 0U;
        discard_line = false;
    } else if (!discard_line) {
#ifdef DTU_TELEMETRY_ENABLED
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

    for (size_t remaining = sizeof(dma_rx); remaining != 0U; --remaining) {
        uint8_t byte;
        if (uart_read_byte(&huart2, &byte) != RB_OK) {
            break;
        }
        accept_byte(byte);
    }
}

#ifdef DTU_TELEMETRY_ENABLED
static int format_environment(char *payload, size_t capacity, const modbus_sample_t *sample,
                              const environment_sample_t *pressure)
{
    if (sample == NULL) {
        const unsigned long p = pressure->pressure_pa;
        return snprintf(payload, capacity, DTU_JSON ",\"pressure_hpa\":%lu.%02lu}\n", DTU_TOKEN_ARG
                        p / 100UL, p % 100UL);
    }

    const int t = sample->temperature_deci_c;
    const unsigned h = sample->humidity_deci_pct;
    const char *sign = t < 0 ? "-" : "";
    const unsigned absolute_t = (unsigned)(t < 0 ? -t : t);
    if (pressure != NULL) {
        const unsigned long p = pressure->pressure_pa;
        return snprintf(payload, capacity, DTU_ENV_METRICS ",\"pressure_hpa\":%lu.%02lu}\n", DTU_TOKEN_ARG
                        sign, absolute_t / 10U, absolute_t % 10U, h / 10U, h % 10U,
                        p / 100UL, p % 100UL);
    }
    return snprintf(payload, capacity, DTU_ENV_METRICS "}\n", DTU_TOKEN_ARG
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
        return snprintf(payload, capacity, DTU_RS485_JSON ",\"raw\":%u,\"age_ms\":%lu}}\n", DTU_TOKEN_ARG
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
    return snprintf(payload, capacity, DTU_RS485_JSON "}}\n", DTU_TOKEN_ARG (unsigned)RS485_MODBUS_UNIT, state);
}
#endif

void dtu_app_poll(void)
{
    poll_rx();

#ifdef GATEWAY_OTA_DOWNLOAD_PROBE
    report_ota_download();
#endif
#ifdef GATEWAY_OTA_TRANSPORT_PROBE
    if (ota_probe_log != NULL &&
        uart_transmit(&huart1, (const uint8_t *)ota_probe_log, (uint16_t)strlen(ota_probe_log)) == HAL_OK) {
        ota_probe_log = NULL;
    }
#endif
    uint32_t now = HAL_GetTick();
    bool have_reply = pending_replies != 0U;
    if ((uint32_t)(now - last_tx_ms) < DTU_TX_GAP_MS) {
        return;
    }
#ifdef GATEWAY_OTA_TRANSPORT_PROBE
    if (!have_reply && request_ota_probe(now)) {
        return;
    }
#endif
#ifdef DTU_TELEMETRY_ENABLED
    const bool environment_due = (uint32_t)(now - last_telemetry_ms) >= DTU_TELEMETRY_PERIOD_MS;
    const bool rs485_due = (uint32_t)(now - last_rs485_ms) >= DTU_RS485_PERIOD_MS;
    if (!have_reply && !environment_due && !rs485_due) {
#ifdef GATEWAY_OTA_DOWNLOAD_PROBE
        request_ota_download(now);
#endif
        return;
    }
#endif

    /* 拉开发送间隔，供 DTU 分开打包短消息。 */
    HAL_StatusTypeDef status;
#ifdef DTU_TELEMETRY_ENABLED
    modbus_sample_t sample;
    environment_sample_t pressure;
    bool send_modbus = false;
    bool send_pressure = false;
#endif
    if (have_reply) {
        status = uart_try_transmit_owned(&huart2, pong, sizeof(pong) - 1U);
#ifdef DTU_TELEMETRY_ENABLED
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
#else
    } else {
        return;
#endif
    }
    if (status != HAL_BUSY) {
        last_tx_ms = now;
    }
    if (status == HAL_OK) {
        if (have_reply) {
            --pending_replies;
            ++dtu_app_stats.pong_started;
#ifdef DTU_TELEMETRY_ENABLED
        } else {
            if (send_modbus) {
                last_sent_modbus_ms = sample.sampled_ms;
                have_sent_modbus = true;
            }
            if (send_pressure) {
                last_sent_pressure_ms = pressure.sampled_ms;
                have_sent_pressure = true;
            }
            if (send_modbus || send_pressure) {
                dtu_report_t report = {
                    .sent_ms = now,
                    .pressure_pa = send_pressure ? pressure.pressure_pa : 0U,
                    .temperature_deci_c = send_modbus ? sample.temperature_deci_c : 0,
                    .humidity_deci_pct = send_modbus ? sample.humidity_deci_pct : 0U,
                    .has_modbus = send_modbus,
                    .has_pressure = send_pressure,
                };
                taskENTER_CRITICAL();
                report.sequence = ++report_sequence;
                reports[(report.sequence - 1U) % DTU_REPORT_COUNT] = report;
                taskEXIT_CRITICAL();
            }
            ++dtu_app_stats.telemetry_started;
#endif
        }
    }
}

void dtu_rtos_task(void *parameters)
{
    (void)parameters;
#ifdef GATEWAY_OTA_SIGNATURE_PROBE
    ota_signature_probe_start();
#endif
#ifdef GATEWAY_OTA_TRIAL_APP
    ota_trial_app_start();
#endif
    const TickType_t period = pdMS_TO_TICKS(DTU_POLL_MS);
    TickType_t last_wake = xTaskGetTickCount();
    configASSERT(period > 0U);

    for (;;) {
        dtu_app_poll();
#ifdef GATEWAY_OTA_TRIAL_APP
        ota_trial_app_poll(dtu_app_stats.telemetry_started);
#endif
        if (xTaskDelayUntil(&last_wake, period) == pdFALSE) {
            last_wake = xTaskGetTickCount();
            vTaskDelay(1U);
        }
    }
}
