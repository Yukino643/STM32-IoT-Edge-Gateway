#include "bmp280_gpio.h"

#define SCL GPIO_PIN_6
#define SDA GPIO_PIN_7
#define PHASE_US 10U
#define SCL_TIMEOUT_US 250U

static void delay_cycles(uint32_t cycles)
{
    uint32_t start = DWT->CYCCNT;
    while ((uint32_t)(DWT->CYCCNT - start) < cycles) {
    }
}

static void drive(uint16_t pin, GPIO_PinState level, uint32_t phase)
{
    HAL_GPIO_WritePin(GPIOB, pin, level);
    delay_cycles(phase);
}

static bmp280_gpio_result_t raise_scl(uint32_t phase)
{
    HAL_GPIO_WritePin(GPIOB, SCL, GPIO_PIN_SET);
    uint32_t start = DWT->CYCCNT;
    while (HAL_GPIO_ReadPin(GPIOB, SCL) == GPIO_PIN_RESET) {
        if ((uint32_t)(DWT->CYCCNT - start) >= phase * (SCL_TIMEOUT_US / PHASE_US)) {
            return BMP280_GPIO_SCL_TIMEOUT;
        }
    }
    delay_cycles(phase);
    return BMP280_GPIO_OK;
}

static bmp280_gpio_result_t start_condition(uint32_t phase)
{
    drive(SDA, GPIO_PIN_SET, phase);
    bmp280_gpio_result_t result = raise_scl(phase);
    if (result != BMP280_GPIO_OK) {
        return result;
    }
    if (HAL_GPIO_ReadPin(GPIOB, SDA) == GPIO_PIN_RESET) {
        return BMP280_GPIO_SDA_LOW;
    }
    drive(SDA, GPIO_PIN_RESET, phase);
    drive(SCL, GPIO_PIN_RESET, phase);
    return BMP280_GPIO_OK;
}

static bmp280_gpio_result_t stop_condition(uint32_t phase)
{
    drive(SCL, GPIO_PIN_RESET, phase);
    drive(SDA, GPIO_PIN_RESET, phase);
    bmp280_gpio_result_t result = raise_scl(phase);
    drive(SDA, GPIO_PIN_SET, phase);
    if (result == BMP280_GPIO_OK && HAL_GPIO_ReadPin(GPIOB, SDA) == GPIO_PIN_RESET) {
        return BMP280_GPIO_SDA_LOW;
    }
    return result;
}

static bmp280_gpio_result_t clear_bus(uint32_t phase)
{
    /* SDA stays released while SCL clocks out a possible unfinished byte. */
    for (unsigned pulse = 0U; pulse < 9U; ++pulse) {
        drive(SCL, GPIO_PIN_RESET, phase);
        bmp280_gpio_result_t result = raise_scl(phase);
        if (result != BMP280_GPIO_OK) {
            return result;
        }
        if (HAL_GPIO_ReadPin(GPIOB, SDA) == GPIO_PIN_SET) {
            return stop_condition(phase);
        }
    }
    return BMP280_GPIO_SDA_LOW;
}

static bmp280_gpio_result_t clock_bit(GPIO_PinState output, GPIO_PinState *input, uint32_t phase)
{
    drive(SDA, output, phase);
    bmp280_gpio_result_t result = raise_scl(phase);
    if (result == BMP280_GPIO_OK && input != NULL) {
        *input = HAL_GPIO_ReadPin(GPIOB, SDA);
    }
    drive(SCL, GPIO_PIN_RESET, phase);
    return result;
}

static bmp280_gpio_result_t write_byte(uint8_t byte, bmp280_gpio_result_t nack, uint32_t phase)
{
    for (unsigned bit = 0U; bit < 8U; ++bit) {
        GPIO_PinState level = (byte & 0x80U) != 0U ? GPIO_PIN_SET : GPIO_PIN_RESET;
        bmp280_gpio_result_t result = clock_bit(level, NULL, phase);
        if (result != BMP280_GPIO_OK) {
            return result;
        }
        byte <<= 1;
    }
    GPIO_PinState ack;
    bmp280_gpio_result_t result = clock_bit(GPIO_PIN_SET, &ack, phase);
    if (result == BMP280_GPIO_OK && ack == GPIO_PIN_SET) {
        return nack;
    }
    return result;
}

