#include "aht20_bmp280.h"
#include <stdbool.h>

#define SENSOR_IO_TIMEOUT_MS 20U
#define SENSOR_POLL_MS 5U
#define SENSOR_POLL_LIMIT 5U
#define AHT20_ADDRESS (0x38U << 1)
#define AHT20_CALIBRATED 0x08U
#define AHT20_BUSY 0x80U
#define BMP280_ID_REG 0xD0U
#define BMP280_ID 0x58U
#define BMP280_RESET_REG 0xE0U
#define BMP280_RESET_CMD 0xB6U
#define BMP280_STATUS_REG 0xF3U
#define BMP280_CONTROL_REG 0xF4U
#define BMP280_CONFIG_REG 0xF5U
#define BMP280_TRIM_REG 0x88U
#define BMP280_PRESSURE_REG 0xF7U
#define BMP280_MEASURING 0x08U
#define BMP280_NVM_COPY 0x01U
#define BMP280_ADC_SKIPPED 0x80000U
#define BMP280_FORCED_X1_X4 0x2DU
#define BMP280_NORMAL_X1_X8 0x33U
#define BMP280_STANDBY_1000_MS 0xA0U

static aht20_bmp280_status_t aht20_read_ready(aht20_bmp280_t *sensor,
                                            uint8_t *frame, uint16_t size)
{
    for (unsigned attempt = 0U; attempt < SENSOR_POLL_LIMIT; ++attempt) {
        if (HAL_I2C_Master_Receive(sensor->bus, AHT20_ADDRESS, frame, size,
                                   SENSOR_IO_TIMEOUT_MS) != HAL_OK) {
            return AHT20_BMP280_AHT_IO;
        }
        if ((frame[0] & AHT20_BUSY) == 0U) {
            return AHT20_BMP280_OK;
        }
        sensor->wait_ms(SENSOR_POLL_MS);
    }
    return AHT20_BMP280_AHT_TIMEOUT;
}

static aht20_bmp280_status_t aht20_calibrate(aht20_bmp280_t *sensor)
{
    uint8_t state;
    aht20_bmp280_status_t status = aht20_read_ready(sensor, &state, 1U);
    if (status != AHT20_BMP280_OK || (state & AHT20_CALIBRATED) != 0U) {
        return status;
    }

    uint8_t command[] = {0xBEU, 0x08U, 0x00U};
    if (HAL_I2C_Master_Transmit(sensor->bus, AHT20_ADDRESS, command, sizeof(command),
                                SENSOR_IO_TIMEOUT_MS) != HAL_OK) {
        return AHT20_BMP280_AHT_IO;
    }
    sensor->wait_ms(10U);
    status = aht20_read_ready(sensor, &state, 1U);
    if (status != AHT20_BMP280_OK) {
        return status;
    }
    return (state & AHT20_CALIBRATED) != 0U ? AHT20_BMP280_OK : AHT20_BMP280_AHT_CALIBRATION;
}

static uint8_t aht20_crc(const uint8_t *data, unsigned size)
{
    uint8_t crc = 0xFFU;
    for (unsigned i = 0U; i < size; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0U; bit < 8U; ++bit) {
            crc = (uint8_t)(((unsigned)crc << 1) ^ ((crc & 0x80U) != 0U ? 0x31U : 0U));
        }
    }
    return crc;
}

static aht20_bmp280_status_t aht20_sample(aht20_bmp280_t *sensor, aht20_bmp280_sample_t *sample)
{
    uint8_t command[] = {0xACU, 0x33U, 0x00U};
    if (HAL_I2C_Master_Transmit(sensor->bus, AHT20_ADDRESS, command, sizeof(command),
                                SENSOR_IO_TIMEOUT_MS) != HAL_OK) {
        return AHT20_BMP280_AHT_IO;
    }
    sensor->wait_ms(80U);

    uint8_t frame[7];
    aht20_bmp280_status_t status = aht20_read_ready(sensor, frame, sizeof(frame));
    if (status != AHT20_BMP280_OK) {
        return status;
    }
    if (aht20_crc(frame, 6U) != frame[6]) {
        return AHT20_BMP280_AHT_CRC;
    }
    if ((frame[0] & AHT20_CALIBRATED) == 0U) {
        return AHT20_BMP280_AHT_CALIBRATION;
    }

    uint32_t raw_h = ((uint32_t)frame[1] << 12) | ((uint32_t)frame[2] << 4) | (frame[3] >> 4);
    uint32_t raw_t = ((uint32_t)(frame[3] & 0x0FU) << 16) | ((uint32_t)frame[4] << 8) | frame[5];
    sample->humidity_centi_pct = (uint32_t)(((uint64_t)raw_h * 10000U + (1U << 19)) >> 20);
    sample->temperature_centi_c = (int32_t)(((uint64_t)raw_t * 20000U + (1U << 19)) >> 20) - 5000;
    return AHT20_BMP280_OK;
}

