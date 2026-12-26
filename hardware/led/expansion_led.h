#ifndef EXPANSION_LED_H
#define EXPANSION_LED_H

#include <stdint.h>

void expansion_led_init(void);
/* Common brightness for LED1..LED4, from off (0) to full (255). */
void expansion_led_set_brightness(uint8_t level);

#endif
