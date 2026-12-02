#include "trial_app.h"

#include <string.h>

#include "../APP/environment_app.h"
#include "../APP/rs485_app.h"
#include "../APP/tft_app.h"
#include "../APP/uart_app.h"
#include "flash_layout.h"
#include "trial_state.h"
#ifdef GATEWAY_OTA_AB
#include "ab_state.h"
#endif

#ifdef GATEWAY_OTA_REMOTE_CANDIDATE
#define TRIAL_BASE OTA_SLOT_B_BASE
#define RECORD_BASE OTA_REMOTE_TRIAL_META_BASE
#define TRIAL_LABEL "B"
#define FALLBACK_LABEL "A"
#else
#define TRIAL_BASE OTA_SLOT_A_BASE
#define RECORD_BASE OTA_TRIAL_META_BASE
#define TRIAL_LABEL "A"
#define FALLBACK_LABEL "B"
#endif

#ifdef GATEWAY_OTA_AB
#if defined(GATEWAY_OTA_REMOTE_CANDIDATE)
#undef RECORD_BASE
#define RECORD_BASE OTA_AB_META_B_BASE
#else
#undef RECORD_BASE
#define RECORD_BASE OTA_AB_META_A_BASE
#endif
#endif

static ota_trial_state_t trial_state(void)
{
#ifdef GATEWAY_OTA_AB
    const volatile ota_ab_record_t *record = (const volatile ota_ab_record_t *)RECORD_BASE;
    return record->version == GATEWAY_OTA_VERSION ? ota_ab_state(record) : OTA_TRIAL_FALLBACK;
#else
    return ota_trial_state((const volatile ota_trial_record_t *)RECORD_BASE);
#endif
}
static bool active;
static bool accepted;
static uint32_t started;
static uint32_t accepted_at;
static const char *pending_log;

static void report(void)
{
    if (pending_log != NULL &&
        uart_transmit(&huart1, (const uint8_t *)pending_log, (uint16_t)strlen(pending_log)) == HAL_OK) {
        pending_log = NULL;
    }
}

static bool local_health_ready(uint32_t telemetry_started)
{
    modbus_sample_t modbus;
    environment_sample_t environment;
    return telemetry_started >= 2U && tft_app_get_completed_frames() != 0U &&
           rs485_app_get_sample(&modbus) == MODBUS_OK &&
           environment_app_get_sample(&environment) == ENVIRONMENT_APP_READY;
}

static bool persist_confirmation(void)
{
    if (SCB->VTOR != TRIAL_BASE || trial_state() != OTA_TRIAL_ACTIVE_OR_FAILED ||
        HAL_FLASH_Unlock() != HAL_OK) {
        return false;
    }
    const HAL_StatusTypeDef write = HAL_FLASH_Program(
        FLASH_TYPEPROGRAM_BYTE, RECORD_BASE + offsetof(ota_trial_record_t, confirmation),
        OTA_TRIAL_CONFIRMED);
    const HAL_StatusTypeDef lock = HAL_FLASH_Lock();
    FLASH_FlushCaches();
    __DSB();
    __ISB();
    return write == HAL_OK && lock == HAL_OK && trial_state() == OTA_TRIAL_ACCEPTED;
}

void ota_trial_app_start(void)
{
    if (SCB->VTOR != TRIAL_BASE) {
        return;
    }
    const ota_trial_state_t state = trial_state();
    active = state == OTA_TRIAL_ACTIVE_OR_FAILED;
    started = HAL_GetTick();
    if (active) {
        pending_log = "[OTA] " TRIAL_LABEL " trial started: waiting for local health\r\n";
    } else if (state == OTA_TRIAL_ACCEPTED) {
        pending_log = "[OTA] " TRIAL_LABEL " confirmed boot\r\n";
    }
}

void ota_trial_app_poll(uint32_t telemetry_started)
{
    report();
    if (!active) {
        return;
    }
    const uint32_t now = HAL_GetTick();
    if (accepted) {
        /* Give the UART queue and wire time to drain, then reload durable state. */
        if (now - accepted_at >= 150U) {
            NVIC_SystemReset();
        }
        return;
    }
    const uint32_t elapsed = now - started;
    if (elapsed >= OTA_TRIAL_LIMIT_MS) {
        active = false;
        pending_log = "[OTA] " TRIAL_LABEL " trial expired; rolling back to " FALLBACK_LABEL "\r\n";
        report();
        /* The IWDG owns timeout recovery, including a hung task or ISR. */
        return;
    }

    IWDG->KR = 0xAAAAU;
    if (!local_health_ready(telemetry_started)) {
        return;
    }
    accepted = persist_confirmation();
    if (accepted) {
        accepted_at = HAL_GetTick();
        pending_log = "[OTA] " TRIAL_LABEL " confirmation saved automatically; rebooting\r\n";
    } else {
        active = false;
        pending_log = "[OTA] " TRIAL_LABEL " confirmation write failed; watchdog will reset\r\n";
    }
}
