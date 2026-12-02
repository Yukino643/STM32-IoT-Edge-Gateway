#include "aht20_bmp280.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static I2C_HandleTypeDef bus;
static uint32_t now_ms, aht_start, bmp_start;
static unsigned aht_reads;
static uint8_t calibrated, bmp_id = 0x58U;
static int bad_crc, aht_busy, bmp_busy, aht_absent;
static bool bmp_hal_absent, bmp_gpio_present, bmp_gpio_nvm_stuck, bmp_gpio_write_ignored;
static bool expect_gpio_only, bmp_gpio_sample_nack;
static uint8_t bmp_gpio_step;
static uint32_t bmp_gpio_reset_at;

static void wait_ms(uint32_t ms)
{
    now_ms += ms;
}

uint32_t HAL_I2C_GetError(I2C_HandleTypeDef *handle)
{
    assert(handle == &bus);
    return HAL_I2C_ERROR_AF;
}

HAL_StatusTypeDef HAL_I2C_IsDeviceReady(I2C_HandleTypeDef *handle, uint16_t address,
                                       uint32_t trials, uint32_t timeout)
{
    assert(handle == &bus && (address == 0xEEU || (bmp_hal_absent && address == 0xECU)) &&
           trials == 1U && timeout == 20U);
    return HAL_ERROR;
}

