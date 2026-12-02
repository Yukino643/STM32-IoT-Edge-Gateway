#include "signature_probe.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "../APP/uart_app.h"
#include "FreeRTOS.h"
#include "task.h"
#include "flash_layout.h"
#include "signature.h"
#include "signature_fixture.h"
#include "write_probe.h"

#define SIGNATURE_STACK_WORDS 1536U

static StaticTask_t signature_task_control;
static StackType_t signature_stack[SIGNATURE_STACK_WORDS];

_Static_assert(OTA_TEST_STAGE_A_BASE + OTA_WRITE_IMAGE_BYTES <= OTA_SLOT_B_BASE,
               "Staged probe image must fit in A");
_Static_assert(OTA_FIXTURE_IMAGE_SIZE == OTA_WRITE_IMAGE_BYTES,
               "Fixture must match staged probe image");

/* Kept visible to the debugger if the diagnostic UART queue cannot accept the log. */
volatile HAL_StatusTypeDef ota_signature_probe_log_status = HAL_BUSY;

static void report(const char *message)
{
    for (unsigned attempt = 0U; attempt < 20U; ++attempt) {
        ota_signature_probe_log_status =
            uart_transmit(&huart1, (const uint8_t *)message, (uint16_t)strlen(message));
        if (ota_signature_probe_log_status != HAL_BUSY) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(10U));
    }
}

static void signature_task(void *parameters)
{
    (void)parameters;
    const volatile uint32_t *const a_vectors = (const volatile uint32_t *)OTA_SLOT_A_BASE;
    const uint8_t *const staged_image = (const uint8_t *)OTA_TEST_STAGE_A_BASE;
    if (SCB->VTOR != OTA_SLOT_B_BASE ||
        a_vectors[0] != UINT32_MAX || a_vectors[1] != UINT32_MAX) {
        report("[OTA] Signature probe failed: unexpected slot or A vectors\r\n");
    } else {
        const ota_signature_status_t genuine = ota_signature_check(
            ota_fixture_manifest, ota_fixture_signature, ota_fixture_public_key,
            staged_image, OTA_WRITE_IMAGE_BYTES, OTA_SLOT_A_BASE, OTA_FIXTURE_VERSION);
        uint8_t changed[OTA_SIGNATURE_BYTES];
        memcpy(changed, ota_fixture_signature, sizeof(changed));
        changed[32] ^= 1U;
        const ota_signature_status_t tampered = ota_signature_check(
            ota_fixture_manifest, changed, ota_fixture_public_key,
            staged_image, OTA_WRITE_IMAGE_BYTES, OTA_SLOT_A_BASE, OTA_FIXTURE_VERSION);

        char message[UART_TX_CAPACITY];
        const uint32_t free_stack = (uint32_t)uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t);
        const int length = (genuine == OTA_SIGNATURE_OK && tampered == OTA_SIGNATURE_INVALID) ?
            snprintf(message, sizeof(message),
                     "[OTA] Signature OK: %u bytes, tampered signature rejected, stack free=%" PRIu32 " B\r\n",
                     OTA_WRITE_IMAGE_BYTES, free_stack) :
            snprintf(message, sizeof(message),
                     "[OTA] Signature probe failed: valid=%d tampered=%d stack free=%" PRIu32 " B\r\n",
                     (int)genuine, (int)tampered, free_stack);
        if (length > 0 && (size_t)length < sizeof(message)) {
            report(message);
        } else {
            report("[OTA] Signature probe failed: log formatting\r\n");
        }
    }
    vTaskDelete(NULL);
}

void ota_signature_probe_start(void)
{
    if (xTaskCreateStatic(signature_task, "ota_sig", SIGNATURE_STACK_WORDS, NULL,
                          tskIDLE_PRIORITY + 1U, signature_stack,
                          &signature_task_control) == NULL) {
        report("[OTA] Signature probe failed: task creation\r\n");
    }
}
