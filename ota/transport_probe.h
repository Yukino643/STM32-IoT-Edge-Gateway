#ifndef OTA_TRANSPORT_PROBE_H
#define OTA_TRANSPORT_PROBE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OTA_PROBE_BLOCK_BYTES 16U
#define OTA_PROBE_BLOCK_COUNT 3U
#define OTA_PROBE_LINE_BYTES (8U + OTA_PROBE_BLOCK_BYTES * 2U + 8U)

typedef enum {
    OTA_PROBE_WAITING,
    OTA_PROBE_REQUEST,
    OTA_PROBE_TIMEOUT,
} ota_probe_action_t;

typedef struct {
    uint8_t image[OTA_PROBE_BLOCK_BYTES * OTA_PROBE_BLOCK_COUNT];
    uint8_t block;
    uint8_t attempts;
    uint32_t last_request_ms;
} ota_probe_t;

void ota_probe_init(ota_probe_t *probe, uint32_t now);
ota_probe_action_t ota_probe_next(const ota_probe_t *probe, uint32_t now);
void ota_probe_sent(ota_probe_t *probe, uint32_t now);
bool ota_probe_receive(ota_probe_t *probe, const uint8_t *line, size_t length);
uint32_t ota_crc32_update(uint32_t crc, const uint8_t *bytes, size_t length);
uint32_t ota_probe_crc32(const uint8_t *bytes, size_t length);

#endif
