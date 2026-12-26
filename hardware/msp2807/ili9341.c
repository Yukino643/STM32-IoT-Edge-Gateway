#include "ili9341.h"
#include "main.h"
#include "FreeRTOS.h"
#include "semphr.h"

#define LCD_CS GPIO_PIN_11
#define LCD_DC GPIO_PIN_12
#define LCD_RESET GPIO_PIN_4
#define LCD_BL GPIO_PIN_13
#define LCD_SPI_TIMEOUT_MS 20U

typedef enum {
    LCD_OFF, LCD_RESET_LOW, LCD_RESET_HIGH, LCD_CONFIGURE,
    LCD_SLEEP_OUT, LCD_READY, LCD_FAILED
} lcd_state_t;

typedef struct {
    uint8_t command;
    uint8_t length;
    uint8_t data[15];
} lcd_command_t;

/* Power, gamma and RGB565 settings from the MSP2807 F407 demo. */
static const lcd_command_t init_commands[] = {
    {0xCF, 3, {0x00, 0xC9, 0x30}},
    {0xED, 4, {0x64, 0x03, 0x12, 0x81}},
    {0xE8, 3, {0x85, 0x10, 0x7A}},
    {0xCB, 5, {0x39, 0x2C, 0x00, 0x34, 0x02}},
    {0xF7, 1, {0x20}},
    {0xEA, 2, {0x00, 0x00}},
    {0xC0, 1, {0x1B}},
    {0xC1, 1, {0x00}},
    {0xC5, 2, {0x30, 0x30}},
    {0xC7, 1, {0xB7}},
    {0x36, 1, {0xA8}}, /* MADCTL: MY | MV | BGR, opposite landscape. */
    {0x3A, 1, {0x55}},
    {0xB1, 2, {0x00, 0x1A}},
    {0xB6, 2, {0x0A, 0xA2}},
    {0xF2, 1, {0x00}},
    {0x26, 1, {0x01}},
    {0xE0, 15, {0x0F, 0x2A, 0x28, 0x08, 0x0E, 0x08, 0x54, 0xA9,
                0x43, 0x0A, 0x0F, 0x00, 0x00, 0x00, 0x00}},
    {0xE1, 15, {0x00, 0x15, 0x17, 0x07, 0x11, 0x06, 0x2B, 0x56,
                0x3C, 0x05, 0x10, 0x0F, 0x3F, 0x3F, 0x0F}},
    {0x11, 0, {0}},
};

static SPI_HandleTypeDef lcd_spi;
static DMA_HandleTypeDef lcd_dma;
static StaticSemaphore_t dma_done_storage;
static SemaphoreHandle_t dma_done;
static lcd_state_t state;
static HAL_StatusTypeDef failure;
static uint32_t state_since;
static size_t command_index;

static void dma_finished(DMA_HandleTypeDef *dma)
{
    (void)dma;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(dma_done, &woken);
    portYIELD_FROM_ISR(woken);
}

void DMA1_Stream7_IRQHandler(void)
{
    HAL_DMA_IRQHandler(&lcd_dma);
}

static HAL_StatusTypeDef fail(HAL_StatusTypeDef status)
{
    HAL_GPIO_WritePin(GPIOD, LCD_CS, GPIO_PIN_SET);
    HAL_GPIO_WritePin(GPIOD, LCD_BL, GPIO_PIN_RESET);
    state = LCD_FAILED;
    /* HAL_BUSY is reserved for a normal initialization wait in ili9341_poll(). */
    failure = status == HAL_BUSY ? HAL_ERROR : status;
    return failure;
}

static HAL_StatusTypeDef send_command(uint8_t command, const uint8_t *data, uint16_t length)
{
    HAL_GPIO_WritePin(GPIOD, LCD_DC, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOD, LCD_CS, GPIO_PIN_RESET);
    HAL_StatusTypeDef status = HAL_SPI_Transmit(&lcd_spi, &command, 1U, LCD_SPI_TIMEOUT_MS);
    if (status == HAL_OK && length != 0U) {
        HAL_GPIO_WritePin(GPIOD, LCD_DC, GPIO_PIN_SET);
        status = HAL_SPI_Transmit(&lcd_spi, data, length, LCD_SPI_TIMEOUT_MS);
    }
    HAL_GPIO_WritePin(GPIOD, LCD_CS, GPIO_PIN_SET);
    return status == HAL_OK ? HAL_OK : fail(status);
}

