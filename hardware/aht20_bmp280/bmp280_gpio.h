#ifndef BMP280_GPIO_H
#define BMP280_GPIO_H

#include <stdbool.h>
#include "stm32f4xx_hal.h"

typedef enum {
    BMP280_GPIO_OK = 0,
    BMP280_GPIO_ADDRESS_NACK,
    BMP280_GPIO_DATA_NACK,
    BMP280_GPIO_SCL_TIMEOUT,
    BMP280_GPIO_SDA_LOW,
    BMP280_GPIO_UNAVAILABLE,
    BMP280_GPIO_NOT_PROBED
} bmp280_gpio_result_t;

/* The caller owns I2C1 exclusively. address is the unshifted 7-bit address. */
bmp280_gpio_result_t bmp280_gpio_transfer(I2C_HandleTypeDef *bus, uint8_t address,
                                         uint8_t reg, uint8_t *data, uint16_t size,
                                         bool read, bool keep_gpio);

#endif
