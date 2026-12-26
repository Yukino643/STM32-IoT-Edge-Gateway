#ifndef ILI9341_H
#define ILI9341_H

#include <stdbool.h>
#include <stddef.h>
#include "stm32f4xx_hal.h"

#define ILI9341_WIDTH 320U
#define ILI9341_HEIGHT 240U

/* Owned by the display task. Poll returns HAL_BUSY during reset and sleep-out. */
HAL_StatusTypeDef ili9341_init(void);
HAL_StatusTypeDef ili9341_poll(void);
/* Pixels must stay in DMA-accessible SRAM until wait_write returns. */
HAL_StatusTypeDef ili9341_start_write(uint16_t x, uint16_t y, const uint16_t *pixels,
                                    size_t width, size_t rows);
HAL_StatusTypeDef ili9341_wait_write(void);
HAL_StatusTypeDef ili9341_backlight(bool enabled);

#endif
