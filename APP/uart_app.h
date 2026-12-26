#ifndef UART_APP_H
#define UART_APP_H

#include "bsp_system.h"

#define UART_RX_CAPACITY 256U
#define UART_TX_CAPACITY 160U
#ifdef GATEWAY_OTA_AB
#define UART_OWNED_TX_CAPACITY 216U
#else
#define UART_OWNED_TX_CAPACITY UART_TX_CAPACITY
#endif
#define UART_TX_TIMEOUT_MS 500U

/* 低位保留 HAL_UART_ERROR_* 的硬件错误码。 */
#define UART_RX_FAULT_RESTART 0x100U
#define UART_RX_FAULT_RING    0x200U
#define UART_RX_FAULT_POLL    0x400U

typedef struct {
    uint32_t rx_bytes;
    uint32_t rx_overflows;
    uint32_t uart_errors;
    uint32_t rx_restart_errors;
    uint32_t tx_errors;
    uint32_t tx_timeouts;
    uint32_t last_rx_faults;
} uart_stats_t;

/* 每路独占 RX/TX；初始化必须在外设配置完成后、调度前执行。
 * 同一 UART 只能选择一种接收方式，重复注册返回 HAL_BUSY。
 * DMA 存储须位于可被 DMA 访问的 SRAM，且在注册期间始终有效。
 * 仅支持 Circular + 字节宽度，保留 HT/TC/IDLE 中断；消费端只有一个上下文。
 */
HAL_StatusTypeDef uart_rx_init_it(UART_HandleTypeDef *uart);
HAL_StatusTypeDef uart_rx_init_dma(UART_HandleTypeDef *uart, uint8_t *dma_storage, uint16_t dma_size,
                                  uint8_t *rx_storage, size_t rx_capacity);
/* 单一任务/主循环调用：恢复 RX；broken 通知应用丢弃协议半帧。
 * DMA Abort 可能等待硬件停止，因此恢复时保持系统中断可运行。 */
HAL_StatusTypeDef uart_poll(UART_HandleTypeDef *uart, bool *broken);
/* 主循环调用，一次取一个字节；故障待恢复时返回 RB_NOT_READY。 */
ringbuffer_status_t uart_read_byte(UART_HandleTypeDef *uart, uint8_t *byte);
HAL_StatusTypeDef uart_get_stats(UART_HandleTypeDef *uart, uart_stats_t *stats);
/* 任务上下文提交 USART1 日志。HAL_OK=已入队，HAL_BUSY=队列满，
 * HAL_ERROR=参数无效或队列未初始化。队列复制输入，调用返回后即可复用。
 */
HAL_StatusTypeDef uart_transmit(UART_HandleTypeDef *uart, const uint8_t *data, uint16_t size);

/* UART 已注册时，由独占发送的任务调用。USART1 使用原日志队列。
 * HAL_OK 表示已复制数据并启动中断发送，不代表对端收到。 */
HAL_StatusTypeDef uart_try_transmit_owned(UART_HandleTypeDef *uart, const uint8_t *data, uint16_t size);

/* USART1 外设配置完成后、启动任务前调用，初始化日志发送队列。 */
HAL_StatusTypeDef uart_app_init(void);
void uart_proc(void);
void uart_rtos_task(void *pvParameters);

#endif
