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
#define DTU_TELEMETRY_PERIOD_MS 3000U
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
#ifdef GATEWAY_OTA_AB
static uint32_t download_failure_sent_ms;
#endif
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
#ifdef GATEWAY_OTA_AB
#define DTU_BACKLOG_COUNT 32U
#define DTU_BACKLOG_RETRY_MS 2000U
#define DTU_ACK_PREFIX "TEL ACK "
#define DTU_SAMPLE_KEY_BYTES 24U
typedef struct {
    uint32_t sequence;
    uint32_t sampled_ms;
    uint16_t length;
    char payload[UART_TX_CAPACITY];
} dtu_backlog_entry_t;

static dtu_backlog_entry_t backlog[DTU_BACKLOG_COUNT];
static unsigned backlog_head, backlog_count;
static uint32_t backlog_sequence, backlog_sent_sequence, backlog_sent_ms;
static uint32_t boot_id[2];
static unsigned boot_words;
static char backlog_sent_key[DTU_SAMPLE_KEY_BYTES + 1U];
_Static_assert(UART_TX_CAPACITY + sizeof(",\"q\":\"000000000000000000000000\",\"q_age\":4294967295}\n")
               <= UART_OWNED_TX_CAPACITY, "Queued telemetry frame must fit USART2 TX");
#endif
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
#ifdef GATEWAY_OTA_AB
        __HAL_RCC_RNG_CLK_ENABLE();
        RNG->CR = RNG_CR_RNGEN;
