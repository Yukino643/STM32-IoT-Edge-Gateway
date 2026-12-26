#include "uart_app.h"
#include "queue.h"

/* 串口收发、回调和应用输出沿用 APP/uart_app，不再单独拆文件。 */
#define UART_PORTS 3U
#define UART_TX_QUEUE_LENGTH 8U

typedef struct {
    uint16_t length;
    uint8_t data[UART_TX_CAPACITY];
} uart_tx_message_t;

static StaticQueue_t tx_queue_control;
static uint8_t tx_queue_storage[UART_TX_QUEUE_LENGTH * sizeof(uart_tx_message_t)];
static QueueHandle_t tx_queue;

typedef struct {
    UART_HandleTypeDef *uart;
    ringbuffer_t rx;
    uint8_t rx_storage[UART_RX_CAPACITY];
    uint8_t rx_byte;
    uint8_t *dma_storage;
    uint16_t dma_size;
    uint16_t dma_read;
    uint8_t tx_storage[UART_OWNED_TX_CAPACITY];
    bool recovery_required;
    bool stream_broken;
    uint32_t pending_rx_faults;
    bool tx_active;
    uint32_t tx_started_ms;
    uart_stats_t stats;
} uart_port_t;

static uart_port_t ports[UART_PORTS];

static uint32_t lock_irqs(void)
{
    uint32_t saved = __get_PRIMASK();
    __disable_irq();
    __DMB();
    return saved;
}

static void unlock_irqs(uint32_t saved)
{
    __DMB();
    __set_PRIMASK(saved);
}

static uart_port_t *find_port(UART_HandleTypeDef *uart)
{
    for (size_t i = 0U; i < UART_PORTS; ++i) {
        if (ports[i].uart == uart) {
            return &ports[i];
        }
    }
    return NULL;
}

static HAL_StatusTypeDef start_rx(uart_port_t *port)
{
    if (port->dma_storage != NULL) {
        port->dma_read = 0U;
        /* Circular DMA 必须保留半满通知，连续数据也能及时搬出。 */
        return HAL_UARTEx_ReceiveToIdle_DMA(port->uart, port->dma_storage, port->dma_size);
    }
    return HAL_UART_Receive_IT(port->uart, &port->rx_byte, 1U);
}

static HAL_StatusTypeDef init_rx(UART_HandleTypeDef *uart, uint8_t *dma_storage, uint16_t dma_size,
                                uint8_t *rx_storage, size_t rx_capacity)
{
    if (uart == NULL) {
        return HAL_ERROR;
    }
    uint32_t saved = lock_irqs();
    if (find_port(uart) != NULL) {
        unlock_irqs(saved);
        return HAL_BUSY;
    }
    uart_port_t *port = find_port(NULL);
    if (port == NULL) {
        unlock_irqs(saved);
        return HAL_ERROR;
    }
    memset(port, 0, sizeof(*port));
    if (rx_storage == NULL) {
        rx_storage = port->rx_storage;
        rx_capacity = sizeof(port->rx_storage);
    }
    if (ringbuffer_init(&port->rx, rx_storage, rx_capacity) != RB_OK) {
        unlock_irqs(saved);
        return HAL_ERROR;
    }
    port->uart = uart;
    port->dma_storage = dma_storage;
    port->dma_size = dma_size;
    __HAL_UART_CLEAR_OREFLAG(uart);
    HAL_StatusTypeDef status = start_rx(port);
    if (status != HAL_OK) {
        port->uart = NULL;
    }
    unlock_irqs(saved);
    return status;
}

HAL_StatusTypeDef uart_rx_init_it(UART_HandleTypeDef *uart)
{
    return init_rx(uart, NULL, 0U, NULL, 0U);
}

HAL_StatusTypeDef uart_rx_init_dma(UART_HandleTypeDef *uart, uint8_t *dma_storage, uint16_t dma_size,
                                  uint8_t *rx_storage, size_t rx_capacity)
{
    const size_t capacity = rx_storage == NULL ? UART_RX_CAPACITY : rx_capacity;
    if (uart == NULL || dma_storage == NULL || dma_size < 2U || (dma_size & 1U) != 0U ||
        dma_size > capacity || uart->hdmarx == NULL ||
        uart->hdmarx->Init.Mode != DMA_CIRCULAR) {
        return HAL_ERROR;
    }
    return init_rx(uart, dma_storage, dma_size, rx_storage, rx_capacity);
}

