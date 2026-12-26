#ifndef OTA_WRITE_PROBE_H
#define OTA_WRITE_PROBE_H

#include <stddef.h>
#include <stdint.h>

#define OTA_WRITE_IMAGE_BYTES 191224U
#define OTA_WRITE_IMAGE_CRC   0x02BD4D7AU

typedef enum {
    OTA_WRITE_OK,
    OTA_WRITE_LAYOUT,
    OTA_WRITE_UNLOCK,
    OTA_WRITE_ERASE,
    OTA_WRITE_PROGRAM,
    OTA_WRITE_LOCK,
    OTA_WRITE_READBACK,
    OTA_WRITE_AUTHORIZATION,
    OTA_WRITE_IMAGE,
} ota_write_status_t;

ota_write_status_t ota_write_stage_block(uint32_t offset, const uint8_t *block, size_t size);
ota_write_status_t ota_write_verify(void);
const char *ota_write_status_text(ota_write_status_t status);

#endif
