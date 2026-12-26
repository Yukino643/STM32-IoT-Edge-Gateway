#include "download_probe.h"

#include <string.h>

#include "flash_layout.h"
#include "transport_probe.h"
#ifdef GATEWAY_OTA_REMOTE_SOURCE
#include "remote_update.h"
#endif

#define START_MS 8000U
#define RETRY_MS 3000U
#define MAX_ATTEMPTS 6U

static bool parse_hex(const uint8_t *text, size_t length, uint32_t *value)
{
    uint32_t number = 0U;
    for (size_t index = 0; index < length; ++index) {
        const uint8_t c = text[index];
        uint32_t digit;
        if (c >= '0' && c <= '9') {
            digit = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            digit = c - 'a' + 10U;
        } else {
            return false;
        }
        number = (number << 4U) | digit;
    }
    *value = number;
    return true;
}

void ota_download_init(ota_download_t *download, uint32_t now)
{
    *download = (ota_download_t){.request_ms = now};
}

bool ota_download_request_due(ota_download_t *download, uint32_t now)
{
    const uint32_t delay = download->attempts != 0U ? RETRY_MS :
                           download->size == 0U ? START_MS : 0U;
    if (download->state != OTA_DOWNLOAD_ACTIVE || (uint32_t)(now - download->request_ms) < delay) {
        return false;
    }
    if (download->attempts == MAX_ATTEMPTS) {
        download->state = OTA_DOWNLOAD_TIMEOUT;
        return false;
    }
    return true;
}

void ota_download_requested(ota_download_t *download, uint32_t now)
{
    download->request_ms = now;
    ++download->attempts;
#ifdef GATEWAY_OTA_AB
    const uint32_t end = download->received + OTA_DOWNLOAD_WINDOW_BLOCKS * OTA_DOWNLOAD_BLOCK_BYTES;
    download->window_end = end < download->size ? end : download->size;
#endif
}

#ifdef GATEWAY_OTA_AB
static int base64_digit(uint8_t c)
{
    if (c >= 'A' && c <= 'Z') { return c - 'A'; }
    if (c >= 'a' && c <= 'z') { return c - 'a' + 26; }
    if (c >= '0' && c <= '9') { return c - '0' + 52; }
    if (c == '+') { return 62; }
    if (c == '/') { return 63; }
    return -1;
}

static bool decode_base64(const uint8_t *text, uint8_t *output, size_t count)
{
    while (count >= 3U) {
        const int a = base64_digit(text[0]);
        const int b = base64_digit(text[1]);
        const int c = base64_digit(text[2]);
        const int d = base64_digit(text[3]);
        if ((a | b | c | d) < 0) {
            return false;
        }
        output[0] = (uint8_t)((a << 2) | (b >> 4));
        output[1] = (uint8_t)((b << 4) | (c >> 2));
        output[2] = (uint8_t)((c << 6) | d);
        text += 4U;
        output += 3U;
        count -= 3U;
    }
    if (count != 0U) {
        const int a = base64_digit(text[0]);
        const int b = base64_digit(text[1]);
        if ((a | b) < 0 || text[3] != '=') {
            return false;
        }
        output[0] = (uint8_t)((a << 2) | (b >> 4));
        if (count == 1U) {
            return text[2] == '=' && (b & 15) == 0;
        }
        const int c = base64_digit(text[2]);
        if (c < 0 || (c & 3) != 0) {
            return false;
        }
        output[1] = (uint8_t)((b << 4) | (c >> 2));
    }
    return true;
}

static void receive_manifest(ota_download_t *download, const uint8_t *line, size_t length)
{
    static const char prefix[] = OTA_DOWNLOAD_TAG "META ";
    const size_t crc_at = sizeof(prefix) - 1U;
    const size_t data_at = crc_at + OTA_DOWNLOAD_CRC_BYTES + 1U;
    uint8_t manifest[OTA_SIGNED_MANIFEST_BYTES];
    const size_t end = data_at + OTA_BASE64_BYTES(sizeof(manifest));
    uint32_t crc;
    _Static_assert(sizeof(prefix) + OTA_DOWNLOAD_CRC_BYTES + OTA_BASE64_BYTES(sizeof(manifest)) +
                   1U + OTA_JOB_ID_BYTES <=
                   OTA_DOWNLOAD_LINE_BYTES, "Signed manifest must fit the OTA line buffer");
    if ((length != end && length != end + 1U + OTA_JOB_ID_BYTES) || memcmp(line, prefix, crc_at) != 0 ||
        line[data_at - 1U] != ' ' || !parse_hex(line + crc_at, OTA_DOWNLOAD_CRC_BYTES, &crc) ||
        !decode_base64(line + data_at, manifest, sizeof(manifest))) {
        return;
    }
    if (length != end) {
        uint32_t high, low;
        if (line[end] != ' ' || !parse_hex(line + end + 1U, 8U, &high) ||
            !parse_hex(line + end + 9U, 8U, &low) || (high | low) == 0U) {
            return;
        }
        memcpy(download->job_id, line + end + 1U, OTA_JOB_ID_BYTES);
    }
    download->expected_crc = crc;
    download->flash_status = ota_remote_begin_signed(manifest, sizeof(manifest), crc, &download->size);
    if (download->flash_status != OTA_WRITE_OK) {
        download->state = OTA_DOWNLOAD_FLASH_ERROR;
        return;
    }
    download->attempts = 0U;
}
#else
static void receive_manifest(ota_download_t *download, const uint8_t *line, size_t length)
{
    static const char prefix[] = "OTA2 META ";
    const size_t size_at = sizeof(prefix) - 1U;
    const size_t crc_at = size_at + OTA_DOWNLOAD_CRC_BYTES + 1U;
    uint32_t size;
    uint32_t crc;
    if (length != crc_at + OTA_DOWNLOAD_CRC_BYTES || memcmp(line, prefix, size_at) != 0 ||
        line[crc_at - 1U] != ' ' || !parse_hex(line + size_at, OTA_DOWNLOAD_CRC_BYTES, &size) ||
        !parse_hex(line + crc_at, OTA_DOWNLOAD_CRC_BYTES, &crc) || size == 0U || size > OTA_SLOT_BYTES) {
        return;
    }
    download->size = size;
    download->expected_crc = crc;
    download->attempts = 0U;
#ifdef GATEWAY_OTA_WRITE_PROBE
    if (size != OTA_WRITE_IMAGE_BYTES || crc != OTA_WRITE_IMAGE_CRC) {
        download->state = OTA_DOWNLOAD_UNAVAILABLE;
    }
#elif defined(GATEWAY_OTA_REMOTE_SOURCE)
    download->flash_status = ota_remote_begin(size, crc);
    if (download->flash_status != OTA_WRITE_OK) {
        download->state = OTA_DOWNLOAD_FLASH_ERROR;
    }
#endif
}
#endif

