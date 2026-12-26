#ifndef EXPANSION_KEY_H
#define EXPANSION_KEY_H

#include <stdint.h>

typedef struct {
    uint8_t pressed;
    uint8_t released;
} expansion_key_events_t;

void expansion_key_init(void);
/* Call periodically from one task after init. Bits 0..3 represent SW1..SW4. */
expansion_key_events_t expansion_key_scan(void);

#endif
