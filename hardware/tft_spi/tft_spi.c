#include "tft_spi.h"
#include "font_ascii_16x8.h"

#define TFT_CS GPIO_PIN_11
#define TFT_DC GPIO_PIN_12
#define TFT_BL GPIO_PIN_13
#define TFT_RES GPIO_PIN_4
#define TFT_SPI_TIMEOUT_MS 10U

typedef enum {
    TFT_OFF, TFT_RESET_LOW, TFT_RESET_HIGH, TFT_SLEEP_OUT,
    TFT_COMMANDS, TFT_READY, TFT_FAILED
} tft_state_t;

typedef struct {
    uint8_t command;
    uint8_t size;
    uint8_t data[16];
} tft_command_t;

/* 保留参考 lcd.c 的 ST7735S 电源、帧率、Gamma、RGB565 及方向参数。
 * 方向 1：MADCTL=0xC8，实际窗口列偏移 +2、行偏移 +3。
 */
static const tft_command_t init_commands[] = {
    {0xB1, 3, {0x05, 0x3C, 0x3C}},
    {0xB2, 3, {0x05, 0x3C, 0x3C}},
    {0xB3, 6, {0x05, 0x3C, 0x3C, 0x05, 0x3C, 0x3C}},
    {0xB4, 1, {0x03}},
    {0x3A, 1, {0x05}},
    {0xC0, 3, {0xA2, 0x02, 0x84}},
    {0xC1, 1, {0xC5}},
    {0xC2, 2, {0x0D, 0x00}},
    {0xC3, 2, {0x8D, 0x2A}},
    {0xC4, 2, {0x8D, 0xEE}},
    {0xC5, 1, {0x0A}},
    {0x36, 1, {0xC8}},
    {0xE0, 16, {0x12, 0x1C, 0x10, 0x18, 0x33, 0x2C, 0x25, 0x28,
                0x28, 0x27, 0x2F, 0x3C, 0x00, 0x03, 0x03, 0x10}},
    {0xE1, 16, {0x12, 0x1C, 0x10, 0x18, 0x2D, 0x28, 0x23, 0x28,
                0x28, 0x26, 0x2F, 0x3B, 0x00, 0x03, 0x03, 0x10}},
    {0x20, 0, {0}},
    {0x13, 0, {0}},
    {0x29, 0, {0}}
};

static SPI_HandleTypeDef screen_spi;
static tft_state_t state;
static HAL_StatusTypeDef failure;
static uint32_t state_since;
static size_t command_index;
/* 只在主循环使用；保存大端 RGB565 字节，避免占用 1 KB 主栈。 */
static uint8_t row_bytes[TFT_WIDTH * 2U];
/* 16 行全宽转换区共 4096 字节；静态分配，减少窗口命令次数并避免占用主栈。 */
static uint8_t area_bytes[TFT_WIDTH * TFT_AREA_MAX_ROWS * 2U];

static HAL_StatusTypeDef fail(HAL_StatusTypeDef status)
{
    HAL_GPIO_WritePin(GPIOD, TFT_CS, GPIO_PIN_SET);
    HAL_GPIO_WritePin(GPIOD, TFT_BL, GPIO_PIN_RESET);
    state = TFT_FAILED;
    failure = status;
    return status;
}

static HAL_StatusTypeDef command(uint8_t value, const uint8_t *data, uint16_t size)
{
    HAL_GPIO_WritePin(GPIOD, TFT_CS, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOD, TFT_DC, GPIO_PIN_RESET);
    HAL_StatusTypeDef status = HAL_SPI_Transmit(&screen_spi, &value, 1U, TFT_SPI_TIMEOUT_MS);
    if (status == HAL_OK && size != 0U) {
        HAL_GPIO_WritePin(GPIOD, TFT_DC, GPIO_PIN_SET);
        status = HAL_SPI_Transmit(&screen_spi, data, size, TFT_SPI_TIMEOUT_MS);
    }
    HAL_GPIO_WritePin(GPIOD, TFT_CS, GPIO_PIN_SET);
    return status == HAL_OK ? HAL_OK : fail(status);
}

