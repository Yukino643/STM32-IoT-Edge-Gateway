#ifndef TEST_HAL_H
#define TEST_HAL_H
#include <stdint.h>

typedef enum { HAL_OK = 0, HAL_ERROR, HAL_BUSY, HAL_TIMEOUT } HAL_StatusTypeDef;
enum { HAL_UART_STATE_READY = 0, HAL_UART_STATE_BUSY_TX, HAL_UART_STATE_BUSY_RX };
#define HAL_UART_ERROR_NONE 0U
#define HAL_UART_ERROR_ORE 8U
#define DMA_CIRCULAR 1U
typedef struct {
    struct { uint32_t Mode; } Init;
    uint32_t counter;
} DMA_HandleTypeDef;
#define __HAL_DMA_GET_COUNTER(dma) ((dma)->counter)
typedef struct {
    DMA_HandleTypeDef *hdmarx;
    struct { uint32_t BaudRate; } Init;
    volatile uint32_t gState;
    volatile uint32_t RxState;
    volatile uint32_t ErrorCode;
} UART_HandleTypeDef;

uint32_t HAL_GetTick(void);
uint32_t __get_PRIMASK(void);
void __disable_irq(void);
void __set_PRIMASK(uint32_t saved);
void __DMB(void);
void test_clear_overrun(UART_HandleTypeDef *uart);
#define __HAL_UART_CLEAR_OREFLAG(uart) test_clear_overrun(uart)
HAL_StatusTypeDef HAL_UART_Receive_IT(UART_HandleTypeDef *, uint8_t *, uint16_t);
HAL_StatusTypeDef HAL_UARTEx_ReceiveToIdle_DMA(UART_HandleTypeDef *, uint8_t *, uint16_t);
void HAL_UARTEx_RxEventCallback(UART_HandleTypeDef *, uint16_t);
HAL_StatusTypeDef HAL_UART_Transmit_IT(UART_HandleTypeDef *, const uint8_t *, uint16_t);
HAL_StatusTypeDef HAL_UART_AbortReceive(UART_HandleTypeDef *);
HAL_StatusTypeDef HAL_UART_AbortTransmit(UART_HandleTypeDef *);
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *);
void HAL_UART_ErrorCallback(UART_HandleTypeDef *);

/* 屏幕测试使用的最小 HAL 接口；数值仅用于主机模拟，固件使用真实 ST 头文件。 */
typedef struct { uint32_t Pin, Mode, Pull, Speed, Alternate; } GPIO_InitTypeDef;
typedef struct { uint32_t unused; } GPIO_TypeDef;
typedef enum { GPIO_PIN_RESET = 0, GPIO_PIN_SET } GPIO_PinState;
#define GPIOB ((GPIO_TypeDef *)(uintptr_t)1U)
#define GPIOD ((GPIO_TypeDef *)(uintptr_t)2U)
#define GPIO_PIN_3 (1U << 3U)
#define GPIO_PIN_4 (1U << 4U)
#define GPIO_PIN_5 (1U << 5U)
#define GPIO_PIN_11 (1U << 11U)
#define GPIO_PIN_12 (1U << 12U)
#define GPIO_PIN_13 (1U << 13U)
#define GPIO_MODE_OUTPUT_PP 1U
#define GPIO_MODE_AF_PP 2U
#define GPIO_NOPULL 0U
#define GPIO_SPEED_FREQ_HIGH 2U
#define GPIO_AF6_SPI3 6U
#define SPI3 ((void *)(uintptr_t)3U)
#define SPI_MODE_MASTER 1U
#define SPI_DIRECTION_1LINE 1U
#define SPI_DATASIZE_8BIT 8U
#define SPI_POLARITY_LOW 0U
#define SPI_PHASE_1EDGE 0U
#define SPI_NSS_SOFT 1U
#define SPI_BAUDRATEPRESCALER_8 8U
#define SPI_FIRSTBIT_MSB 0U
#define SPI_TIMODE_DISABLE 0U
#define SPI_CRCCALCULATION_DISABLE 0U
typedef struct {
    void *Instance;
    struct {
        uint32_t Mode, Direction, DataSize, CLKPolarity, CLKPhase, NSS;
        uint32_t BaudRatePrescaler, FirstBit, TIMode, CRCCalculation, CRCPolynomial;
    } Init;
} SPI_HandleTypeDef;
void test_tft_clock(unsigned event);
#define __HAL_RCC_GPIOB_CLK_ENABLE() test_tft_clock(1U)
#define __HAL_RCC_GPIOD_CLK_ENABLE() test_tft_clock(2U)
#define __HAL_RCC_SPI3_CLK_ENABLE() test_tft_clock(3U)
#define __HAL_RCC_SPI3_FORCE_RESET() test_tft_clock(4U)
#define __HAL_RCC_SPI3_RELEASE_RESET() test_tft_clock(5U)
void HAL_GPIO_Init(GPIO_TypeDef *, const GPIO_InitTypeDef *);
void HAL_GPIO_WritePin(GPIO_TypeDef *, uint16_t, GPIO_PinState);
HAL_StatusTypeDef HAL_SPI_Init(SPI_HandleTypeDef *);
HAL_StatusTypeDef HAL_SPI_Transmit(SPI_HandleTypeDef *, const uint8_t *, uint16_t, uint32_t);
/* I2C 模型显式保留异步指针，完成事件由测试时钟推进。 */
typedef struct { uint32_t State, ErrorCode, busy, enabled; } I2C_HandleTypeDef;
#define HAL_I2C_STATE_READY 0U
#define HAL_I2C_STATE_BUSY_TX 1U
#define HAL_I2C_ERROR_NONE 0U
#define HAL_I2C_ERROR_AF 4U
#define HAL_I2C_ERROR_TIMEOUT 32U
#define I2C_IT_EVT 1U
#define I2C_IT_BUF 2U
#define I2C_IT_ERR 4U
#define I2C_FLAG_BUSY 1U
#define RESET 0U
#define __HAL_I2C_GET_FLAG(h, flag) ((void)(flag), (h)->busy)
#define __HAL_I2C_DISABLE_IT(h, mask) ((void)(h), (void)(mask))
#define __HAL_I2C_DISABLE(h) test_oled_disable(h)
void test_oled_disable(I2C_HandleTypeDef *);
uint32_t HAL_I2C_GetState(I2C_HandleTypeDef *);
HAL_StatusTypeDef HAL_I2C_Init(I2C_HandleTypeDef *);
HAL_StatusTypeDef HAL_I2C_DeInit(I2C_HandleTypeDef *);
HAL_StatusTypeDef HAL_I2C_Master_Transmit_IT(I2C_HandleTypeDef *, uint16_t, uint8_t *, uint16_t);
void HAL_I2C_MasterTxCpltCallback(I2C_HandleTypeDef *);
void HAL_I2C_ErrorCallback(I2C_HandleTypeDef *);
#endif
