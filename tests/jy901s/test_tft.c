#include "tft_app.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
void test_oled_step(void);

void test_tft_set_tick(uint32_t);
void test_tft_feed_angles(void);
void test_tft_complete_tx(void);

static bool cs_high = true;
static bool dc_high;
static bool light;
static bool fail_init;
static bool fail_transfer;
static uint8_t current_command;
static uint16_t current_y;
static uint16_t gram[TFT_HEIGHT][TFT_WIDTH];
static unsigned transfers;
static unsigned row_writes;
static unsigned initializations;
static uint32_t last_row_tick;
static bool enforce_one_row;
static unsigned rows_this_tick;

void test_tft_clock(unsigned event)
{
    assert(event >= 1U && event <= 5U);
}

void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pins, GPIO_PinState value)
{
    assert(port == GPIOB || port == GPIOD);
    if (port == GPIOD) {
        if ((pins & GPIO_PIN_11) != 0U) { cs_high = value == GPIO_PIN_SET; }
        if ((pins & GPIO_PIN_12) != 0U) { dc_high = value == GPIO_PIN_SET; }
        if ((pins & GPIO_PIN_13) != 0U) { light = value == GPIO_PIN_SET; }
    }
}

void HAL_GPIO_Init(GPIO_TypeDef *port, const GPIO_InitTypeDef *config)
{
    assert(config != NULL);
    if (port == GPIOB && config->Mode == GPIO_MODE_AF_PP) {
        assert(config->Pin == (GPIO_PIN_3 | GPIO_PIN_5));
        assert(config->Alternate == GPIO_AF6_SPI3);
    } else {
        assert(config->Mode == GPIO_MODE_OUTPUT_PP);
    }
}

HAL_StatusTypeDef HAL_SPI_Init(SPI_HandleTypeDef *spi)
{
    ++initializations;
    assert(spi->Instance == SPI3 && spi->Init.Direction == SPI_DIRECTION_1LINE);
    assert(spi->Init.CLKPolarity == SPI_POLARITY_LOW && spi->Init.CLKPhase == SPI_PHASE_1EDGE);
    assert(spi->Init.BaudRatePrescaler == SPI_BAUDRATEPRESCALER_8);
    return fail_init ? HAL_ERROR : HAL_OK;
}

HAL_StatusTypeDef HAL_SPI_Transmit(SPI_HandleTypeDef *spi, const uint8_t *data,
                                  uint16_t size, uint32_t timeout)
{
    assert(spi->Instance == SPI3 && data != NULL && size != 0U);
    assert(size <= 256U && timeout == 2U && !cs_high);
    assert(__get_PRIMASK() == 0U);
    ++transfers;
    if (fail_transfer) {
        fail_transfer = false;
        return HAL_TIMEOUT;
    }
    if (!dc_high) {
        assert(size == 1U);
        current_command = data[0];
    } else if (current_command == 0x2AU) {
        const uint8_t expected[] = {0U, 2U, 0U, 129U};
        assert(size == sizeof(expected) && memcmp(data, expected, size) == 0);
    } else if (current_command == 0x2BU) {
        assert(size == 4U && data[0] == 0U && data[2] == 0U && data[1] == data[3]);
        assert(data[1] >= 3U && data[1] <= 130U);
        current_y = (uint16_t)(data[1] - 3U);
    } else if (current_command == 0x2CU) {
        assert(size == TFT_WIDTH * 2U);
        if (last_row_tick != HAL_GetTick()) { rows_this_tick = 0U; }
        if (enforce_one_row) { assert(++rows_this_tick <= 4U); }
        last_row_tick = HAL_GetTick();
        ++row_writes;
        for (size_t x = 0U; x < TFT_WIDTH; ++x) {
            gram[current_y][x] = (uint16_t)((uint16_t)data[x * 2U] << 8U) | data[x * 2U + 1U];
        }
    }
    return HAL_OK;
}

static void run_tasks(uint32_t start, unsigned duration, bool feed_sensor)
{
    for (unsigned i = 1U; i <= duration; ++i) {
        test_tft_set_tick(start + i);
        test_tft_complete_tx();
        test_oled_step();
        if (feed_sensor && i % 20U == 0U) { test_tft_feed_angles(); }
        scheduler_run();
    }
}

static uint32_t image_hash(void)
{
    uint32_t hash = 2166136261U;
    for (size_t y = 0U; y < TFT_HEIGHT; ++y) {
        for (size_t x = 0U; x < TFT_WIDTH; ++x) { hash = (hash ^ gram[y][x]) * 16777619U; }
    }
    return hash;
}

