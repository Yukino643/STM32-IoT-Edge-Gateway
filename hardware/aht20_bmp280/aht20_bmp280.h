#ifndef AHT20_BMP280_H
#define AHT20_BMP280_H

#include "bmp280_gpio.h"

typedef enum {
    AHT20_BMP280_OK = 0,
    AHT20_BMP280_INVALID_ARGUMENT,
    AHT20_BMP280_AHT_IO,
    AHT20_BMP280_AHT_TIMEOUT,
    AHT20_BMP280_AHT_CALIBRATION,
    AHT20_BMP280_AHT_CRC,
    AHT20_BMP280_BMP_IO,
    AHT20_BMP280_BMP_TIMEOUT,
    AHT20_BMP280_BMP_ID,
    AHT20_BMP280_BMP_DATA
} aht20_bmp280_status_t;

typedef struct {
    int32_t temperature_centi_c;
    uint32_t humidity_centi_pct;
    uint32_t pressure_pa;
} aht20_bmp280_sample_t;

typedef struct {
    uint16_t t1, p1;
    int16_t t2, t3, p2, p3, p4, p5, p6, p7, p8, p9;
} bmp280_trim_t;

typedef struct {
    HAL_StatusTypeDef status;
    uint32_t hal_error;
    uint8_t address;
    uint8_t reg;
    uint8_t id;
} bmp280_io_result_t;

typedef struct {
    I2C_HandleTypeDef *bus;
    void (*wait_ms)(uint32_t ms);
    bmp280_trim_t trim;
    uint16_t bmp_address;
    bmp280_io_result_t bmp_last_io;
    bmp280_io_result_t bmp_probe[2];
    HAL_StatusTypeDef bmp_address_probe[2];
    bool bmp_uses_gpio;
    bool bmp_gpio_only;
    bool bmp_gpio_attempted;
    bmp280_gpio_result_t bmp_gpio_result;
    bmp280_gpio_result_t bmp_gpio_probe[2];
    uint8_t bmp_gpio_id[2];
} aht20_bmp280_t;

/* 由 I2C 总线的独占任务调用。上电至少 40 ms 后初始化，成功后才允许采样。 */
aht20_bmp280_status_t aht20_bmp280_init(aht20_bmp280_t *sensor,
                                       I2C_HandleTypeDef *bus, void (*wait_ms)(uint32_t));
/* 失败不写入 sample。调用者可在下一采样周期重新初始化。 */
aht20_bmp280_status_t aht20_bmp280_read(aht20_bmp280_t *sensor,
                                       aht20_bmp280_sample_t *sample);

/* 独占 I2C1 的气压任务使用 PB6/PB7 软件 I2C，并保留 GPIO 模式。 */
aht20_bmp280_status_t aht20_bmp280_init_pressure(aht20_bmp280_t *sensor,
                                                I2C_HandleTypeDef *bus, void (*wait_ms)(uint32_t));
aht20_bmp280_status_t aht20_bmp280_read_pressure(aht20_bmp280_t *sensor, uint32_t *pressure_pa);

/* 由总线独占任务调用，用于隔离 BMP280 故障。成功时只写入温度和湿度。 */
aht20_bmp280_status_t aht20_bmp280_read_aht20(I2C_HandleTypeDef *bus,
                                            void (*wait_ms)(uint32_t),
                                            aht20_bmp280_sample_t *sample);

#endif