HAL_StatusTypeDef tft_spi_init(void)
{
    /* SPI3 由本驱动独占；不新增 Core/spi.c 或 HAL 回调文件。 */
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_SPI3_CLK_ENABLE();
    __HAL_RCC_SPI3_FORCE_RESET();
    __HAL_RCC_SPI3_RELEASE_RESET();

    HAL_GPIO_WritePin(GPIOD, TFT_CS | TFT_DC, GPIO_PIN_SET);
    HAL_GPIO_WritePin(GPIOD, TFT_BL, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOB, TFT_RES, GPIO_PIN_RESET);
    GPIO_InitTypeDef gpio = {0};
    gpio.Pin = TFT_CS | TFT_DC | TFT_BL;
    gpio.Mode = GPIO_MODE_OUTPUT_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOD, &gpio);
    gpio.Pin = TFT_RES;
    HAL_GPIO_Init(GPIOB, &gpio);
    gpio.Pin = GPIO_PIN_3 | GPIO_PIN_5;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Alternate = GPIO_AF6_SPI3;
    HAL_GPIO_Init(GPIOB, &gpio);

    memset(&screen_spi, 0, sizeof(screen_spi));
    screen_spi.Instance = SPI3;
    screen_spi.Init.Mode = SPI_MODE_MASTER;
    screen_spi.Init.Direction = SPI_DIRECTION_1LINE;
    screen_spi.Init.DataSize = SPI_DATASIZE_8BIT;
    screen_spi.Init.CLKPolarity = SPI_POLARITY_LOW;
    screen_spi.Init.CLKPhase = SPI_PHASE_1EDGE;
    screen_spi.Init.NSS = SPI_NSS_SOFT;
    /* APB1=42 MHz，4 分频为 10.5 MHz；只输出 MOSI，不使用 MISO。 */
    screen_spi.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_4;
    screen_spi.Init.FirstBit = SPI_FIRSTBIT_MSB;
    screen_spi.Init.TIMode = SPI_TIMODE_DISABLE;
    screen_spi.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
    screen_spi.Init.CRCPolynomial = 7U;
    HAL_StatusTypeDef status = HAL_SPI_Init(&screen_spi);
    if (status != HAL_OK) {
        return fail(status);
    }
    state_since = HAL_GetTick();
    command_index = 0U;
    failure = HAL_OK;
    state = TFT_RESET_LOW;
    return HAL_OK;
}

HAL_StatusTypeDef tft_spi_poll(void)
{
    uint32_t now = HAL_GetTick();
    switch (state) {
    case TFT_RESET_LOW:
        if ((uint32_t)(now - state_since) >= 100U) {
            HAL_GPIO_WritePin(GPIOB, TFT_RES, GPIO_PIN_SET);
            state_since = now;
            state = TFT_RESET_HIGH;
        }
        return HAL_BUSY;
    case TFT_RESET_HIGH:
        /* 合并参考工程复位后 100 ms 与背光等待 100 ms，背光延后到首帧。 */
        if ((uint32_t)(now - state_since) >= 200U) {
            HAL_StatusTypeDef status = command(0x11U, NULL, 0U);
            if (status != HAL_OK) {
                return status;
            }
            state_since = now;
            state = TFT_SLEEP_OUT;
        }
        return HAL_BUSY;
    case TFT_SLEEP_OUT:
        if ((uint32_t)(now - state_since) >= 120U) {
            state = TFT_COMMANDS;
        }
        return HAL_BUSY;
    case TFT_COMMANDS: {
        const tft_command_t *entry = &init_commands[command_index];
        HAL_StatusTypeDef status = command(entry->command, entry->data, entry->size);
        if (status != HAL_OK) {
            return status;
        }
        if (++command_index == sizeof(init_commands) / sizeof(init_commands[0])) {
            state = TFT_READY;
            return HAL_OK;
        }
        return HAL_BUSY;
    }
    case TFT_READY:
        return HAL_OK;
    case TFT_FAILED:
        return failure;
    default:
        return HAL_ERROR;
    }
}