HAL_StatusTypeDef uart_poll(UART_HandleTypeDef *uart, bool *broken)
{
    if (uart == NULL || broken == NULL) {
        return HAL_ERROR;
    }
    uart_port_t *port = find_port(uart);
    if (port == NULL) {
        return HAL_ERROR;
    }
    HAL_StatusTypeDef status = HAL_OK;
    uint32_t saved = lock_irqs();
    bool recover = port->recovery_required;
    unlock_irqs(saved);
    if (recover) {
        /* recovery_required 保持置位：ISR 不发布故障区间的数据。
         * Abort 可能按 HAL tick 等待 DMA 停止，不能在 PRIMASK 临界区执行。 */
        status = HAL_UART_AbortReceive(uart);
        saved = lock_irqs();
        if (status == HAL_OK) {
            __HAL_UART_CLEAR_OREFLAG(uart);
            status = start_rx(port);
        }
        port->recovery_required = (status != HAL_OK);
        if (port->recovery_required) {
            ++port->stats.rx_restart_errors;
            port->pending_rx_faults |= UART_RX_FAULT_RESTART;
        }
        port->stream_broken = true;
        unlock_irqs(saved);
    }
    saved = lock_irqs();
    *broken = port->stream_broken;
    if (port->stream_broken) {
        if (ringbuffer_discard(&port->rx) != RB_OK) {
            status = HAL_ERROR;
            port->recovery_required = true;
            port->pending_rx_faults |= UART_RX_FAULT_RING;
        }
        port->stats.last_rx_faults = port->pending_rx_faults;
        port->pending_rx_faults = 0U;
        port->stream_broken = false;
    }
    unlock_irqs(saved);

    return status;
}

ringbuffer_status_t uart_read_byte(UART_HandleTypeDef *uart, uint8_t *byte)
{
    if (uart == NULL || byte == NULL) {
        return RB_INVALID_ARGUMENT;
    }
    uart_port_t *port = find_port(uart);
    if (port == NULL) {
        return RB_NOT_READY;
    }
    uint32_t saved = lock_irqs();
    ringbuffer_status_t status = (port->stream_broken || port->recovery_required)
        ? RB_NOT_READY : ringbuffer_read(&port->rx, byte, 1U);
    unlock_irqs(saved);
    return status;
}

HAL_StatusTypeDef uart_get_stats(UART_HandleTypeDef *uart, uart_stats_t *stats)
{
    if (uart == NULL || stats == NULL) {
        return HAL_ERROR;
    }
    uart_port_t *port = find_port(uart);
    if (port == NULL) {
        return HAL_ERROR;
    }
    uint32_t saved = lock_irqs();
    *stats = port->stats;
    unlock_irqs(saved);
    return HAL_OK;
}

/* 发送任务独占此缓冲区，确保中断发送期间不会被下一条消息覆盖。 */
static HAL_StatusTypeDef start_tx(uart_port_t *port, const uint8_t *data, uint16_t size)
{
    memcpy(port->tx_storage, data, size);
    HAL_StatusTypeDef status = HAL_UART_Transmit_IT(port->uart, port->tx_storage, size);
    if (status == HAL_OK) {
        port->tx_started_ms = HAL_GetTick();
        port->tx_active = true;
    } else {
        ++port->stats.tx_errors;
    }
    return status;
}

HAL_StatusTypeDef uart_transmit(UART_HandleTypeDef *uart, const uint8_t *data, uint16_t size)
{
    if (uart != &huart1 || data == NULL || size == 0U ||
        size > UART_TX_CAPACITY || tx_queue == NULL) {
        return HAL_ERROR;
    }

    uart_tx_message_t message = {0};
    message.length = size;
    memcpy(message.data, data, size);
    /* 按值复制，调用者返回后即可复用自己的缓冲区。 */
    return xQueueSend(tx_queue, &message, 0U) == pdPASS ? HAL_OK : HAL_BUSY;
}

static bool tx_can_start(uart_port_t *port)
{
    if (port->uart->gState == HAL_UART_STATE_READY) {
        port->tx_active = false;
        return true;
    }

    if (port->tx_active &&
        (uint32_t)(HAL_GetTick() - port->tx_started_ms) > UART_TX_TIMEOUT_MS) {
        ++port->stats.tx_timeouts;
        /* HAL 关闭发送中断，接收 DMA 和系统 tick 仍可运行。 */
        if (HAL_UART_AbortTransmit(port->uart) == HAL_OK) {
            port->tx_active = false;
        } else {
            ++port->stats.tx_errors;
            port->tx_started_ms = HAL_GetTick();
        }
    }
    return false;
}

HAL_StatusTypeDef uart_try_transmit_owned(UART_HandleTypeDef *uart, const uint8_t *data, uint16_t size)
{
    if (uart == NULL || uart == &huart1 || data == NULL || size == 0U || size > UART_OWNED_TX_CAPACITY) {
        return HAL_ERROR;
    }
    uart_port_t *port = find_port(uart);
    if (port == NULL) {
        return HAL_ERROR;
    }
    if (!tx_can_start(port)) {
        return HAL_BUSY;
    }
    return start_tx(port, data, size);
}

void HAL_UART_RxCpltCallback(UART_HandleTypeDef *uart)
{
    if (uart == NULL) {
        return;
    }
    uart_port_t *port = find_port(uart);
    if (port == NULL || port->dma_storage != NULL || port->recovery_required) {
        return;
    }
    ++port->stats.rx_bytes;
    if (uart->ErrorCode != HAL_UART_ERROR_NONE) {
        port->pending_rx_faults |= uart->ErrorCode;
        port->stream_broken = true;
        port->recovery_required = true;
        return;
    }
    /* 中断只发布原始字节；所有队列操作共享短 PRIMASK 临界区。 */
    uint32_t saved = lock_irqs();
    ringbuffer_status_t status = ringbuffer_write(&port->rx, &port->rx_byte, 1U);
    if (status != RB_OK) {
        ++port->stats.rx_overflows;
        port->pending_rx_faults |= UART_RX_FAULT_RING;
        port->stream_broken = true;
    }
    unlock_irqs(saved);
    if (HAL_UART_Receive_IT(uart, &port->rx_byte, 1U) != HAL_OK) {
        ++port->stats.rx_restart_errors;
        port->pending_rx_faults |= UART_RX_FAULT_RESTART;
        port->recovery_required = true;
    }
}