void ota_download_receive(ota_download_t *download, const uint8_t *line, size_t length, uint32_t now)
{
#ifndef GATEWAY_OTA_AB
    (void)now;
#endif
    if (download->state != OTA_DOWNLOAD_ACTIVE || download->attempts == 0U ||
        length < 5U || memcmp(line, OTA_DOWNLOAD_TAG, 5U) != 0) {
        return;
    }
    if ((length == 8U && memcmp(line + 5U, "OFF", 3U) == 0) ||
        (length == 12U && memcmp(line + 5U, "CHANGED", 7U) == 0)) {
        download->state = OTA_DOWNLOAD_UNAVAILABLE;
        return;
    }
    if (download->size == 0U) {
        receive_manifest(download, line, length);
        return;
    }

    const uint32_t remaining = download->size - download->received;
    const size_t count = remaining < OTA_DOWNLOAD_BLOCK_BYTES ? remaining : OTA_DOWNLOAD_BLOCK_BYTES;
    const size_t tail = OTA_DOWNLOAD_PREFIX_BYTES + OTA_DOWNLOAD_ENCODED_BYTES(count);
    uint32_t offset;
    uint32_t block_crc;
    if (length != tail + 1U + OTA_DOWNLOAD_CRC_BYTES || line[13] != ' ' || line[tail] != ' ' ||
        !parse_hex(line + 5U, 8U, &offset) || offset != download->received ||
        !parse_hex(line + tail + 1U, OTA_DOWNLOAD_CRC_BYTES, &block_crc) ||
        ota_crc32_update(0U, line, tail) != block_crc) {
        return;
    }

    uint8_t block[OTA_DOWNLOAD_BLOCK_BYTES];
#ifdef GATEWAY_OTA_AB
    if (!decode_base64(line + OTA_DOWNLOAD_PREFIX_BYTES, block, count)) {
        return;
    }
#else
    for (size_t index = 0; index < count; ++index) {
        uint32_t byte;
        if (!parse_hex(line + OTA_DOWNLOAD_PREFIX_BYTES + 2U * index, 2U, &byte)) {
            return;
        }
        block[index] = (uint8_t)byte;
    }
#endif
    /* Fold in each block once, after checking the exact offset and frame CRC. */
#ifdef GATEWAY_OTA_WRITE_PROBE
    download->flash_status = ota_write_stage_block(download->received, block, count);
#elif defined(GATEWAY_OTA_REMOTE_SOURCE)
    download->flash_status = ota_remote_write(download->received, block, count);
#endif
#if defined(GATEWAY_OTA_WRITE_PROBE) || defined(GATEWAY_OTA_REMOTE_SOURCE)
    if (download->flash_status != OTA_WRITE_OK) {
        download->state = OTA_DOWNLOAD_FLASH_ERROR;
        return;
    }
#endif
    download->crc = ota_crc32_update(download->crc, block, count);
    download->received += count;
#ifdef GATEWAY_OTA_AB
    /* Valid progress renews the idle timeout. The next request starts at the first missing byte. */
    download->request_ms = now;
    download->attempts = download->received == download->window_end ? 0U : 1U;
#else
    download->attempts = 0U;
#endif
    if (download->received == download->size) {
        download->state = download->crc == download->expected_crc ? OTA_DOWNLOAD_OK : OTA_DOWNLOAD_BAD_CRC;
#if defined(GATEWAY_OTA_WRITE_PROBE) || defined(GATEWAY_OTA_REMOTE_SOURCE)
        if (download->state == OTA_DOWNLOAD_OK) {
#ifdef GATEWAY_OTA_WRITE_PROBE
            download->flash_status = ota_write_verify();
#else
            download->flash_status = ota_remote_finish();
#endif
            if (download->flash_status != OTA_WRITE_OK) {
                download->state = OTA_DOWNLOAD_FLASH_ERROR;
            }
        }
#endif
    }
}
