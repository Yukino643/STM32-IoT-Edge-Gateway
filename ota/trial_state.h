#ifndef OTA_TRIAL_STATE_H
#define OTA_TRIAL_STATE_H

#include <stddef.h>
#include <stdint.h>

#define OTA_TRIAL_MAGIC 0x314C5254UL
#define OTA_TRIAL_ERASED 0xFFU
#define OTA_TRIAL_ATTEMPTED 0x5AU
#define OTA_TRIAL_CONFIRMED 0xA5U
#define OTA_TRIAL_LIMIT_MS 60000U

typedef struct {
    uint32_t magic;
    uint32_t image_crc;
    uint32_t image_size;
    uint8_t attempt;
    uint8_t confirmation;
    uint16_t reserved;
} ota_trial_record_t;

_Static_assert(sizeof(ota_trial_record_t) == 16U &&
               offsetof(ota_trial_record_t, attempt) == 12U &&
               offsetof(ota_trial_record_t, confirmation) == 13U,
               "Unexpected trial record layout");

typedef enum {
    OTA_TRIAL_FALLBACK,
    OTA_TRIAL_PENDING,
    OTA_TRIAL_ACTIVE_OR_FAILED,
    OTA_TRIAL_ACCEPTED,
} ota_trial_state_t;

static inline ota_trial_state_t ota_trial_flags(uint8_t attempt, uint8_t confirmation, uint16_t reserved)
{
    if (reserved != UINT16_MAX) {
        return OTA_TRIAL_FALLBACK;
    }
    if (attempt == OTA_TRIAL_ERASED && confirmation == OTA_TRIAL_ERASED) {
        return OTA_TRIAL_PENDING;
    }
    if (attempt == OTA_TRIAL_ATTEMPTED) {
        if (confirmation == OTA_TRIAL_ERASED) {
            return OTA_TRIAL_ACTIVE_OR_FAILED;
        }
        if (confirmation == OTA_TRIAL_CONFIRMED) {
            return OTA_TRIAL_ACCEPTED;
        }
    }
    return OTA_TRIAL_FALLBACK;
}

static inline ota_trial_state_t ota_trial_state(const volatile ota_trial_record_t *record)
{
    return record->magic == OTA_TRIAL_MAGIC ?
        ota_trial_flags(record->attempt, record->confirmation, record->reserved) : OTA_TRIAL_FALLBACK;
}

static inline uint32_t ota_trial_select(uint32_t fallback, uint32_t candidate,
                                       ota_trial_state_t state, int candidate_valid, int fallback_valid)
{
    if (candidate_valid && (state == OTA_TRIAL_ACCEPTED ||
                           (state == OTA_TRIAL_PENDING && fallback_valid))) {
        return candidate;
    }
    return fallback;
}

#endif
