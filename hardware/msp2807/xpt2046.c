#include <stdbool.h>
#include "xpt2046.h"

#define TOUCH_CS GPIO_PIN_10
#define TOUCH_IRQ GPIO_PIN_11
#define TOUCH_SPI_TIMEOUT_MS 3U
#define TOUCH_AXIS_X 0xD0U
#define TOUCH_AXIS_Y 0x90U
#define TOUCH_ADC_MAX 4095U
#define TOUCH_ADC_GUARD 24U
#define TOUCH_MAX_JITTER 160U

static SPI_HandleTypeDef touch_spi;
static bool ready;

HAL_StatusTypeDef xpt2046_init(void)
{
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOE_CLK_ENABLE();
    __HAL_RCC_SPI1_CLK_ENABLE();

    HAL_GPIO_WritePin(GPIOE, TOUCH_CS, GPIO_PIN_SET);
    GPIO_InitTypeDef gpio = {
        .Pin = TOUCH_CS,
        .Mode = GPIO_MODE_OUTPUT_PP,
        .Pull = GPIO_NOPULL,
        .Speed = GPIO_SPEED_FREQ_LOW,
    };
    HAL_GPIO_Init(GPIOE, &gpio);
    gpio.Pin = TOUCH_IRQ;
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(GPIOE, &gpio);

    gpio.Pin = GPIO_PIN_5 | GPIO_PIN_6 | GPIO_PIN_7;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_MEDIUM;
    gpio.Alternate = GPIO_AF5_SPI1;
    HAL_GPIO_Init(GPIOA, &gpio);

    touch_spi = (SPI_HandleTypeDef){
        .Instance = SPI1,
        .Init = {
            .Mode = SPI_MODE_MASTER,
            .Direction = SPI_DIRECTION_2LINES,
            .DataSize = SPI_DATASIZE_8BIT,
            .CLKPolarity = SPI_POLARITY_LOW,
            .CLKPhase = SPI_PHASE_1EDGE,
            .NSS = SPI_NSS_SOFT,
            .BaudRatePrescaler = SPI_BAUDRATEPRESCALER_128, /* APB2 84 MHz / 128 */
            .FirstBit = SPI_FIRSTBIT_MSB,
            .TIMode = SPI_TIMODE_DISABLE,
            .CRCCalculation = SPI_CRCCALCULATION_DISABLE,
            .CRCPolynomial = 7U,
        },
    };
    HAL_StatusTypeDef status = HAL_SPI_Init(&touch_spi);
    ready = status == HAL_OK;
    return status;
}

static HAL_StatusTypeDef read_axis(uint8_t command, uint16_t *sample)
{
    const uint8_t tx[3] = {command, 0U, 0U};
    uint8_t rx[3];
    HAL_GPIO_WritePin(GPIOE, TOUCH_CS, GPIO_PIN_RESET);
    HAL_StatusTypeDef status = HAL_SPI_TransmitReceive(&touch_spi, tx, rx, sizeof(tx),
                                                      TOUCH_SPI_TIMEOUT_MS);
    HAL_GPIO_WritePin(GPIOE, TOUCH_CS, GPIO_PIN_SET);
    if (status == HAL_OK) {
        /* After the control byte, skip the null bit and take the next 12 bits. */
        *sample = (uint16_t)((((uint16_t)rx[1] << 8U) | rx[2]) >> 3U) & TOUCH_ADC_MAX;
    }
    return status;
}

static bool stable_median(const uint16_t values[3], uint16_t *sample)
{
    uint16_t low = values[0];
    uint16_t high = values[0];
    uint32_t total = values[0];
    for (unsigned i = 1U; i < 3U; ++i) {
        low = values[i] < low ? values[i] : low;
        high = values[i] > high ? values[i] : high;
        total += values[i];
    }
    *sample = (uint16_t)(total - low - high);
    return (uint32_t)(high - low) <= TOUCH_MAX_JITTER &&
           *sample >= TOUCH_ADC_GUARD && *sample <= TOUCH_ADC_MAX - TOUCH_ADC_GUARD;
}

xpt2046_result_t xpt2046_read(xpt2046_point_t *point)
{
    if (!ready || point == NULL) {
        return XPT2046_IO_ERROR;
    }
    if (HAL_GPIO_ReadPin(GPIOE, TOUCH_IRQ) == GPIO_PIN_SET) {
        return XPT2046_RELEASED;
    }

    uint16_t x[3];
    uint16_t y[3];
    for (unsigned i = 0U; i < 3U; ++i) {
        if (read_axis(TOUCH_AXIS_X, &x[i]) != HAL_OK ||
            read_axis(TOUCH_AXIS_Y, &y[i]) != HAL_OK) {
            return XPT2046_IO_ERROR;
        }
    }
    if (HAL_GPIO_ReadPin(GPIOE, TOUCH_IRQ) == GPIO_PIN_SET) {
        return XPT2046_RELEASED;
    }

    xpt2046_point_t filtered;
    if (!stable_median(x, &filtered.x) || !stable_median(y, &filtered.y)) {
        return XPT2046_UNSTABLE;
    }
    *point = filtered;
    return XPT2046_PRESSED;
}