static bmp280_gpio_result_t read_byte(uint8_t *byte, bool last, uint32_t phase)
{
    uint8_t value = 0U;
    for (unsigned bit = 0U; bit < 8U; ++bit) {
        GPIO_PinState level;
        bmp280_gpio_result_t result = clock_bit(GPIO_PIN_SET, &level, phase);
        if (result != BMP280_GPIO_OK) {
            return result;
        }
        value = (uint8_t)((value << 1) | (level == GPIO_PIN_SET ? 1U : 0U));
    }
    *byte = value;
    return clock_bit(last ? GPIO_PIN_SET : GPIO_PIN_RESET, NULL, phase);
}

static bmp280_gpio_result_t transfer(uint8_t address, uint8_t reg, uint8_t *data,
                                    uint16_t size, bool read, uint32_t phase, bool recover_bus)
{
    bmp280_gpio_result_t result = start_condition(phase);
    if (recover_bus && result == BMP280_GPIO_SDA_LOW) {
        result = clear_bus(phase);
        if (result == BMP280_GPIO_OK) {
            result = start_condition(phase);
        }
    }
    if (result != BMP280_GPIO_OK) {
        return result;
    }
    result = write_byte((uint8_t)(address << 1), BMP280_GPIO_ADDRESS_NACK, phase);
    if (result == BMP280_GPIO_OK) {
        result = write_byte(reg, BMP280_GPIO_DATA_NACK, phase);
    }
    if (result == BMP280_GPIO_OK && read) {
        result = start_condition(phase);
        if (result == BMP280_GPIO_OK) {
            result = write_byte((uint8_t)((address << 1) | 1U), BMP280_GPIO_ADDRESS_NACK, phase);
        }
        for (uint16_t i = 0U; i < size && result == BMP280_GPIO_OK; ++i) {
            result = read_byte(&data[i], i + 1U == size, phase);
        }
    } else if (result == BMP280_GPIO_OK) {
        result = write_byte(data[0], BMP280_GPIO_DATA_NACK, phase);
    }
    bmp280_gpio_result_t stop = stop_condition(phase);
    return stop == BMP280_GPIO_OK ? result : stop;
}

bmp280_gpio_result_t bmp280_gpio_transfer(I2C_HandleTypeDef *bus, uint8_t address,
                                         uint8_t reg, uint8_t *data, uint16_t size,
                                         bool read, bool keep_gpio)
{
    if (bus == NULL || data == NULL || bus->Instance != I2C1 ||
        HAL_I2C_GetState(bus) != HAL_I2C_STATE_READY ||
        (address != 0x76U && address != 0x77U) || size == 0U || size > 24U ||
        (!read && size != 1U)) {
        return BMP280_GPIO_UNAVAILABLE;
    }

    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    uint32_t start = DWT->CYCCNT;
    __NOP();
    __NOP();
    if (DWT->CYCCNT == start || SystemCoreClock < 1000000U) {
        return BMP280_GPIO_UNAVAILABLE;
    }
    uint32_t phase = (SystemCoreClock + 999999U) / 1000000U * PHASE_US;

    GPIO_InitTypeDef pins = {
        .Pin = SCL | SDA,
        .Mode = GPIO_MODE_OUTPUT_OD,
        .Pull = GPIO_NOPULL,
        .Speed = GPIO_SPEED_FREQ_VERY_HIGH,
        .Alternate = GPIO_AF4_I2C1
    };
    /* Preload high so switching to open-drain GPIO only releases the bus. */
    HAL_GPIO_WritePin(GPIOB, SCL | SDA, GPIO_PIN_SET);
    __HAL_I2C_DISABLE(bus);
    HAL_GPIO_Init(GPIOB, &pins);
    bmp280_gpio_result_t result = transfer(address, reg, data, size, read, phase, keep_gpio);
    HAL_GPIO_WritePin(GPIOB, SCL | SDA, GPIO_PIN_SET);
    if (!keep_gpio) {
        pins.Mode = GPIO_MODE_AF_OD;
        HAL_GPIO_Init(GPIOB, &pins);
        __HAL_I2C_ENABLE(bus);
    }
    return result;
}
