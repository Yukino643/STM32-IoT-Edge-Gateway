#include <assert.h>
#include <stdio.h>

#include "flash_layout.h"
#include "trial_state.h"

int main(void)
{
    ota_trial_record_t record = {
        OTA_TRIAL_MAGIC, 0x12345678U, 1234U, OTA_TRIAL_ERASED, OTA_TRIAL_ERASED, UINT16_MAX,
    };
    const uint32_t a = OTA_SLOT_A_BASE;
    const uint32_t b = OTA_SLOT_B_BASE;

    assert(ota_trial_state(&record) == OTA_TRIAL_PENDING);
    assert(ota_trial_select(b, a, ota_trial_state(&record), 1, 1) == a);
    assert(ota_trial_select(b, a, ota_trial_state(&record), 1, 0) == b);
    assert(ota_trial_select(b, a, ota_trial_state(&record), 0, 1) == b);

    record.attempt = OTA_TRIAL_ATTEMPTED;
    assert(ota_trial_state(&record) == OTA_TRIAL_ACTIVE_OR_FAILED);
    assert(ota_trial_select(b, a, ota_trial_state(&record), 1, 1) == b);

    record.confirmation = OTA_TRIAL_CONFIRMED;
    assert(ota_trial_state(&record) == OTA_TRIAL_ACCEPTED);
    assert(ota_trial_select(b, a, ota_trial_state(&record), 1, 1) == a);
    assert(ota_trial_select(b, a, ota_trial_state(&record), 0, 1) == b);

    for (unsigned attempt = 0U; attempt <= UINT8_MAX; ++attempt) {
        for (unsigned confirmation = 0U; confirmation <= UINT8_MAX; ++confirmation) {
            record.attempt = (uint8_t)attempt;
            record.confirmation = (uint8_t)confirmation;
            const int select_a = (attempt == OTA_TRIAL_ERASED && confirmation == OTA_TRIAL_ERASED) ||
                                 (attempt == OTA_TRIAL_ATTEMPTED && confirmation == OTA_TRIAL_CONFIRMED);
            assert(ota_trial_select(b, a, ota_trial_state(&record), 1, 1) == (select_a ? a : b));
        }
    }

    record.attempt = OTA_TRIAL_ATTEMPTED;
    record.confirmation = OTA_TRIAL_CONFIRMED;
    record.reserved = 0xFFFEU;
    assert(ota_trial_state(&record) == OTA_TRIAL_FALLBACK);
    record.reserved = UINT16_MAX;
    record.magic = UINT32_MAX;
    assert(ota_trial_state(&record) == OTA_TRIAL_FALLBACK);
    puts("OTA trial state checks passed (65,536 marker combinations).");
    return 0;
}
