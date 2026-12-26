#ifndef OTA_REMOTE_UPDATE_H
#define OTA_REMOTE_UPDATE_H

#include <stdbool.h>
#include "write_probe.h"

bool ota_remote_can_download(void);
#ifdef GATEWAY_OTA_AB
char ota_remote_target_slot(void);
uint32_t ota_remote_running_version(void);
uint32_t ota_remote_version_floor(void);
ota_write_status_t ota_remote_begin_signed(const uint8_t *manifest, size_t length, uint32_t crc,
                                           uint32_t *size);
void ota_remote_abort(void);
#else
ota_write_status_t ota_remote_begin(uint32_t size, uint32_t crc);
#endif
ota_write_status_t ota_remote_write(uint32_t offset, const uint8_t *block, size_t size);
ota_write_status_t ota_remote_finish(void);

#endif