HAL_StatusTypeDef HAL_I2C_Master_Receive(I2C_HandleTypeDef *handle, uint16_t address,
                                       uint8_t *data, uint16_t size, uint32_t timeout)
{
    assert(handle == &bus && address == 0x70U && timeout == 20U);
    if (aht_absent) {
        return HAL_ERROR;
    }
    if (size == 1U) {
        data[0] = calibrated;
    } else {
        /* 50 %RH, -25 C, and the CRC-8 of the first six bytes. */
        const uint8_t frame[] = {0x08U, 0x80U, 0, 0x02U, 0, 0, 143U};
        assert(size == sizeof(frame) && now_ms - aht_start >= 80U);
        ++aht_reads;
        memcpy(data, frame, sizeof(frame));
        if (aht_busy) {
            data[0] |= 0x80U;
        }
        if (bad_crc) {
            data[6] ^= 1U;
        }
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_I2C_Master_Transmit(I2C_HandleTypeDef *handle, uint16_t address,
                                        uint8_t *data, uint16_t size, uint32_t timeout)
{
    assert(handle == &bus && address == 0x70U && size == 3U && timeout == 20U);
    assert(data[2] == 0U);
    if (data[0] == 0xBEU) {
        assert(data[1] == 0x08U);
        calibrated = 0x08U;
    } else {
        assert(data[0] == 0xACU && data[1] == 0x33U);
        aht_start = now_ms;
    }
    return HAL_OK;
}

static HAL_StatusTypeDef read_bmp_register(uint16_t reg, uint8_t *data, uint16_t size)
{
    if (reg == 0xD0U) {
        assert(size == 1U);
        data[0] = bmp_id;
    } else if (reg == 0xF3U) {
        assert(size == 1U);
        data[0] = bmp_busy ? 0x08U : 0U;
    } else if (reg == 0x88U) {
        const uint16_t trim[] = {27504, 26435, (uint16_t)-1000, 36477, (uint16_t)-10685,
                                 3024, 2855, 140, (uint16_t)-7, 15500, (uint16_t)-14600, 6000};
        assert(size == 24U);
        for (unsigned i = 0U; i < 12U; ++i) {
            data[i * 2U] = (uint8_t)trim[i];
            data[i * 2U + 1U] = (uint8_t)(trim[i] >> 8);
        }
    } else {
        /* ADC values 415148 and 519888 with the trim above. */
        const uint8_t frame[] = {0x65U, 0x5AU, 0xC0U, 0x7EU, 0xEDU, 0x00U};
        assert(reg == 0xF7U && size == sizeof(frame) && now_ms - bmp_start >= 16U);
        memcpy(data, frame, sizeof(frame));
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_I2C_Mem_Read(I2C_HandleTypeDef *handle, uint16_t address,
                                  uint16_t reg, uint16_t reg_size, uint8_t *data,
                                  uint16_t size, uint32_t timeout)
{
    assert(handle == &bus && reg_size == I2C_MEMADD_SIZE_8BIT && timeout == 20U);
    if (address == 0xEEU || bmp_hal_absent) {
        assert(reg == 0xD0U);
        return HAL_ERROR;
    }
    assert(address == 0xECU);
    return read_bmp_register(reg, data, size);
}

bmp280_gpio_result_t bmp280_gpio_transfer(I2C_HandleTypeDef *handle, uint8_t address,
                                        uint8_t reg, uint8_t *data, uint16_t size,
                                        bool read, bool keep_gpio)
{
    assert(handle == &bus && keep_gpio == expect_gpio_only && (address == 0x76U || address == 0x77U));
    assert(keep_gpio || bmp_hal_absent);
    if (!bmp_gpio_present || address == 0x76U) {
        assert(read && reg == 0xD0U && size == 1U);
        return BMP280_GPIO_ADDRESS_NACK;
    }
    if (!read) {
        assert(size == 1U);
        if (reg == 0xE0U) {
            assert(bmp_gpio_step == 0U && data[0] == 0xB6U);
            bmp_gpio_reset_at = now_ms;
            bmp_gpio_step = 1U;
        } else if (reg == 0xF5U) {
            assert(bmp_gpio_step == 3U && data[0] == 0xA0U);
            bmp_gpio_step = 4U;
        } else {
            assert(bmp_gpio_step == 4U && reg == 0xF4U && data[0] == 0x33U);
            bmp_start = now_ms;
            bmp_gpio_step = 5U;
        }
    } else if (reg == 0xF3U) {
        assert(bmp_gpio_step == 1U && size == 1U && now_ms - bmp_gpio_reset_at >= 5U);
        data[0] = bmp_gpio_nvm_stuck ? 1U : 0U;
        if (data[0] == 0U) {
            bmp_gpio_step = 2U;
        }
    } else if (reg == 0xF4U) {
        assert(bmp_gpio_step == 5U && size == 2U);
        data[0] = 0x33U;
        data[1] = bmp_gpio_write_ignored ? 0U : 0xA0U;
        bmp_gpio_step = 6U;
    } else {
        if (reg == 0x88U) {
            assert(bmp_gpio_step == 2U);
            bmp_gpio_step = 3U;
        } else if (reg == 0xF7U) {
            assert(bmp_gpio_step == 6U && now_ms - bmp_start >= 50U);
            if (bmp_gpio_sample_nack) {
                return BMP280_GPIO_ADDRESS_NACK;
            }
        } else {
            assert(reg == 0xD0U && bmp_gpio_step == 0U);
        }
        assert(read_bmp_register(reg, data, size) == HAL_OK);
    }
    return BMP280_GPIO_OK;
}

HAL_StatusTypeDef HAL_I2C_Mem_Write(I2C_HandleTypeDef *handle, uint16_t address,
                                   uint16_t reg, uint16_t reg_size, uint8_t *data,
                                   uint16_t size, uint32_t timeout)
{
    assert(handle == &bus && address == 0xECU && reg == 0xF4U && reg_size == I2C_MEMADD_SIZE_8BIT);
    assert(size == 1U && timeout == 20U && data[0] == 0x2DU);
    bmp_start = now_ms;
    return HAL_OK;
}

int main(void)
{
    aht20_bmp280_t sensor = {0};
    aht20_bmp280_sample_t sample = {0};
    assert(aht20_bmp280_read(&sensor, &sample) == AHT20_BMP280_INVALID_ARGUMENT);
    assert(aht20_bmp280_init(&sensor, &bus, wait_ms) == AHT20_BMP280_OK);
    assert(sensor.bmp_probe[0].address == 0x77U);
    assert(sensor.bmp_probe[0].status == HAL_ERROR && sensor.bmp_probe[0].hal_error == HAL_I2C_ERROR_AF);
    assert(sensor.bmp_address_probe[0] == HAL_ERROR);
    assert(sensor.bmp_probe[1].address == 0x76U);
    assert(sensor.bmp_probe[1].status == HAL_OK && sensor.bmp_probe[1].id == 0x58U);
    assert(calibrated == 0x08U && now_ms >= 10U);
    assert(aht20_bmp280_read(&sensor, &sample) == AHT20_BMP280_OK);
    assert(sample.temperature_centi_c == -2500);
    assert(sample.humidity_centi_pct == 5000U);
    assert(sample.pressure_pa == 100653U);

    sample = (aht20_bmp280_sample_t){-23, 6381U, 87500U};
    bad_crc = 1;
    assert(aht20_bmp280_read(&sensor, &sample) == AHT20_BMP280_AHT_CRC);
    bad_crc = 0;
    aht_busy = 1;
    aht_reads = 0U;
    assert(aht20_bmp280_read(&sensor, &sample) == AHT20_BMP280_AHT_TIMEOUT);
    assert(aht_reads == 5U);
    aht_busy = 0;
    bmp_busy = 1;
    assert(aht20_bmp280_read(&sensor, &sample) == AHT20_BMP280_BMP_TIMEOUT);
    assert(sample.temperature_centi_c == -23 && sample.humidity_centi_pct == 6381U);
    assert(sample.pressure_pa == 87500U);
    bmp_busy = 0;
    bmp_id = 0x60U;
    assert(aht20_bmp280_init(&sensor, &bus, wait_ms) == AHT20_BMP280_BMP_ID);
    assert(sensor.bmp_last_io.address == 0x76U && sensor.bmp_last_io.reg == 0xD0U);
    assert(sensor.bmp_last_io.status == HAL_OK && sensor.bmp_last_io.id == 0x60U);
    assert(aht20_bmp280_read(&sensor, &sample) == AHT20_BMP280_INVALID_ARGUMENT);
    sample = (aht20_bmp280_sample_t){0, 0U, 99999U};
    assert(aht20_bmp280_read_aht20(&bus, wait_ms, &sample) == AHT20_BMP280_OK);
    assert(sample.temperature_centi_c == -2500 && sample.humidity_centi_pct == 5000U);
    assert(sample.pressure_pa == 99999U);

    bmp_hal_absent = true;
    bmp_id = 0x58U;
    assert(aht20_bmp280_init(&sensor, &bus, wait_ms) == AHT20_BMP280_BMP_IO);
    assert(sensor.bmp_gpio_attempted && sensor.bmp_gpio_probe[0] == BMP280_GPIO_ADDRESS_NACK);
    assert(sensor.bmp_gpio_probe[1] == BMP280_GPIO_ADDRESS_NACK);
    assert(aht20_bmp280_read_aht20(&bus, wait_ms, &sample) == AHT20_BMP280_OK);
    assert(sample.pressure_pa == 99999U);

    bmp_gpio_present = true;
    bmp_id = 0x60U;
    assert(aht20_bmp280_init(&sensor, &bus, wait_ms) == AHT20_BMP280_BMP_ID);
    assert(sensor.bmp_gpio_probe[0] == BMP280_GPIO_OK && sensor.bmp_gpio_id[0] == 0x60U);
    assert(sensor.bmp_last_io.address == 0x77U && sensor.bmp_last_io.id == 0x60U);

    bmp_id = 0x58U;
    bmp_gpio_nvm_stuck = true;
    assert(aht20_bmp280_init(&sensor, &bus, wait_ms) == AHT20_BMP280_BMP_TIMEOUT);
    assert(bmp_gpio_step == 1U && sensor.bmp_last_io.reg == 0xF3U);

    bmp_gpio_nvm_stuck = false;
    bmp_gpio_step = 0U;
    bmp_gpio_write_ignored = true;
    assert(aht20_bmp280_init(&sensor, &bus, wait_ms) == AHT20_BMP280_BMP_DATA);
    assert(sensor.bmp_last_io.reg == 0xF4U);

    bmp_gpio_step = 0U;
    bmp_gpio_write_ignored = false;
    assert(aht20_bmp280_init(&sensor, &bus, wait_ms) == AHT20_BMP280_OK);
    assert(sensor.bmp_uses_gpio && sensor.bmp_gpio_id[0] == 0x58U);
    assert(sensor.bmp_gpio_probe[1] == BMP280_GPIO_NOT_PROBED);
    assert(aht20_bmp280_read(&sensor, &sample) == AHT20_BMP280_OK);
    assert(sample.temperature_centi_c == -2500 && sample.humidity_centi_pct == 5000U);
    assert(sample.pressure_pa == 100653U);

    aht_absent = 1;
    assert(aht20_bmp280_init(&sensor, &bus, wait_ms) == AHT20_BMP280_AHT_IO);
    bmp_hal_absent = false;
    expect_gpio_only = true;
    bmp_gpio_step = 0U;
    uint32_t pressure_pa = 87500U;
    assert(aht20_bmp280_read_pressure(&sensor, &pressure_pa) == AHT20_BMP280_INVALID_ARGUMENT);
    assert(aht20_bmp280_init_pressure(&sensor, &bus, wait_ms) == AHT20_BMP280_OK);
    assert(sensor.bmp_uses_gpio && sensor.bmp_probe[0].address == 0U);
    bmp_gpio_sample_nack = true;
    assert(aht20_bmp280_read_pressure(&sensor, &pressure_pa) == AHT20_BMP280_BMP_IO);
    assert(pressure_pa == 87500U);
    bmp_gpio_sample_nack = false;
    bmp_gpio_step = 0U;
    assert(aht20_bmp280_init_pressure(&sensor, &bus, wait_ms) == AHT20_BMP280_OK);
    assert(aht20_bmp280_read_pressure(&sensor, &pressure_pa) == AHT20_BMP280_OK);
    assert(pressure_pa == 100653U);
    puts("Environment driver tests passed");
    return 0;
}