void HAL_UARTEx_RxEventCallback(UART_HandleTypeDef *uart, uint16_t size)
{
    if (uart == NULL) {
        return;
    }
    uart_port_t *port = find_port(uart);
    if (port == NULL || port->dma_storage == NULL) {
        return;
    }
    uint32_t saved = lock_irqs();
    if (port->recovery_required) {
        unlock_irqs(saved);
        return;
    }
    uint32_t remaining = __HAL_DMA_GET_COUNTER(uart->hdmarx);
    if (size == 0U || size > port->dma_size || remaining > port->dma_size ||
        uart->ErrorCode != HAL_UART_ERROR_NONE) {
        ++port->stats.uart_errors;
        port->pending_rx_faults |= uart->ErrorCode != HAL_UART_ERROR_NONE
            ? uart->ErrorCode : UART_RX_FAULT_POLL;
        port->stream_broken = true;
        port->recovery_required = true;
        unlock_irqs(saved);
        return;
    }
    /* Size 是触发事件时的位置，延迟的 HT 通知可能落后于 IDLE。
     * 统一采样当前 NDTR，再按上次位置计算增量，避免重复搬运旧区间。
     * 前提：HT/TC ISR 最迟在半个 DMA 缓冲区接收时间内得到服务。 */
    uint16_t position = (uint16_t)(port->dma_size - remaining);
    if (position == port->dma_size) {
        position = 0U;
    }
    __DMB();
    uint16_t previous = port->dma_read;
    size_t count = position >= previous ? (size_t)(position - previous)
        : (size_t)(port->dma_size - previous) + position;
    port->dma_read = position;
    port->stats.rx_bytes += (uint32_t)count;
    if (count != 0U) {
        size_t first = count;
        if (first > (size_t)(port->dma_size - previous)) {
            first = (size_t)(port->dma_size - previous);
        }
        ringbuffer_status_t result = RB_FULL;
        if (count <= port->rx.capacity - port->rx.count) {
            result = ringbuffer_write(&port->rx, port->dma_storage + previous, first);
            if (result == RB_OK && count > first) {
                result = ringbuffer_write(&port->rx, port->dma_storage, count - first);
            }
        }
        if (result != RB_OK) {
            ++port->stats.rx_overflows;
            port->pending_rx_faults |= UART_RX_FAULT_RING;
            port->stream_broken = true;
        }
    }
    /* DMA 仍在写入，不能 memset，也不能在每次 IDLE 后重新启动。 */
    unlock_irqs(saved);
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef *uart)
{
    if (uart == NULL) {
        return;
    }
    uart_port_t *port = find_port(uart);
    if (port != NULL) {
        uint32_t saved = lock_irqs();
        ++port->stats.uart_errors;
        port->pending_rx_faults |= uart->ErrorCode;
        port->stream_broken = true;
        port->recovery_required = true;
        unlock_irqs(saved);
    }
}

HAL_StatusTypeDef uart_app_init(void)
{
    if (tx_queue != NULL) {
        return HAL_BUSY;
    }
    uart_port_t *port = find_port(&huart1);
    if (port == NULL) {
        port = find_port(NULL);
    }
    if (port == NULL) {
        return HAL_ERROR;
    }

    tx_queue = xQueueCreateStatic(UART_TX_QUEUE_LENGTH, sizeof(uart_tx_message_t),
                                  tx_queue_storage, &tx_queue_control);
    if (tx_queue == NULL) {
        return HAL_ERROR;
    }

    /* 日志只启动发送，USART1 无需等待任何接收设备注册。 */
    port->uart = &huart1;
    return HAL_OK;
}

void uart_proc(void)
{
    uart_port_t *port = find_port(&huart1);
    if (port == NULL || tx_queue == NULL || !tx_can_start(port)) {
        return;
    }

    uart_tx_message_t message;
    if (xQueueReceive(tx_queue, &message, 0U) == pdPASS) {
        /* start_tx 会记录发送启动失败。 */
        (void)start_tx(port, message.data, message.length);
    }
}

void uart_rtos_task(void *pvParameters)
{
    (void)pvParameters;

    const TickType_t period = pdMS_TO_TICKS(2U);
    TickType_t last_wake = xTaskGetTickCount();

    configASSERT(period > 0U);

    for (;;) {
        uart_proc();

        /* 超期时阻塞至少一个 tick，避免连续补跑占满 CPU。 */
        if (xTaskDelayUntil(&last_wake, period) == pdFALSE) {
            last_wake = xTaskGetTickCount();
            vTaskDelay(1U);
        }
    }
}