static HAL_StatusTypeDef bmp280_io(aht20_bmp280_t *sensor, uint8_t reg,
                                  uint8_t *data, uint16_t size, bool read)
{
    HAL_StatusTypeDef status;
    uint32_t hal_error = 0U;
    const uint8_t address = (uint8_t)(sensor->bmp_address >> 1);
    if (sensor->bmp_uses_gpio) {
        sensor->bmp_gpio_result = bmp280_gpio_transfer(sensor->bus, address, reg, data, size,
                                                      read, sensor->bmp_gpio_only);
        status = sensor->bmp_gpio_result == BMP280_GPIO_OK ? HAL_OK : HAL_ERROR;
    } else {
        status = read ? HAL_I2C_Mem_Read(sensor->bus, sensor->bmp_address, reg,
                                        I2C_MEMADD_SIZE_8BIT, data, size, SENSOR_IO_TIMEOUT_MS)
                      : HAL_I2C_Mem_Write(sensor->bus, sensor->bmp_address, reg,
                                         I2C_MEMADD_SIZE_8BIT, data, size, SENSOR_IO_TIMEOUT_MS);
        if (status != HAL_OK) {
            hal_error = HAL_I2C_GetError(sensor->bus);
        }
    }
    sensor->bmp_last_io = (bmp280_io_result_t){
        .status = status,
        .hal_error = hal_error,
        .address = address,
        .reg = reg,
        .id = (status == HAL_OK && read && reg == BMP280_ID_REG) ? data[0] : 0U
    };
    return status;
}

static HAL_StatusTypeDef bmp280_read_reg(aht20_bmp280_t *sensor, uint8_t reg,
                                        uint8_t *data, uint16_t size)
{
    return bmp280_io(sensor, reg, data, size, true);
}

static HAL_StatusTypeDef bmp280_write_reg(aht20_bmp280_t *sensor, uint8_t reg, uint8_t value)
{
    return bmp280_io(sensor, reg, &value, 1U, false);
}

static aht20_bmp280_status_t bmp280_wait(aht20_bmp280_t *sensor, uint8_t mask)
{
    for (unsigned attempt = 0U; attempt < SENSOR_POLL_LIMIT; ++attempt) {
        uint8_t state;
        if (bmp280_read_reg(sensor, BMP280_STATUS_REG, &state, 1U) != HAL_OK) {
            return AHT20_BMP280_BMP_IO;
        }
        if ((state & mask) == 0U) {
            return AHT20_BMP280_OK;
        }
        sensor->wait_ms(SENSOR_POLL_MS);
    }
    return AHT20_BMP280_BMP_TIMEOUT;
}

static uint16_t read_le16(const uint8_t *bytes)
{
    return (uint16_t)((uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8));
}

static int16_t read_signed_le16(const uint8_t *bytes)
{
    int32_t value = read_le16(bytes);
    return (int16_t)(value >= 32768 ? value - 65536 : value);
}

static aht20_bmp280_status_t bmp280_probe(aht20_bmp280_t *sensor)
{
    bool acknowledged = false;
    bmp280_io_result_t wrong_id = {0};
    const uint8_t candidates[] = {0x77U, 0x76U};
    for (unsigned i = 0U; i < sizeof(candidates); ++i) {
        uint8_t id = 0U;
        sensor->bmp_address = (uint16_t)(candidates[i] << 1);
        HAL_StatusTypeDef result = bmp280_read_reg(sensor, BMP280_ID_REG, &id, 1U);
        if (sensor->bmp_uses_gpio) {
            sensor->bmp_gpio_probe[i] = sensor->bmp_gpio_result;
            sensor->bmp_gpio_id[i] = result == HAL_OK ? id : 0U;
        } else {
            sensor->bmp_probe[i] = sensor->bmp_last_io;
            sensor->bmp_address_probe[i] = result == HAL_OK ? HAL_OK :
                HAL_I2C_IsDeviceReady(sensor->bus, sensor->bmp_address, 1U, SENSOR_IO_TIMEOUT_MS);
        }
        if (result == HAL_OK) {
            if (id == BMP280_ID) {
                return AHT20_BMP280_OK;
            }
            acknowledged = true;
            wrong_id = sensor->bmp_last_io;
        }
    }
    if (acknowledged) {
        sensor->bmp_last_io = wrong_id;
        return AHT20_BMP280_BMP_ID;
    }
    return AHT20_BMP280_BMP_IO;
}

