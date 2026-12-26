#ifndef BUZZER_H
#define BUZZER_H

#include <stdbool.h>
#include "main.h"

typedef enum {
    BUZZER_ACTIVE_GPIO,
    BUZZER_PASSIVE_PWM,
} buzzer_mode_t;

/* Initialize once after SystemClock_Config. Both modes start silent. */
HAL_StatusTypeDef buzzer_init(buzzer_mode_t mode);
/* Call from the owning task after successful initialization. */
void buzzer_set(bool enabled);

#endif
