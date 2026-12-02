#include "flash_probe.h"

#include "flash_layout.h"
#include "transport_probe.h"
#include "stm32f4xx_hal.h"

#define PROBE_BYTES (OTA_PROBE_BLOCK_BYTES * OTA_PROBE_BLOCK_COUNT)
#define PROBE_ADDRESS (OTA_SLOT_B_BASE + OTA_SLOT_BYTES - PROBE_BYTES)

_Static_assert(OTA_SLOT_A_BASE + OTA_SLOT_BYTES <= OTA_SLOT_B_BASE, "OTA slots overlap");
_Static_assert(OTA_SLOT_B_BASE + OTA_SLOT_BYTES - 1U <= FLASH_END, "B slot exceeds flash");

const char *ota_flash_probe_run(const uint8_t *image)
{
    const volatile uint8_t *const flash = (const volatile uint8_t *)PROBE_ADDRESS;
    if (SCB->VTOR != OTA_SLOT_A_BASE) {
        return "[OTA] B flash failed: wrong active slot\r\n";
    }

    bool needs_write = false;
    for (size_t i = 0; i < PROBE_BYTES; ++i) {
        if (image[i] != (uint8_t)i) {
            return "[OTA] B flash failed: unexpected test bytes\r\n";
        }
        const uint8_t previous = flash[i];
        if (previous == UINT8_MAX) {
            needs_write = true;
        } else if (previous != image[i]) {
            return "[OTA] B flash failed: test area occupied\r\n";
        }
    }

    if (needs_write) {
        if (HAL_FLASH_Unlock() != HAL_OK) {
            return "[OTA] B flash failed: unlock error\r\n";
        }
        HAL_StatusTypeDef status = HAL_OK;
        /* Only program blank bytes, so an identical probe can resume after reset. */
        for (size_t i = 0; i < PROBE_BYTES && status == HAL_OK; ++i) {
            if (flash[i] == UINT8_MAX) {
                status = HAL_FLASH_Program(FLASH_TYPEPROGRAM_BYTE, PROBE_ADDRESS + (uint32_t)i, image[i]);
            }
        }
        const HAL_StatusTypeDef locked = HAL_FLASH_Lock();
        FLASH_FlushCaches();
        __DSB();
        __ISB();
        if (locked != HAL_OK) {
            return "[OTA] B flash failed: lock error\r\n";
        }
        if (status != HAL_OK) {
            return "[OTA] B flash failed: program error\r\n";
        }
    }

    for (size_t i = 0; i < PROBE_BYTES; ++i) {
        if (flash[i] != image[i]) {
            return "[OTA] B flash failed: readback mismatch\r\n";
        }
    }
    return "[OTA] B flash test OK: 48 bytes verified\r\n";
}