static void dump_tft(unsigned index)
{
    const char *dir = getenv("F407_PREVIEW_DIR");
    if (dir == NULL) { return; }
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/tft-%u.ppm", dir, index);
    assert(n > 0 && (size_t)n < sizeof(path));
    FILE *out = fopen(path, "wb");
    assert(out != NULL);
    fprintf(out, "P6\n128 128\n255\n");
    for (size_t y = 0U; y < TFT_HEIGHT; ++y) {
        for (size_t x = 0U; x < TFT_WIDTH; ++x) {
            uint16_t c = gram[y][x];
            fputc(((c >> 11U) & 31U) * 255U / 31U, out);
            fputc(((c >> 5U) & 63U) * 255U / 63U, out);
            fputc((c & 31U) * 255U / 31U, out);
        }
    }
    assert(fclose(out) == 0);
}

void check_tft(void)
{
    jy901s_app_stats_t baseline;
    assert(jy901s_app_get_stats(&baseline) == JY901S_OK);
    uint32_t start = UINT32_MAX - 50U;
    test_tft_set_tick(start);
    tft_app_init();
    oled_app_init();
    assert(!light && tft_app_get_status() == HAL_BUSY);
    scheduler_init();
    enforce_one_row = true;
    run_tasks(start, 1800U, true);
    assert(light && row_writes >= 6U * TFT_HEIGHT && cs_high);
    assert(tft_app_get_status() == HAL_OK && tft_app_get_errors() == 0U);
    assert(tft_app_get_frames() >= 6U && oled_app_get_status() == HAL_OK);
    uint32_t hash = image_hash();
    dump_tft(0U);
    jy901s_angle_t angle;
    assert(jy901s_app_get_angle(&angle) == JY901S_OK);
    assert(angle.roll == 22.5f && angle.pitch == -45.0f && angle.yaw == 90.0f);
    jy901s_app_stats_t stats;
    assert(jy901s_app_get_stats(&stats) == JY901S_OK);
    /* 前面的 UART 用例故意制造过溢出，此处只检查刷屏期间没有新增溢出。 */
    assert(stats.rx_overflows == baseline.rx_overflows);

    unsigned before = transfers;
    uint16_t pixels[TFT_WIDTH] = {0};
    assert(tft_spi_write_row(128U, pixels, TFT_WIDTH) == HAL_ERROR);
    assert(tft_spi_write_row(0U, NULL, TFT_WIDTH) == HAL_ERROR);
    assert(tft_spi_write_row(0U, pixels, 127U) == HAL_ERROR);
    assert(tft_spi_text_row(0U, "x", 17U, TFT_WHITE, TFT_BLACK) == HAL_ERROR);
    assert(transfers == before);
    enforce_one_row = false;
    pixels[0] = 0xF800U;
    pixels[1] = 0x07E0U;
    pixels[127] = 0xFFFFU;
    assert(tft_spi_write_row(127U, pixels, TFT_WIDTH) == HAL_OK);
    assert(gram[127][0] == 0xF800U && gram[127][1] == 0x07E0U && gram[127][127] == 0xFFFFU);
    enforce_one_row = true;

    /* 动画持续变化，不依赖传感器有无新数据；OLED负责掉线提示。 */
    run_tasks(start + 1800U, 1500U, false);
    assert(jy901s_app_get_angle(&angle) == JY901S_STALE);
    assert(image_hash() != hash);
    dump_tft(1U);

    fail_transfer = true;
    run_tasks(start + 3300U, 200U, true);
    assert(!light && cs_high && tft_app_get_errors() == 1U);
    assert(tft_app_get_status() == HAL_TIMEOUT);
    unsigned init_before = initializations;
    run_tasks(start + 3500U, 700U, true);
    assert(initializations == init_before);
    run_tasks(start + 4200U, 1200U, true);
    assert(initializations == init_before + 1U && light);
    assert(tft_app_get_status() == HAL_OK && tft_app_get_errors() == 1U);

    fail_init = true;
    tft_app_init();
    assert(tft_app_get_status() == HAL_ERROR && tft_app_get_errors() == 1U);
    fail_init = false;
    run_tasks(start + 5400U, 1700U, true);
    assert(tft_app_get_status() == HAL_OK && light);
    puts("PASS ST7735: GPIO/SPI, RGB565, offsets, bounds, tick rollover, four scanlines/task, init/TX retry");
    puts("PASS integrated displays: UART angles continue, no RX overflow, OLED async + TFT animation, first-frame backlight");
}