static aht20_bmp280_status_t bmp280_start_normal(aht20_bmp280_t *sensor)
{
    uint8_t control[2];
    if (bmp280_write_reg(sensor, BMP280_CONFIG_REG, BMP280_STANDBY_1000_MS) != HAL_OK ||
        bmp280_write_reg(sensor, BMP280_CONTROL_REG, BMP280_NORMAL_X1_X8) != HAL_OK ||
        bmp280_read_reg(sensor, BMP280_CONTROL_REG, control, sizeof(control)) != HAL_OK) {
        return AHT20_BMP280_BMP_IO;
    }
    if (control[0] != BMP280_NORMAL_X1_X8 || control[1] != BMP280_STANDBY_1000_MS) {
        return AHT20_BMP280_BMP_DATA;
    }
    sensor->wait_ms(50U);
    return AHT20_BMP280_OK;
}

static void bmp280_use_gpio(aht20_bmp280_t *sensor)
{
    sensor->bmp_uses_gpio = true;
    sensor->bmp_gpio_attempted = true;
    sensor->bmp_gpio_probe[0] = BMP280_GPIO_NOT_PROBED;
    sensor->bmp_gpio_probe[1] = BMP280_GPIO_NOT_PROBED;
}

static aht20_bmp280_status_t bmp280_init(aht20_bmp280_t *sensor)
{
    if (sensor->bmp_gpio_only) {
        bmp280_use_gpio(sensor);
    }
    aht20_bmp280_status_t status = bmp280_probe(sensor);
    if (status == AHT20_BMP280_BMP_IO && !sensor->bmp_uses_gpio) {
        bmp280_use_gpio(sensor);
        status = bmp280_probe(sensor);
    }
    if (status != AHT20_BMP280_OK) {
        return status;
    }
    if (sensor->bmp_uses_gpio) {
        if (bmp280_write_reg(sensor, BMP280_RESET_REG, BMP280_RESET_CMD) != HAL_OK) {
            return AHT20_BMP280_BMP_IO;
        }
        /* Allow the reset to take effect before polling im_update. */
        sensor->wait_ms(SENSOR_POLL_MS);
    }
    status = bmp280_wait(sensor, BMP280_NVM_COPY | BMP280_MEASURING);
    if (status != AHT20_BMP280_OK) {
        return status;
    }
    uint8_t trim[24];
    if (bmp280_read_reg(sensor, BMP280_TRIM_REG, trim, sizeof(trim)) != HAL_OK) {
        return AHT20_BMP280_BMP_IO;
    }
    sensor->trim = (bmp280_trim_t){
        .t1 = read_le16(trim), .t2 = read_signed_le16(trim + 2), .t3 = read_signed_le16(trim + 4),
        .p1 = read_le16(trim + 6), .p2 = read_signed_le16(trim + 8), .p3 = read_signed_le16(trim + 10),
        .p4 = read_signed_le16(trim + 12), .p5 = read_signed_le16(trim + 14),
        .p6 = read_signed_le16(trim + 16), .p7 = read_signed_le16(trim + 18),
        .p8 = read_signed_le16(trim + 20), .p9 = read_signed_le16(trim + 22)
    };
    if (sensor->trim.t1 == 0U || sensor->trim.t1 == UINT16_MAX ||
        sensor->trim.p1 == 0U || sensor->trim.p1 == UINT16_MAX) {
        return AHT20_BMP280_BMP_DATA;
    }
    return sensor->bmp_uses_gpio ? bmp280_start_normal(sensor) : AHT20_BMP280_OK;
}

static uint32_t read_be20(const uint8_t *bytes)
{
    return ((uint32_t)bytes[0] << 12) | ((uint32_t)bytes[1] << 4) | (bytes[2] >> 4);
}

static aht20_bmp280_status_t bmp280_compensate(const bmp280_trim_t *trim,
                                              uint32_t raw_t, uint32_t raw_p, uint32_t *pressure)
{
    /* Bosch 数据手册 8.1。气压补偿必须使用 BMP280 自身的温度转换结果。 */
    double delta = raw_t / 131072.0 - trim->t1 / 8192.0;
    int32_t t_fine = (int32_t)((raw_t / 16384.0 - trim->t1 / 1024.0) * trim->t2
                               + delta * delta * trim->t3);
    double t = t_fine / 2.0 - 64000.0;
    double offset = (t * t * trim->p6 / 32768.0 + 2.0 * t * trim->p5) / 4.0
                    + trim->p4 * 65536.0;
    double gain = (1.0 + (trim->p3 * t * t / 524288.0 + trim->p2 * t) / 17179869184.0)
                  * trim->p1;
    if (gain <= 0.0) {
        return AHT20_BMP280_BMP_DATA;
    }
    double p = (1048576.0 - raw_p - offset / 4096.0) * 6250.0 / gain;
    p += (trim->p9 * p * p / 2147483648.0 + p * trim->p8 / 32768.0 + trim->p7) / 16.0;
    if (!(p >= 30000.0 && p <= 110000.0)) {
        return AHT20_BMP280_BMP_DATA;
    }
    *pressure = (uint32_t)(p + 0.5);
    return AHT20_BMP280_OK;
}