HAL_StatusTypeDef ili9341_init(void)
{
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_SPI3_CLK_ENABLE();
    __HAL_RCC_DMA1_CLK_ENABLE();
    __HAL_RCC_SPI3_FORCE_RESET();
    __HAL_RCC_SPI3_RELEASE_RESET();

    HAL_GPIO_WritePin(GPIOD, LCD_CS | LCD_DC, GPIO_PIN_SET);
    HAL_GPIO_WritePin(GPIOD, LCD_BL, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOB, LCD_RESET, GPIO_PIN_RESET);
    GPIO_InitTypeDef gpio = {
        .Pin = LCD_CS | LCD_DC | LCD_BL,
        .Mode = GPIO_MODE_OUTPUT_PP,
        .Pull = GPIO_NOPULL,
        .Speed = GPIO_SPEED_FREQ_MEDIUM,
    };
    HAL_GPIO_Init(GPIOD, &gpio);
    gpio.Pin = LCD_RESET;
    HAL_GPIO_Init(GPIOB, &gpio);
    gpio.Pin = GPIO_PIN_3 | GPIO_PIN_5;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    gpio.Alternate = GPIO_AF6_SPI3;
    HAL_GPIO_Init(GPIOB, &gpio);

    lcd_spi = (SPI_HandleTypeDef){
        .Instance = SPI3,
        .Init = {
            .Mode = SPI_MODE_MASTER,
            .Direction = SPI_DIRECTION_1LINE,
            .DataSize = SPI_DATASIZE_8BIT,
            .CLKPolarity = SPI_POLARITY_LOW,
            .CLKPhase = SPI_PHASE_1EDGE,
            .NSS = SPI_NSS_SOFT,
            .BaudRatePrescaler = SPI_BAUDRATEPRESCALER_8, /* APB1 42 MHz / 8 */
            .FirstBit = SPI_FIRSTBIT_MSB,
            .TIMode = SPI_TIMODE_DISABLE,
            .CRCCalculation = SPI_CRCCALCULATION_DISABLE,
            .CRCPolynomial = 7U,
        },
    };
    HAL_StatusTypeDef status = HAL_SPI_Init(&lcd_spi);
    if (status != HAL_OK) {
        return fail(status);
    }
    if (dma_done == NULL) {
        dma_done = xSemaphoreCreateBinaryStatic(&dma_done_storage);
    }
    lcd_dma = (DMA_HandleTypeDef){
        .Instance = DMA1_Stream7,
        .Init = {
            .Channel = DMA_CHANNEL_0,
            .Direction = DMA_MEMORY_TO_PERIPH,
            .PeriphInc = DMA_PINC_DISABLE,
            .MemInc = DMA_MINC_ENABLE,
            .PeriphDataAlignment = DMA_PDATAALIGN_HALFWORD,
            .MemDataAlignment = DMA_MDATAALIGN_HALFWORD,
            .Mode = DMA_NORMAL,
            .Priority = DMA_PRIORITY_LOW,
            .FIFOMode = DMA_FIFOMODE_DISABLE,
        },
    };
    status = HAL_DMA_Init(&lcd_dma);
    if (status != HAL_OK) {
        return fail(status);
    }
    lcd_dma.XferCpltCallback = dma_finished;
    lcd_dma.XferErrorCallback = dma_finished;
    HAL_NVIC_SetPriority(DMA1_Stream7_IRQn, 6U, 0U);
    HAL_NVIC_EnableIRQ(DMA1_Stream7_IRQn);
    command_index = 0U;
    state_since = HAL_GetTick();
    state = LCD_RESET_LOW;
    return HAL_OK;
}

HAL_StatusTypeDef ili9341_poll(void)
{
    uint32_t now = HAL_GetTick();
    switch (state) {
    case LCD_RESET_LOW:
        if (now - state_since >= 100U) {
            HAL_GPIO_WritePin(GPIOB, LCD_RESET, GPIO_PIN_SET);
            state_since = now;
            state = LCD_RESET_HIGH;
        }
        return HAL_BUSY;
    case LCD_RESET_HIGH:
        if (now - state_since >= 50U) {
            state = LCD_CONFIGURE;
        }
        return HAL_BUSY;
    case LCD_CONFIGURE: {
        const lcd_command_t *entry = &init_commands[command_index];
        HAL_StatusTypeDef status = send_command(entry->command, entry->data, entry->length);
        if (status != HAL_OK) {
            return status;
        }
        if (++command_index == sizeof(init_commands) / sizeof(init_commands[0])) {
            state_since = HAL_GetTick();
            state = LCD_SLEEP_OUT;
        }
        return HAL_BUSY;
    }
    case LCD_SLEEP_OUT:
        if (now - state_since >= 120U) {
            HAL_StatusTypeDef status = send_command(0x29U, NULL, 0U);
            if (status != HAL_OK) {
                return status;
            }
            state = LCD_READY;
            return HAL_OK;
        }
        return HAL_BUSY;
    case LCD_READY:
        return HAL_OK;
    case LCD_FAILED:
        return failure;
    default:
        return HAL_ERROR;
    }
}

