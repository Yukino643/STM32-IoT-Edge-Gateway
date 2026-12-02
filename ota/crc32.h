#ifndef OTA_CRC32_H
#define OTA_CRC32_H

#include <stddef.h>
#include <stdint.h>

static inline uint32_t ota_crc32(uint32_t crc, const uint8_t *bytes, size_t length)
{
    crc ^= UINT32_MAX;
    for (size_t index = 0; index < length; ++index) {
        crc ^= bytes[index];
        for (unsigned bit = 0; bit < 8U; ++bit) {
            const uint32_t polynomial = (crc & 1U) != 0U ? 0xEDB88320U : 0U;
            crc = (crc >> 1U) ^ polynomial;
        }
    }
    return crc ^ UINT32_MAX;
}

#endif
