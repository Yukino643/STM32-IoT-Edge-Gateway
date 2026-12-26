#include "remote_update.h"

#include <string.h>

#include "flash_layout.h"
#include "signature.h"
#include "stm32f4xx_hal.h"
#include "trial_state.h"
#ifdef GATEWAY_OTA_AB
#include "ab_state.h"
#include "ota_public_key.h"
#else
#include "remote_release.h"
#endif

static ota_signed_image_t release;
static uint32_t next_offset;
static bool authorized;

#ifdef GATEWAY_OTA_AB
static uint32_t image_crc;

bool ota_remote_can_download(void)
{
    const uint32_t base = SCB->VTOR;
    if (base != OTA_SLOT_A_BASE && base != OTA_SLOT_B_BASE) {
        return false;
    }
    const volatile ota_ab_record_t *running = (const volatile ota_ab_record_t *)ota_ab_meta_base(base);
    return (FLASH->OPTCR & FLASH_OPTCR_WDG_SW) != 0U &&
           ota_ab_state(running) == OTA_TRIAL_ACCEPTED && running->version == GATEWAY_OTA_VERSION;
}

char ota_remote_target_slot(void)
{
    return SCB->VTOR == OTA_SLOT_A_BASE ? 'B' : 'A';
}

uint32_t ota_remote_running_version(void)
{
    const volatile ota_ab_record_t *running = (const volatile ota_ab_record_t *)ota_ab_meta_base(SCB->VTOR);
    return running->version;
}

uint32_t ota_remote_version_floor(void)
{
    const uint32_t base = SCB->VTOR;
    const uint32_t running_version = ota_remote_running_version();
    const volatile ota_ab_record_t *target =
        (const volatile ota_ab_record_t *)ota_ab_meta_base(ota_ab_other_slot(base));
    const ota_trial_state_t state = ota_ab_state(target);
    /* A previously armed version gets one trial. Publish a higher version after rollback. */
    return state != OTA_TRIAL_FALLBACK && target->version > running_version ?
           target->version : running_version;
}

void ota_remote_abort(void)
{
    authorized = false;
}
#else
static const volatile uint32_t *const record = (const volatile uint32_t *)OTA_REMOTE_TRIAL_META_BASE;

_Static_assert(OTA_SLOT_B_BASE == FLASH_BASE + 0x80000UL, "Check sector 8 base");
_Static_assert(OTA_SLOT_B_BASE + 3UL * 0x20000UL == OTA_TRIAL_META_BASE, "Keep metadata outside slot B");

bool ota_remote_can_download(void)
{
    return SCB->VTOR == OTA_SLOT_A_BASE && (FLASH->OPTCR & FLASH_OPTCR_WDG_SW) != 0U &&
           record[0] == UINT32_MAX && record[1] == UINT32_MAX &&
           record[2] == UINT32_MAX && record[3] == UINT32_MAX;
}
#endif

static void flush_flash_cache(void)
{
    FLASH_FlushCaches();
    __DSB();
    __ISB();
}

static ota_write_status_t program_words(uint32_t address, const uint8_t *bytes, size_t size)
{
    if (HAL_FLASH_Unlock() != HAL_OK) {
        return OTA_WRITE_UNLOCK;
    }
    HAL_StatusTypeDef result = HAL_OK;
    for (size_t i = 0; i < size && result == HAL_OK; i += sizeof(uint32_t)) {
        uint32_t word;
        memcpy(&word, bytes + i, sizeof(word));
        if (word != UINT32_MAX) {
            result = HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, address + (uint32_t)i, word);
        }
    }
    const HAL_StatusTypeDef lock = HAL_FLASH_Lock();
    flush_flash_cache();
    if (lock != HAL_OK) {
        return OTA_WRITE_LOCK;
    }
    if (result != HAL_OK) {
        return OTA_WRITE_PROGRAM;
    }
    return memcmp((const void *)address, bytes, size) == 0 ? OTA_WRITE_OK : OTA_WRITE_READBACK;
}