static HAL_StatusTypeDef write_row(uint16_t y)
{
    if (state != TFT_READY) {
        return HAL_ERROR;
    }
    const uint8_t columns[] = {0x00U, 0x02U, 0x00U, 0x81U};
    uint16_t row = (uint16_t)(y + 3U);
    uint8_t rows[] = {(uint8_t)(row >> 8U), (uint8_t)row,
                      (uint8_t)(row >> 8U), (uint8_t)row};
    HAL_StatusTypeDef status = command(0x2AU, columns, sizeof(columns));
    if (status == HAL_OK) {
        status = command(0x2BU, rows, sizeof(rows));
    }
    if (status == HAL_OK) {
        status = command(0x2CU, row_bytes, sizeof(row_bytes));
    }
    return status;
}

HAL_StatusTypeDef tft_spi_write_row(uint16_t y, const uint16_t *pixels, size_t count)
{
    if (y >= TFT_HEIGHT || pixels == NULL || count != TFT_WIDTH) {
        return HAL_ERROR;
    }
    for (size_t x = 0U; x < TFT_WIDTH; ++x) {
        row_bytes[x * 2U] = (uint8_t)(pixels[x] >> 8U);
        row_bytes[x * 2U + 1U] = (uint8_t)pixels[x];
    }
    return write_row(y);
}

HAL_StatusTypeDef tft_spi_write_area_rows(uint16_t x1, uint16_t y,
                                          uint16_t x2, const uint16_t *pixels,
                                          size_t width, size_t rows)
{
    if (state != TFT_READY || pixels == NULL || x1 > x2 ||
        x2 >= TFT_WIDTH || y >= TFT_HEIGHT || rows == 0U ||
        rows > TFT_AREA_MAX_ROWS || rows > (TFT_HEIGHT - y) ||
        width != (size_t)(x2 - x1 + 1U)) {
        return HAL_ERROR;
    }

    size_t pixel_count = width * rows;
    for (size_t i = 0U; i < pixel_count; ++i) {
        area_bytes[i * 2U] = (uint8_t)(pixels[i] >> 8U);
        area_bytes[i * 2U + 1U] = (uint8_t)pixels[i];
    }

    uint16_t column_start = (uint16_t)(x1 + 2U);
    uint16_t column_end = (uint16_t)(x2 + 2U);
    uint16_t row_start = (uint16_t)(y + 3U);
    uint16_t row_end = (uint16_t)(y + rows - 1U + 3U);
    uint8_t columns[] = {
        (uint8_t)(column_start >> 8U), (uint8_t)column_start,
        (uint8_t)(column_end >> 8U), (uint8_t)column_end
    };
    uint8_t row_range[] = {
        (uint8_t)(row_start >> 8U), (uint8_t)row_start,
        (uint8_t)(row_end >> 8U), (uint8_t)row_end
    };

    HAL_StatusTypeDef status = command(0x2AU, columns, sizeof(columns));
    if (status == HAL_OK) {
        status = command(0x2BU, row_range, sizeof(row_range));
    }
    if (status == HAL_OK) {
        status = command(0x2CU, area_bytes, (uint16_t)(pixel_count * 2U));
    }
    return status;
}

HAL_StatusTypeDef tft_spi_text_row(uint16_t y, const char *text, size_t length,
                                  uint16_t foreground, uint16_t background)
{
    if (y >= TFT_HEIGHT || text == NULL || length > TFT_TEXT_COLUMNS) {
        return HAL_ERROR;
    }
    for (size_t x = 0U; x < TFT_WIDTH; ++x) {
        size_t column = x / 8U;
        uint8_t c = column < length ? (uint8_t)text[column] : (uint8_t)' ';
        if (c < 32U || c > 126U) {
            c = (uint8_t)'?';
        }
        uint8_t bits = ascii_1608[c - 32U][y % TFT_FONT_HEIGHT];
        uint16_t color = (bits & (uint8_t)(1U << (x % 8U))) != 0U
            ? foreground : background;
        row_bytes[x * 2U] = (uint8_t)(color >> 8U);
        row_bytes[x * 2U + 1U] = (uint8_t)color;
    }
    return write_row(y);
}

HAL_StatusTypeDef tft_spi_backlight(bool enabled)
{
    if (enabled && state != TFT_READY) {
        return HAL_ERROR;
    }
    HAL_GPIO_WritePin(GPIOD, TFT_BL, enabled ? GPIO_PIN_SET : GPIO_PIN_RESET);
    return HAL_OK;
}

