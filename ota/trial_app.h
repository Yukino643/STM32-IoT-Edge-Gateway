#ifndef OTA_TRIAL_APP_H
#define OTA_TRIAL_APP_H

#include <stdint.h>

void ota_trial_app_start(void);
void ota_trial_app_poll(uint32_t telemetry_started);

#endif
