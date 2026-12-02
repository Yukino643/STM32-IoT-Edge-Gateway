#ifndef OTA_AB_STATE_H
#define OTA_AB_STATE_H

#include "flash_layout.h"
#include "trial_state.h"

#define OTA_AB_MAGIC 0x324C5254UL

typedef struct {
    ota_trial_record_t trial;
    uint32_t version;
} ota_ab_record_t;

_Static_assert(sizeof(ota_ab_record_t) == 20U, "Unexpected slot record layout");

static inline uint32_t ota_ab_other_slot(uint32_t base)
{
    return base == OTA_SLOT_A_BASE ? OTA_SLOT_B_BASE : OTA_SLOT_A_BASE;
}

static inline uint32_t ota_ab_meta_base(uint32_t base)
{
    return base == OTA_SLOT_A_BASE ? OTA_AB_META_A_BASE : OTA_AB_META_B_BASE;
}

static inline ota_trial_state_t ota_ab_state(const volatile ota_ab_record_t *record)
{
    if (record->trial.magic != OTA_AB_MAGIC || record->version == 0U ||
        record->trial.image_size <= OTA_SLOT_VECTOR_BYTES ||
        record->trial.image_size > OTA_SLOT_BYTES) {
        return OTA_TRIAL_FALLBACK;
    }
    return ota_trial_flags(record->trial.attempt, record->trial.confirmation, record->trial.reserved);
}

#endif
