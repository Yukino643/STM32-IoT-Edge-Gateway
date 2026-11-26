#ifndef KEY_H
#define KEY_H

#include <stdbool.h>
#include "main.h"

typedef enum {
    KEY_EVENT_NONE = 0,
    KEY_EVENT_PRESSED,
    KEY_EVENT_RELEASED
} key_event_t;

void key_init(void);
key_event_t key_scan_event(void);

#endif
