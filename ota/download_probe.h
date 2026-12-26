#ifndef OTA_DOWNLOAD_PROBE_H
#define OTA_DOWNLOAD_PROBE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#if defined(GATEWAY_OTA_WRITE_PROBE) || defined(GATEWAY_OTA_REMOTE_SOURCE)
#include "write_probe.h"
#endif

#define OTA_DOWNLOAD_PREFIX_BYTES 14U
#define OTA_DOWNLOAD_CRC_BYTES 8U
#ifdef GATEWAY_OTA_AB
#include "signature.h"
#define OTA_DOWNLOAD_BLOCK_BYTES 168U
#define OTA_DOWNLOAD_WINDOW_BLOCKS 64U
#define OTA_JOB_ID_BYTES 16U
#define OTA_BASE64_BYTES(count) ((((count) + 2U) / 3U) * 4U)
#define OTA_DOWNLOAD_TAG "OTA3 "
#define OTA_DOWNLOAD_ENCODED_BYTES(count) OTA_BASE64_BYTES(count)
#else
#define OTA_DOWNLOAD_BLOCK_BYTES 80U
#define OTA_DOWNLOAD_TAG "OTA2 "
#define OTA_DOWNLOAD_ENCODED_BYTES(count) (2U * (count))
#endif
#define OTA_DOWNLOAD_LINE_BYTES (OTA_DOWNLOAD_PREFIX_BYTES + OTA_DOWNLOAD_ENCODED_BYTES(OTA_DOWNLOAD_BLOCK_BYTES) + 1U + OTA_DOWNLOAD_CRC_BYTES)

typedef enum {
    OTA_DOWNLOAD_ACTIVE,
    OTA_DOWNLOAD_OK,
    OTA_DOWNLOAD_TIMEOUT,
    OTA_DOWNLOAD_UNAVAILABLE,
    OTA_DOWNLOAD_BAD_CRC,
    OTA_DOWNLOAD_FORMAT_ERROR,
    OTA_DOWNLOAD_FLASH_ERROR,
} ota_download_state_t;

typedef struct {
    uint32_t size;
    uint32_t expected_crc;
    uint32_t received;
    uint32_t crc;
    uint32_t request_ms;
    unsigned attempts;
    ota_download_state_t state;
#ifdef GATEWAY_OTA_AB
    uint32_t window_end;
    char job_id[OTA_JOB_ID_BYTES + 1U];
#endif
#if defined(GATEWAY_OTA_WRITE_PROBE) || defined(GATEWAY_OTA_REMOTE_SOURCE)
    ota_write_status_t flash_status;
#endif
} ota_download_t;

void ota_download_init(ota_download_t *download, uint32_t now);
bool ota_download_request_due(ota_download_t *download, uint32_t now);
void ota_download_requested(ota_download_t *download, uint32_t now);
void ota_download_receive(ota_download_t *download, const uint8_t *line, size_t length, uint32_t now);

#endif
