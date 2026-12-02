#include "transport_probe.h"
#include "crc32.h"

#include <string.h>

#define OTA_PROBE_START_MS 8000U
#define OTA_PROBE_RETRY_MS 3000U
#define OTA_PROBE_MAX_ATTEMPTS 6U

uint32_t ota_crc32_update(uint32_t crc, const uint8_t *bytes, size_t length)
{
    return ota_crc32(crc, bytes, length);
}

uint32_t ota_probe_crc32(const uint8_t *bytes, size_t length)
{
    return ota_crc32_update(0U, bytes, length);
}

void ota_probe_init(ota_probe_t *probe, uint32_t now)
{
    memset(probe, 0, sizeof(*probe));
    probe->last_request_ms = now;
}

ota_probe_action_t ota_probe_next(const ota_probe_t *probe, uint32_t now)
{
    if (probe->block >= OTA_PROBE_BLOCK_COUNT) {
        return OTA_PROBE_WAITING;
    }
    const uint32_t delay = probe->attempts != 0U ? OTA_PROBE_RETRY_MS :
                           probe->block == 0U ? OTA_PROBE_START_MS : 0U;
    if ((uint32_t)(now - probe->last_request_ms) < delay) {
        return OTA_PROBE_WAITING;
    }
    return probe->attempts >= OTA_PROBE_MAX_ATTEMPTS ? OTA_PROBE_TIMEOUT : OTA_PROBE_REQUEST;
}

void ota_probe_sent(ota_probe_t *probe, uint32_t now)
{
    ++probe->attempts;
    probe->last_request_ms = now;
}

static int hex_digit(uint8_t byte)
{
    if (byte >= '0' && byte <= '9') {
        return byte - '0';
    }
    if (byte >= 'a' && byte <= 'f') {
        return byte - 'a' + 10;
    }
    return -1;
}

bool ota_probe_receive(ota_probe_t *probe, const uint8_t *line, size_t length)
{
    const size_t tail = 7U + OTA_PROBE_BLOCK_BYTES * 2U;
    if (probe->block >= OTA_PROBE_BLOCK_COUNT || probe->attempts == 0U ||
        length != OTA_PROBE_LINE_BYTES || memcmp(line, "OTA1 ", 5U) != 0 ||
        line[5] != (uint8_t)('0' + probe->block) || line[6] != ' ' || line[tail] != ' ') {
        return false;
    }

    uint8_t block[1U + OTA_PROBE_BLOCK_BYTES];
    block[0] = probe->block;
    for (size_t index = 0; index < OTA_PROBE_BLOCK_BYTES; ++index) {
        const int high = hex_digit(line[7U + 2U * index]);
        const int low = hex_digit(line[8U + 2U * index]);
        if (high < 0 || low < 0) {
            return false;
        }
        block[index + 1U] = (uint8_t)((high << 4) | low);
    }
    uint32_t checksum = 0U;
    for (size_t index = 0; index < 8U; ++index) {
        const int digit = hex_digit(line[tail + 1U + index]);
        if (digit < 0) {
            return false;
        }
        checksum = (checksum << 4U) | (uint32_t)digit;
    }
    if (ota_probe_crc32(block, sizeof(block)) != checksum) {
        return false;
    }

    /* Commit the complete block only after its index and CRC are valid. */
    memcpy(&probe->image[probe->block * OTA_PROBE_BLOCK_BYTES], &block[1], OTA_PROBE_BLOCK_BYTES);
    ++probe->block;
    probe->attempts = 0U;
    return true;
}