HAL_StatusTypeDef ili9341_start_write(uint16_t x, uint16_t y, const uint16_t *pixels,
                                    size_t width, size_t rows)
{
    if (state != LCD_READY || pixels == NULL || x >= ILI9341_WIDTH || y >= ILI9341_HEIGHT ||
        width == 0U || width > ILI9341_WIDTH - x || rows == 0U ||
        rows > ILI9341_HEIGHT - y || width * rows > UINT16_MAX) {
        return HAL_ERROR;
    }

    uint16_t x2 = (uint16_t)(x + width - 1U);
    uint16_t y2 = (uint16_t)(y + rows - 1U);
    const uint8_t columns[] = {(uint8_t)(x >> 8U), (uint8_t)x, (uint8_t)(x2 >> 8U), (uint8_t)x2};
    const uint8_t pages[] = {(uint8_t)(y >> 8U), (uint8_t)y, (uint8_t)(y2 >> 8U), (uint8_t)y2};
    HAL_StatusTypeDef status = send_command(0x2AU, columns, sizeof(columns));
    if (status == HAL_OK) {
        status = send_command(0x2BU, pages, sizeof(pages));
    }
    const uint8_t write = 0x2CU;
    if (status != HAL_OK) {
        return status;
    }
    HAL_GPIO_WritePin(GPIOD, LCD_DC, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOD, LCD_CS, GPIO_PIN_RESET);
    status = HAL_SPI_Transmit(&lcd_spi, &write, 1U, LCD_SPI_TIMEOUT_MS);
    if (status != HAL_OK) {
        return fail(status);
    }

    /* SPI sends each native RGB565 halfword MSB first, without a byte-swap copy. */
    __HAL_SPI_DISABLE(&lcd_spi);
    SET_BIT(SPI3->CR1, SPI_CR1_DFF);
    HAL_GPIO_WritePin(GPIOD, LCD_DC, GPIO_PIN_SET);
    (void)xSemaphoreTake(dma_done, 0U);
    status = HAL_DMA_Start_IT(&lcd_dma, (uint32_t)(uintptr_t)pixels,
                              (uint32_t)(uintptr_t)&SPI3->DR, width * rows);
    if (status != HAL_OK) {
        return fail(status);
    }
    __DMB();
    SET_BIT(SPI3->CR2, SPI_CR2_TXDMAEN);
    __HAL_SPI_ENABLE(&lcd_spi);
    return HAL_OK;
}

HAL_StatusTypeDef ili9341_wait_write(void)
{
    const bool done = xSemaphoreTake(dma_done, pdMS_TO_TICKS(LCD_SPI_TIMEOUT_MS)) == pdTRUE;
    CLEAR_BIT(SPI3->CR2, SPI_CR2_TXDMAEN);
    if (!done || lcd_dma.ErrorCode != HAL_DMA_ERROR_NONE) {
        HAL_NVIC_DisableIRQ(DMA1_Stream7_IRQn);
        if ((lcd_dma.Instance->CR & DMA_SxCR_EN) != 0U &&
            HAL_DMA_Abort(&lcd_dma) != HAL_OK &&
            (lcd_dma.Instance->CR & DMA_SxCR_EN) != 0U) {
            Error_Handler();
        }
        HAL_NVIC_ClearPendingIRQ(DMA1_Stream7_IRQn);
        return fail(done ? HAL_ERROR : HAL_TIMEOUT);
    }

    /* DMA completion means DR was loaded. Keep CS asserted through the last bit. */
    const uint32_t started = HAL_GetTick();
    while ((SPI3->SR & (SPI_SR_TXE | SPI_SR_BSY)) != SPI_SR_TXE) {
        if (HAL_GetTick() - started >= LCD_SPI_TIMEOUT_MS) {
            return fail(HAL_TIMEOUT);
        }
    }
    HAL_GPIO_WritePin(GPIOD, LCD_CS, GPIO_PIN_SET);
    __HAL_SPI_DISABLE(&lcd_spi);
    CLEAR_BIT(SPI3->CR1, SPI_CR1_DFF);
    return HAL_OK;
}

HAL_StatusTypeDef ili9341_backlight(bool enabled)
{
    if (enabled && state != LCD_READY) {
        return HAL_ERROR;
    }
    HAL_GPIO_WritePin(GPIOD, LCD_BL, enabled ? GPIO_PIN_SET : GPIO_PIN_RESET);
    return HAL_OK;
}