static aht20_bmp280_status_t bmp280_sample(aht20_bmp280_t *sensor, uint32_t *pressure)
{
    if (!sensor->bmp_uses_gpio) {
        if (bmp280_write_reg(sensor, BMP280_CONTROL_REG, BMP280_FORCED_X1_X4) != HAL_OK) {
            return AHT20_BMP280_BMP_IO;
        }
        sensor->wait_ms(16U);
        aht20_bmp280_status_t status = bmp280_wait(sensor, BMP280_MEASURING | BMP280_NVM_COPY);
        if (status != AHT20_BMP280_OK) {
            return status;
        }
    }

    uint8_t frame[6];
    if (bmp280_read_reg(sensor, BMP280_PRESSURE_REG, frame, sizeof(frame)) != HAL_OK) {
        return AHT20_BMP280_BMP_IO;
    }
    uint32_t raw_p = read_be20(frame);
    uint32_t raw_t = read_be20(frame + 3);
    if (raw_p == BMP280_ADC_SKIPPED || raw_t == BMP280_ADC_SKIPPED) {
        return AHT20_BMP280_BMP_DATA;
    }
    return bmp280_compensate(&sensor->trim, raw_t, raw_p, pressure);
}

aht20_bmp280_status_t aht20_bmp280_init_pressure(aht20_bmp280_t *sensor,
                                                I2C_HandleTypeDef *bus, void (*wait_ms)(uint32_t))
{
    if (sensor == NULL || bus == NULL || wait_ms == NULL) {
        return AHT20_BMP280_INVALID_ARGUMENT;
    }
    *sensor = (aht20_bmp280_t){.bus = bus, .wait_ms = wait_ms, .bmp_gpio_only = true};
    const aht20_bmp280_status_t status = bmp280_init(sensor);
    if (status != AHT20_BMP280_OK) {
        sensor->bus = NULL;
    }
    return status;
}

aht20_bmp280_status_t aht20_bmp280_read_pressure(aht20_bmp280_t *sensor, uint32_t *pressure_pa)
{
    if (sensor == NULL || sensor->bus == NULL || pressure_pa == NULL) {
        return AHT20_BMP280_INVALID_ARGUMENT;
    }
    return bmp280_sample(sensor, pressure_pa);
}

aht20_bmp280_status_t aht20_bmp280_init(aht20_bmp280_t *sensor,
                                       I2C_HandleTypeDef *bus, void (*wait_ms)(uint32_t))
{
    if (sensor == NULL || bus == NULL || wait_ms == NULL) {
        return AHT20_BMP280_INVALID_ARGUMENT;
    }
    *sensor = (aht20_bmp280_t){.bus = bus, .wait_ms = wait_ms};
    aht20_bmp280_status_t status = aht20_calibrate(sensor);
    if (status == AHT20_BMP280_OK) {
        status = bmp280_init(sensor);
    }
    if (status != AHT20_BMP280_OK) {
        sensor->bus = NULL;
    }
    return status;
}

aht20_bmp280_status_t aht20_bmp280_read(aht20_bmp280_t *sensor, aht20_bmp280_sample_t *sample)
{
    if (sensor == NULL || sample == NULL || sensor->bus == NULL) {
        return AHT20_BMP280_INVALID_ARGUMENT;
    }
    aht20_bmp280_sample_t next;
    aht20_bmp280_status_t status = aht20_sample(sensor, &next);
    if (status == AHT20_BMP280_OK) {
        status = bmp280_sample(sensor, &next.pressure_pa);
    }
    if (status == AHT20_BMP280_OK) {
        *sample = next;
    }
    return status;
}

aht20_bmp280_status_t aht20_bmp280_read_aht20(I2C_HandleTypeDef *bus,
                                            void (*wait_ms)(uint32_t),
                                            aht20_bmp280_sample_t *sample)
{
    if (bus == NULL || wait_ms == NULL || sample == NULL) {
        return AHT20_BMP280_INVALID_ARGUMENT;
    }
    aht20_bmp280_t sensor = {.bus = bus, .wait_ms = wait_ms};
    aht20_bmp280_status_t status = aht20_calibrate(&sensor);
    if (status != AHT20_BMP280_OK) {
        return status;
    }
    return aht20_sample(&sensor, sample);
}
