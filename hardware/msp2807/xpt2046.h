#ifndef XPT2046_H
#define XPT2046_H

#include "stm32f4xx_hal.h"

typedef struct {
    uint16_t x;
    uint16_t y;
} xpt2046_point_t;

typedef enum {
    XPT2046_RELEASED,
    XPT2046_PRESSED,
    XPT2046_UNSTABLE,
    XPT2046_IO_ERROR
} xpt2046_result_t;

HAL_StatusTypeDef xpt2046_init(void);
/* Only XPT2046_PRESSED updates point. Call from the display task. */
xpt2046_result_t xpt2046_read(xpt2046_point_t *point);

#endif