static ota_write_status_t erase_sectors(uint32_t sector, uint32_t count)
{
    FLASH_EraseInitTypeDef erase = {
        .TypeErase = FLASH_TYPEERASE_SECTORS,
        .Sector = sector,
        .NbSectors = count,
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
    if (erased != HAL_OK) {
        return OTA_WRITE_ERASE;
    }
    return OTA_WRITE_OK;
}

#ifdef GATEWAY_OTA_AB
ota_write_status_t ota_remote_begin_signed(const uint8_t *manifest, size_t length, uint32_t crc,
                                           uint32_t *size)
{
    if (authorized || !ota_remote_can_download() ||
        ota_signature_authorize_update(manifest, length, ota_public_key, SCB->VTOR,
            ota_remote_version_floor(), &release) != OTA_SIGNATURE_OK ||
        (release.size & 3U) != 0U) {
        return OTA_WRITE_AUTHORIZATION;
    }
    const bool slot_a = release.target_base == OTA_SLOT_A_BASE;
    ota_write_status_t status = erase_sectors(slot_a ? FLASH_SECTOR_1 : FLASH_SECTOR_2, 1U);
    if (status == OTA_WRITE_OK) {
        status = erase_sectors(slot_a ? FLASH_SECTOR_5 : FLASH_SECTOR_8,
                               (release.size + 0x1FFFFUL) / 0x20000UL);
    }
    if (status != OTA_WRITE_OK) {
        return status;
    }
    image_crc = crc;
    next_offset = 0U;
    authorized = true;
    *size = release.size;
    return OTA_WRITE_OK;
}
#else
ota_write_status_t ota_remote_begin(uint32_t size, uint32_t crc)
{
    if (authorized || !ota_remote_can_download() || (size & 3U) != 0U || crc != OTA_REMOTE_IMAGE_CRC ||
        ota_signature_authorize_update(ota_remote_manifest, sizeof(ota_remote_manifest),
            ota_remote_public_key, SCB->VTOR, 1U, &release) != OTA_SIGNATURE_OK || size != release.size) {
        return OTA_WRITE_LAYOUT;
    }
    const ota_write_status_t status = erase_sectors(FLASH_SECTOR_8, (size + 0x1FFFFUL) / 0x20000UL);
    if (status != OTA_WRITE_OK) {
        return status;
    }
    next_offset = 0U;
    authorized = true;
    return OTA_WRITE_OK;
}
#endif

ota_write_status_t ota_remote_write(uint32_t offset, const uint8_t *block, size_t size)
{
    if (!authorized || !ota_remote_can_download() || block == NULL || size == 0U ||
        offset != next_offset || offset >= release.size || size > release.size - offset || (size & 3U) != 0U) {
        return OTA_WRITE_LAYOUT;
    }
    const ota_write_status_t status = program_words(release.target_base + offset, block, size);
    if (status == OTA_WRITE_OK) {
        next_offset += (uint32_t)size;
    }
    return status;
}

ota_write_status_t ota_remote_finish(void)
{
    if (!authorized || !ota_remote_can_download() || next_offset != release.size) {
        return OTA_WRITE_LAYOUT;
    }
    if (ota_signature_check_image(&release, (const uint8_t *)release.target_base, release.size) != OTA_SIGNATURE_OK) {
        return OTA_WRITE_IMAGE;
    }
    /* Publish the magic last, after the candidate and the rest of the record have been read back. */
#ifdef GATEWAY_OTA_AB
    const uint32_t details[] = {image_crc, release.size, UINT32_MAX, release.version};
    const uint32_t magic = OTA_AB_MAGIC;
    const uint32_t address = ota_ab_meta_base(release.target_base);
#else
    const uint32_t details[] = {OTA_REMOTE_IMAGE_CRC, release.size};
    const uint32_t magic = OTA_TRIAL_MAGIC;
    const uint32_t address = OTA_REMOTE_TRIAL_META_BASE;
#endif
    const ota_write_status_t status = program_words(address + 4U,
                                                   (const uint8_t *)details, sizeof(details));
    return status == OTA_WRITE_OK ? program_words(address,
        (const uint8_t *)&magic, sizeof(magic)) : status;
}
