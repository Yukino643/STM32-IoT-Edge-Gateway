#include "write_probe.h"

#include <string.h>

#include "flash_layout.h"
#include "stm32f4xx_hal.h"
#include "transport_probe.h"

#define STAGE_BASE OTA_TEST_STAGE_A_BASE
#define ERASE_SECTOR_COUNT 2U
#define LARGE_SECTOR_BYTES 0x20000U

_Static_assert(OTA_SLOT_A_BASE == FLASH_BASE + LARGE_SECTOR_BYTES, "Unexpected sector 5 base");
_Static_assert(STAGE_BASE + OTA_WRITE_IMAGE_BYTES <= OTA_SLOT_A_BASE + ERASE_SECTOR_COUNT * LARGE_SECTOR_BYTES,
               "Probe image exceeds sectors 5 and 6");
_Static_assert(OTA_SLOT_A_BASE + ERASE_SECTOR_COUNT * LARGE_SECTOR_BYTES <= OTA_SLOT_B_BASE,
               "Probe erasure overlaps active slot");
_Static_assert((STAGE_BASE % 4U) == 0U && (OTA_WRITE_IMAGE_BYTES % 4U) == 0U, "Word alignment required");

static bool a_vectors_blank(void)
{
    const volatile uint32_t *const vectors = (const volatile uint32_t *)OTA_SLOT_A_BASE;
    return vectors[0] == UINT32_MAX && vectors[1] == UINT32_MAX;
}

static ota_write_status_t erase_stage(void)
{
    FLASH_EraseInitTypeDef erase = {
        .TypeErase = FLASH_TYPEERASE_SECTORS,
        .Sector = FLASH_SECTOR_5,
        .NbSectors = ERASE_SECTOR_COUNT,
        .VoltageRange = FLASH_VOLTAGE_RANGE_3,
    };
    uint32_t failed_sector;
    if (HAL_FLASH_Unlock() != HAL_OK) {
        return OTA_WRITE_UNLOCK;
    }
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP | FLASH_FLAG_OPERR | FLASH_FLAG_WRPERR |
                           FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);
    const HAL_StatusTypeDef erased = HAL_FLASHEx_Erase(&erase, &failed_sector);
    if (HAL_FLASH_Lock() != HAL_OK) {
        return OTA_WRITE_LOCK;
    }
    return erased == HAL_OK && a_vectors_blank() ? OTA_WRITE_OK : OTA_WRITE_ERASE;
}

ota_write_status_t ota_write_stage_block(uint32_t offset, const uint8_t *block, size_t size)
{
    if (SCB->VTOR != OTA_SLOT_B_BASE || block == NULL || size == 0U ||
        offset >= OTA_WRITE_IMAGE_BYTES || size > OTA_WRITE_IMAGE_BYTES - offset ||
        ((offset | size) & 3U) != 0U) {
        return OTA_WRITE_LAYOUT;
    }
    if (offset == 0U && ota_write_verify() != OTA_WRITE_OK) {
        /* Only the first validated block may start erasure. Keep A's vectors erased. */
        const ota_write_status_t erased = erase_stage();
        if (erased != OTA_WRITE_OK) {
            return erased;
        }
    }
    if (!a_vectors_blank()) {
        return OTA_WRITE_LAYOUT;
    }

    const uint32_t address = STAGE_BASE + offset;
    const uint8_t *const stored = (const uint8_t *)address;
    if (memcmp(stored, block, size) == 0) {
        return OTA_WRITE_OK;
    }
    if (HAL_FLASH_Unlock() != HAL_OK) {
        return OTA_WRITE_UNLOCK;
    }
    HAL_StatusTypeDef status = HAL_OK;
    for (size_t index = 0; index < size && status == HAL_OK; index += sizeof(uint32_t)) {
        uint32_t word;
        memcpy(&word, block + index, sizeof(word));
        const uint32_t destination = address + (uint32_t)index;
        if (*(const volatile uint32_t *)destination != word) {
            status = HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, destination, word);
        }
    }
    const HAL_StatusTypeDef locked = HAL_FLASH_Lock();
    FLASH_FlushCaches();
    __DSB();
    __ISB();
    if (locked != HAL_OK) {
        return OTA_WRITE_LOCK;
    }
    if (status != HAL_OK) {
        return OTA_WRITE_PROGRAM;
    }
    return memcmp(stored, block, size) == 0 ? OTA_WRITE_OK : OTA_WRITE_READBACK;
}

ota_write_status_t ota_write_verify(void)
{
    if (SCB->VTOR != OTA_SLOT_B_BASE || !a_vectors_blank()) {
        return OTA_WRITE_LAYOUT;
    }
    const uint8_t *const stored = (const uint8_t *)STAGE_BASE;
    return ota_crc32_update(0U, stored, OTA_WRITE_IMAGE_BYTES) == OTA_WRITE_IMAGE_CRC ?
        OTA_WRITE_OK : OTA_WRITE_READBACK;
}

const char *ota_write_status_text(ota_write_status_t status)
{
    switch (status) {
    case OTA_WRITE_OK:       return "OK";
    case OTA_WRITE_LAYOUT:   return "failed: slot, vectors or address";
    case OTA_WRITE_UNLOCK:   return "failed: Flash unlock";
    case OTA_WRITE_ERASE:    return "failed: sector 5/6 erase";
    case OTA_WRITE_PROGRAM:  return "failed: Flash program";
    case OTA_WRITE_LOCK:     return "failed: Flash lock";
    case OTA_WRITE_READBACK: return "failed: Flash readback mismatch";
    case OTA_WRITE_AUTHORIZATION: return "failed: release authorization";
    case OTA_WRITE_IMAGE:    return "failed: image validation";
    }
    return "failed: unknown Flash status";
}