#endif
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
        ota_download.job_id[0] == '\0' &&
        (uint32_t)(now - ota_download.request_ms) >= 30000U) {
        ota_remote_abort();
        ota_download_init(&ota_download, now);
        download_started_reported = false;
        download_finished_reported = false;
        download_last_report = 0U;
        download_failure_sent_ms = 0U;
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
        snprintf(payload, sizeof(payload), DTU_JSON ",\"ab\":\"%c\",\"v\":%lu,\"run\":%lu,\"diag\":true}\n",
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

#ifdef GATEWAY_OTA_AB
static bool send_download_failure(uint32_t now)
{
    if (ota_download.job_id[0] == '\0' || ota_download.state <= OTA_DOWNLOAD_OK ||
        (download_failure_sent_ms != 0U && (uint32_t)(now - download_failure_sent_ms) < 3000U)) {
        return false;
    }
    const char *error;
    switch (ota_download.state) {
    case OTA_DOWNLOAD_TIMEOUT: error = "timeout"; break;
    case OTA_DOWNLOAD_UNAVAILABLE: error = "changed"; break;
    case OTA_DOWNLOAD_BAD_CRC: error = "image"; break;
    case OTA_DOWNLOAD_FLASH_ERROR:
        error = ota_download.flash_status == OTA_WRITE_AUTHORIZATION ? "auth" :
                ota_download.flash_status == OTA_WRITE_IMAGE ? "image" : "flash";
        break;
    default: error = "format"; break;
    }
    char payload[UART_TX_CAPACITY];
    const int length = snprintf(payload, sizeof(payload), DTU_JSON
        ",\"ab\":\"%c\",\"job\":\"%s\",\"err\":\"%s\",\"at\":%lu}\n",
        DTU_TOKEN_ARG ota_remote_target_slot(), ota_download.job_id, error, (unsigned long)ota_download.received);
    if (length <= 0 || (size_t)length >= sizeof(payload)) {
        ++dtu_app_stats.telemetry_format_errors;
        download_failure_sent_ms = now;
    } else if (uart_try_transmit_owned(&huart2, (const uint8_t *)payload, (uint16_t)length) != HAL_BUSY) {
        last_tx_ms = download_failure_sent_ms = now;
    }
    return true;
}
#endif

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
    const char *const status = ota_download.state != OTA_DOWNLOAD_FLASH_ERROR ? result[ota_download.state] :
        ota_download.flash_status == OTA_WRITE_AUTHORIZATION ? "failed: release authorization" :
        ota_download.flash_status == OTA_WRITE_IMAGE ? "failed: image validation" : "failed: Flash";
#else
    const char *const operation = "B OTA";
    const char *const status = ota_download.state == OTA_DOWNLOAD_FLASH_ERROR ?
        "failed: release authorization or Flash" : result[ota_download.state];
#endif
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
#ifdef GATEWAY_OTA_AB
            } else if (length == sizeof(DTU_ACK_PREFIX) - 1U + DTU_SAMPLE_KEY_BYTES &&
                       memcmp(line, DTU_ACK_PREFIX, sizeof(DTU_ACK_PREFIX) - 1U) == 0) {
                if (backlog_count != 0U && backlog[backlog_head].sequence == backlog_sent_sequence &&
                    memcmp(line + sizeof(DTU_ACK_PREFIX) - 1U, backlog_sent_key, DTU_SAMPLE_KEY_BYTES) == 0) {
                    backlog_head = (backlog_head + 1U) % DTU_BACKLOG_COUNT;
                    --backlog_count;
                    ++dtu_app_stats.backlog_acked;
                }
            } else if (length == 9U + OTA_JOB_ID_BYTES && memcmp(line, "OTA3 ACK ", 9U) == 0) {
                if (ota_download.job_id[0] != '\0' && ota_download.state > OTA_DOWNLOAD_OK &&
                    memcmp(line + 9U, ota_download.job_id, OTA_JOB_ID_BYTES) == 0) {
                    ota_download.job_id[0] = '\0';
                }
#endif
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

static void publish_environment(uint32_t now, const modbus_sample_t *sample,
                                const environment_sample_t *pressure)
{
    dtu_report_t report = {
        .sent_ms = now,
        .pressure_pa = pressure ? pressure->pressure_pa : 0U,
        .temperature_deci_c = sample ? sample->temperature_deci_c : 0,
        .humidity_deci_pct = sample ? sample->humidity_deci_pct : 0U,
        .has_modbus = sample != NULL,
        .has_pressure = pressure != NULL,
    };
    taskENTER_CRITICAL();
    report.sequence = ++report_sequence;
    reports[(report.sequence - 1U) % DTU_REPORT_COUNT] = report;
    taskEXIT_CRITICAL();
}

#ifdef GATEWAY_OTA_AB
static void capture_telemetry(uint32_t now)
{
    for (unsigned source = 0; source < 2U; ++source) {
        uint32_t *last = source == 0U ? &last_telemetry_ms : &last_rs485_ms;
        const uint32_t period = source == 0U ? DTU_TELEMETRY_PERIOD_MS : DTU_RS485_PERIOD_MS;
        if ((uint32_t)(now - *last) < period) {
            continue;
        }
        *last = now;
        char payload[UART_TX_CAPACITY];
        int length;
        if (source == 0U) {
            modbus_sample_t sample;
            environment_sample_t pressure;
            const bool have_sample = rs485_app_get_sample(&sample) == MODBUS_OK;
            const bool have_pressure = environment_app_get_sample(&pressure) == ENVIRONMENT_APP_READY;
            if (!have_sample && !have_pressure) {
                continue;
            }
            const modbus_sample_t *modbus = have_sample ? &sample : NULL;
            const environment_sample_t *bmp = have_pressure ? &pressure : NULL;
            length = format_environment(payload, sizeof(payload), modbus, bmp);
            publish_environment(now, modbus, bmp);
        } else {
            length = format_rs485(payload, sizeof(payload));
        }
        if (length <= 0 || (size_t)length >= sizeof(payload)) {
            ++dtu_app_stats.telemetry_format_errors;
            continue;
        }
        if (backlog_count == DTU_BACKLOG_COUNT) {
            backlog_head = (backlog_head + 1U) % DTU_BACKLOG_COUNT;
            --backlog_count;
            ++dtu_app_stats.backlog_dropped;
        }
        dtu_backlog_entry_t *entry = &backlog[(backlog_head + backlog_count) % DTU_BACKLOG_COUNT];
        memcpy(entry->payload, payload, (size_t)length);
        entry->length = (uint16_t)length;
        entry->sampled_ms = now;
        entry->sequence = ++backlog_sequence;
        ++backlog_count;
    }
}

static void poll_boot_id(void)
{
    if (boot_words == 2U) {
        return;
    }
    const uint32_t status = RNG->SR;
    if ((status & (RNG_SR_CECS | RNG_SR_SECS | RNG_SR_CEIS | RNG_SR_SEIS)) != 0U) {
        ++dtu_app_stats.backlog_rng_errors;
        boot_words = 0U;
        RNG->CR = 0U;
        RNG->SR = 0U;
        RNG->CR = RNG_CR_RNGEN;
    } else if ((status & RNG_SR_DRDY) != 0U) {
        boot_id[boot_words++] = RNG->DR;
        if (boot_words == 2U) {
            RNG->CR = 0U;
            __HAL_RCC_RNG_CLK_DISABLE();
        }
    }
}

static void send_backlog(uint32_t now)
{
    if (backlog_count == 0U || boot_words != 2U) {
        return;
    }
    const dtu_backlog_entry_t *entry = &backlog[backlog_head];
    if (entry->sequence == backlog_sent_sequence &&
        (uint32_t)(now - backlog_sent_ms) < DTU_BACKLOG_RETRY_MS) {
        return;
    }
    char key[DTU_SAMPLE_KEY_BYTES + 1U];
    snprintf(key, sizeof(key), "%08lx%08lx%08lx", (unsigned long)boot_id[0],
             (unsigned long)boot_id[1], (unsigned long)entry->sequence);
    char frame[UART_OWNED_TX_CAPACITY];
    /* 前半段已有完整 JSON 字段，仅替换末尾的 `}\n`。 */
    const size_t prefix = entry->length - 2U;
    memcpy(frame, entry->payload, prefix);
    const int length = snprintf(frame + prefix, sizeof(frame) - prefix, ",\"q\":\"%s\",\"q_age\":%lu}\n",
                                key, (unsigned long)(uint32_t)(now - entry->sampled_ms));
    if (length <= 0 || (size_t)length >= sizeof(frame) - prefix) {
        ++dtu_app_stats.telemetry_format_errors;
        return;
    }
    const HAL_StatusTypeDef status =
        uart_try_transmit_owned(&huart2, (const uint8_t *)frame, (uint16_t)(prefix + (size_t)length));
    if (status != HAL_BUSY) {
        last_tx_ms = now;
    }
    if (status == HAL_OK) {
        if (backlog_sent_sequence != entry->sequence) {
            ++dtu_app_stats.telemetry_started;
        }
        backlog_sent_ms = now;
        backlog_sent_sequence = entry->sequence;
        memcpy(backlog_sent_key, key, sizeof(key));
    }
}
#endif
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
#ifdef GATEWAY_OTA_AB
    poll_boot_id();
    capture_telemetry(now);
#endif
    if ((uint32_t)(now - last_tx_ms) < DTU_TX_GAP_MS) {
        return;
    }
    if (pending_replies != 0U) {
        const HAL_StatusTypeDef status = uart_try_transmit_owned(&huart2, pong, sizeof(pong) - 1U);
        if (status != HAL_BUSY) {
            last_tx_ms = now;
        }
        if (status == HAL_OK) {
            --pending_replies;
            ++dtu_app_stats.pong_started;
        }
        return;
    }
#ifdef GATEWAY_OTA_TRANSPORT_PROBE
    if (request_ota_probe(now)) {
        return;
    }
#endif
#ifdef GATEWAY_OTA_AB
    if (send_download_failure(now)) {
        return;
    }
    request_ota_download(now);
    if (last_tx_ms != now) {
        send_backlog(now);
    }
#elif defined(DTU_TELEMETRY_ENABLED)
    const bool environment_due = (uint32_t)(now - last_telemetry_ms) >= DTU_TELEMETRY_PERIOD_MS;
    const bool rs485_due = (uint32_t)(now - last_rs485_ms) >= DTU_RS485_PERIOD_MS;
    if (!environment_due && !rs485_due) {
#ifdef GATEWAY_OTA_DOWNLOAD_PROBE
        request_ota_download(now);
#endif
        return;
    }

    modbus_sample_t sample;
    environment_sample_t pressure;
    bool send_modbus = false;
    bool send_pressure = false;
    if (environment_due) {
        send_modbus = rs485_app_get_sample(&sample) == MODBUS_OK;
        send_pressure = environment_app_get_sample(&pressure) == ENVIRONMENT_APP_READY;
        if (!send_modbus && !send_pressure) {
            last_telemetry_ms = now;
        }
    }
    const bool send_environment = send_modbus || send_pressure;
    if (!send_environment && !rs485_due) {
        return;
    }
    char payload[UART_TX_CAPACITY];
    uint32_t *last_report_ms = send_environment ? &last_telemetry_ms : &last_rs485_ms;
    const modbus_sample_t *modbus = send_modbus ? &sample : NULL;
    const environment_sample_t *bmp = send_pressure ? &pressure : NULL;
    const int length = send_environment ? format_environment(payload, sizeof(payload), modbus, bmp)
                                        : format_rs485(payload, sizeof(payload));
    if (length <= 0 || (size_t)length >= sizeof(payload)) {
        ++dtu_app_stats.telemetry_format_errors;
        *last_report_ms = now;
        return;
    }
    const HAL_StatusTypeDef status = uart_try_transmit_owned(&huart2, (const uint8_t *)payload, (uint16_t)length);
    if (status != HAL_BUSY) {
        *last_report_ms = now;
        last_tx_ms = now;
    }
    if (status == HAL_OK) {
        if (send_environment) {
            publish_environment(now, modbus, bmp);
        }
        ++dtu_app_stats.telemetry_started;
    }
#endif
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
