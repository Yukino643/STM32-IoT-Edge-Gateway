#include "jy901s_app.h"
#include "scheduler.h"
#include "uart_app.h"
#include "usart.h"
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static DMA_HandleTypeDef rx_dma = {.Init = {.Mode = DMA_CIRCULAR}};
UART_HandleTypeDef huart1 = {.hdmarx = &rx_dma, .Init = {.BaudRate = 115200U}};
uint8_t uart_rx_dma_buffer[128];
static uint32_t tick;
static uint32_t primask;
static uint8_t *rx_target;
static uint16_t dma_size;
static uint16_t dma_position;
static unsigned dma_starts;
static bool defer_dma_callbacks;
static uint8_t *other_rx_target;
static const uint8_t *tx_source;
static uint16_t tx_length;
static char tx_copy[128];
static unsigned tx_count;
static unsigned rx_aborts;
static unsigned tx_aborts;
static bool fail_receive;
static bool fail_transmit;

uint32_t HAL_GetTick(void) { return tick; }
uint32_t __get_PRIMASK(void) { return primask; }
void __disable_irq(void) { primask = 1U; }
void __set_PRIMASK(uint32_t value) { primask = value; }
void __DMB(void) { }
void test_clear_overrun(UART_HandleTypeDef *uart) { uart->ErrorCode = 0U; }

HAL_StatusTypeDef HAL_UART_Receive_IT(UART_HandleTypeDef *uart, uint8_t *data, uint16_t size)
{
    assert(size == 1U);
    if (fail_receive) { return HAL_ERROR; }
    if (uart->RxState != HAL_UART_STATE_READY) { return HAL_BUSY; }
    if (uart == &huart1) {
        rx_target = data;
    } else {
        other_rx_target = data;
    }
    uart->RxState = HAL_UART_STATE_BUSY_RX;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_UARTEx_ReceiveToIdle_DMA(UART_HandleTypeDef *uart, uint8_t *data, uint16_t size)
{
    assert(uart == &huart1 && uart->hdmarx != NULL);
    if (fail_receive) { return HAL_ERROR; }
    if (uart->RxState != HAL_UART_STATE_READY) { return HAL_BUSY; }
    rx_target = data;
    dma_size = size;
    dma_position = 0U;
    uart->hdmarx->counter = size;
    uart->RxState = HAL_UART_STATE_BUSY_RX;
    ++dma_starts;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_UART_Transmit_IT(UART_HandleTypeDef *uart, const uint8_t *data, uint16_t size)
{
    assert(primask == 0U);
    if (fail_transmit) { return HAL_ERROR; }
    if (uart->gState != HAL_UART_STATE_READY) { return HAL_BUSY; }
    assert(size < sizeof(tx_copy));
    tx_source = data;
    tx_length = size;
    memcpy(tx_copy, data, size);
    tx_copy[size] = '\0';
    uart->gState = HAL_UART_STATE_BUSY_TX;
    ++tx_count;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_UART_AbortReceive(UART_HandleTypeDef *uart)
{
    assert(primask == 0U); /* DMA Abort 的超时时基必须能前进。 */
    ++rx_aborts;
    uart->RxState = HAL_UART_STATE_READY;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_UART_AbortTransmit(UART_HandleTypeDef *uart)
{
    ++tx_aborts;
    uart->gState = HAL_UART_STATE_READY;
    return HAL_OK;
}

static void make_frame(uint8_t *frame, uint8_t type, int x, int y, int z)
{
    int values[3] = {x, y, z};
    memset(frame, 0, 11U);
    frame[0] = 0x55U;
    frame[1] = type;
    for (unsigned i = 0U; i < 3U; ++i) {
        unsigned raw = (unsigned)values[i] & 0xFFFFU;
        frame[2U + 2U * i] = (uint8_t)raw;
        frame[3U + 2U * i] = (uint8_t)(raw >> 8);
    }
    for (unsigned i = 0U; i < 10U; ++i) { frame[10] = (uint8_t)(frame[10] + frame[i]); }
}

static void feed_parser(const uint8_t *frame, unsigned size)
{
    for (unsigned i = 0U; i < size; ++i) {
        jy901s_status_t status = jy901s_input_byte(frame[i]);
        assert(status == JY901S_OK || status == JY901S_NO_DATA || status == JY901S_BAD_CHECKSUM);
    }
}

static void dma_receive(const uint8_t *data, unsigned size, bool idle)
{
    assert(primask == 0U);
    for (unsigned i = 0U; i < size; ++i) {
        assert(huart1.RxState == HAL_UART_STATE_BUSY_RX);
        rx_target[dma_position++] = data[i];
        if (dma_position == dma_size) { dma_position = 0U; }
        rx_dma.counter = dma_size - dma_position;
        if (!defer_dma_callbacks && (dma_position == dma_size / 2U || dma_position == 0U)) {
            HAL_UARTEx_RxEventCallback(&huart1, dma_position == 0U ? dma_size : dma_position);
        }
    }
    if (idle && !defer_dma_callbacks) {
        HAL_UARTEx_RxEventCallback(&huart1, dma_position == 0U ? dma_size : dma_position);
    }
}

static void receive_bytes(const uint8_t *data, unsigned size)
{
    dma_receive(data, size, true);
}

/* 屏幕集成测试复用真实 UART 回调，确保刷屏期间角度接收仍在推进。 */
void test_tft_set_tick(uint32_t value) { tick = value; }
void test_tft_feed_angles(void)
{
    uint8_t frame[11];
    make_frame(frame, 0x53U, 4096, -8192, 16384);
    receive_bytes(frame, sizeof(frame));
}
void test_tft_complete_tx(void) { huart1.gState = HAL_UART_STATE_READY; }
void check_tft(void);
void check_oled(void);
void check_oled_no_data(void);
void test_oled_feed_angles(int x, int y, int z)
{
    uint8_t frame[11];
    make_frame(frame, 0x53U, x, y, z);
    receive_bytes(frame, sizeof(frame));
}

static void check_parser(void)
{
    uint8_t frame[11];
    jy901s_angle_t angle;
    jy901s_stats_t stats;
    jy901s_init();
    assert(jy901s_get_angle(NULL) == JY901S_INVALID_ARGUMENT);
    assert(jy901s_get_stats(NULL) == JY901S_INVALID_ARGUMENT);
    assert(jy901s_get_angle(&angle) == JY901S_NO_DATA);
    make_frame(frame, 0x53U, 16384, -16384, -32768);
    feed_parser(frame, 5U);
    assert(jy901s_get_angle(&angle) == JY901S_NO_DATA);
    feed_parser(frame + 5U, 6U);
    assert(jy901s_get_angle(&angle) == JY901S_OK);
    assert(angle.roll == 90.0f && angle.pitch == -90.0f && angle.yaw == -180.0f);
    assert(jy901s_get_angle(&angle) == JY901S_NO_DATA);

    /* 载荷出现连续 0x55 不能被误当作重新起帧。 */
    make_frame(frame, 0x53U, 0x5555, 32767, -1);
    feed_parser(frame, 11U);
    assert(jy901s_get_angle(&angle) == JY901S_OK);
    assert(fabsf(angle.roll - 119.99817f) < 0.001f);
    assert(angle.pitch > 179.99f && angle.pitch < 180.0f && angle.yaw < 0.0f);

    frame[10] ^= 1U;
    feed_parser(frame, 11U);
    assert(jy901s_get_angle(&angle) == JY901S_NO_DATA);
    make_frame(frame, 0x53U, 16384, 0, 0);
    feed_parser(frame, 11U);
    assert(jy901s_get_angle(&angle) == JY901S_OK);

    /* 丢字节及伪帧头后，紧接的完整帧仍应恢复。 */
    jy901s_reset_parser();
    feed_parser(frame, 7U);
    feed_parser(frame + 8U, 3U);
    feed_parser(frame, 11U);
    assert(jy901s_get_angle(&angle) == JY901S_OK);
    make_frame(frame, 0x51U, 1, 2, 3);
    feed_parser(frame, 11U);
    assert(jy901s_get_angle(&angle) == JY901S_NO_DATA);
    assert(jy901s_get_stats(&stats) == JY901S_OK && stats.checksum_errors > 0U);

    /* 固定种子噪声压力测试，用完整非角度帧隔离后再验证角度恢复。 */
    uint32_t random_state = 0x12345678U;
    for (unsigned trial = 0U; trial < 1000U; ++trial) {
        for (unsigned i = 0U; i < 37U; ++i) {
            random_state = random_state * 1664525U + 1013904223U;
            uint8_t noise = (uint8_t)(random_state >> 24);
            feed_parser(&noise, 1U);
        }
        uint8_t zeros[11] = {0};
        feed_parser(zeros, 11U);
        make_frame(frame, 0x53U, -8192, 4096, 16384);
        feed_parser(frame, 11U);
        assert(jy901s_get_angle(&angle) == JY901S_OK);
        assert(angle.roll == -45.0f && angle.pitch == 22.5f && angle.yaw == 90.0f);
    }
    puts("PASS parser: signed angles, fragments, payload 0x55, checksum, byte loss, 1000 noise bursts");
}

static void run_app_tasks(void)
{
    jy901s_task();
    uart_proc();
}

static void check_application(void)
{
    uint8_t frame[11];
    jy901s_angle_t angle;
    jy901s_app_stats_t stats;
    uart_app_init();
    fail_receive = true;
    assert(jy901s_app_init() == HAL_ERROR);
    fail_receive = false;
    assert(jy901s_app_init() == HAL_OK);
    assert(jy901s_app_init() == HAL_BUSY);
    assert(jy901s_app_get_angle(NULL) == JY901S_INVALID_ARGUMENT);
    assert(jy901s_app_get_stats(NULL) == JY901S_INVALID_ARGUMENT);
    assert(jy901s_app_get_angle(&angle) == JY901S_NO_DATA);
    tick = 200U;
    run_app_tasks();
    assert(strstr(tx_copy, "NO_DATA baud=115200") != NULL);
    huart1.gState = HAL_UART_STATE_READY;
    make_frame(frame, 0x53U, 16384, -8192, -16384);
    receive_bytes(frame, 11U);
    tick = 201U;
    run_app_tasks();
    assert(jy901s_app_get_angle(&angle) == JY901S_OK);
    assert(angle.roll == 90.0f && angle.pitch == -45.0f && angle.yaw == -90.0f);
    tick = 400U;
    run_app_tasks();
    assert(strcmp(tx_copy, "Roll(X)=+90.00 Pitch(Y)=-45.00 Yaw(Z)=-90.00 deg\r\n") == 0);
    tick = 600U;
    unsigned before = tx_count;
    run_app_tasks();
    assert(tx_count == before && memcmp(tx_source, tx_copy, tx_length) == 0);
    tick = 901U;
    run_app_tasks();
    assert(tx_aborts == 1U);
    huart1.gState = HAL_UART_STATE_READY;
    tick = 1300U;
    run_app_tasks();
    assert(jy901s_app_get_angle(&angle) == JY901S_STALE);
    assert(strstr(tx_copy, "STALE") != NULL);
    huart1.gState = HAL_UART_STATE_READY;

    /* 队列满后不拼接缺口两端的数据，新帧可恢复。 */
    uint8_t noise[300] = {0};
    receive_bytes(noise, sizeof(noise));
    run_app_tasks();
    assert(jy901s_app_get_stats(&stats) == JY901S_OK && stats.rx_overflows > 0U);
    receive_bytes(frame, 11U);
    run_app_tasks();
    assert(jy901s_app_get_angle(&angle) == JY901S_OK);

    huart1.ErrorCode = HAL_UART_ERROR_ORE;
    HAL_UART_ErrorCallback(&huart1);
    run_app_tasks();
    assert(rx_aborts > 0U && huart1.RxState == HAL_UART_STATE_BUSY_RX);
    receive_bytes(frame, 11U);
    run_app_tasks();
    assert(jy901s_app_get_stats(&stats) == JY901S_OK && stats.uart_errors == 1U);

    fail_receive = true;
    huart1.ErrorCode = HAL_UART_ERROR_ORE;
    HAL_UART_ErrorCallback(&huart1);
    run_app_tasks();
    run_app_tasks();
    fail_receive = false;
    run_app_tasks();
    receive_bytes(frame, 11U);
    run_app_tasks();
    assert(jy901s_app_get_stats(&stats) == JY901S_OK && stats.rx_restart_errors >= 2U);

    huart1.gState = HAL_UART_STATE_READY;
    fail_transmit = true;
    tick += 200U;
    run_app_tasks();
    fail_transmit = false;
    assert(jy901s_app_get_stats(&stats) == JY901S_OK && stats.tx_errors == 1U);
    puts("PASS app: init failure, nonblocking TX lifetime, timeout, stale, overflow, ORE, rearm retry");

    /* 调度器和数据新鲜度跨 UINT32_MAX 后继续工作。 */
    tick = UINT32_MAX;
    scheduler_init();
    make_frame(frame, 0x53U, 4096, 0, 0);
    receive_bytes(frame, 11U);
    tick = 0U;
    scheduler_run();
    assert(jy901s_app_get_angle(&angle) == JY901S_OK && angle.roll == 22.5f);
    assert(primask == 0U);
    puts("PASS scheduler: millisecond rollover and initialized task dispatch");
}

static void check_ringbuffer(void)
{
    ringbuffer_t rb = {0};
    uint8_t storage[17];
    uint8_t output[24];
    uint8_t input[24];
    uint8_t expected[17];
    size_t count = 0U;
    uint32_t random_state = 0xBADCAFEU;
    assert(ringbuffer_init(NULL, storage, sizeof(storage)) == RB_INVALID_ARGUMENT);
    assert(ringbuffer_init(&rb, NULL, sizeof(storage)) == RB_INVALID_ARGUMENT);
    assert(ringbuffer_init(&rb, storage, 0U) == RB_INVALID_ARGUMENT);
    assert(ringbuffer_read(&rb, output, 1U) == RB_INVALID_ARGUMENT);
    assert(ringbuffer_init(&rb, storage, sizeof(storage)) == RB_OK);
    assert(ringbuffer_write(&rb, NULL, 0U) == RB_OK);
    assert(ringbuffer_read(&rb, NULL, 0U) == RB_OK);
    assert(ringbuffer_write(&rb, NULL, 1U) == RB_INVALID_ARGUMENT);
    assert(ringbuffer_read(&rb, NULL, 1U) == RB_INVALID_ARGUMENT);
    assert(ringbuffer_write(&rb, input, SIZE_MAX) == RB_FULL);
    assert(ringbuffer_read(&rb, output, SIZE_MAX) == RB_EMPTY);
    /* 非2次幂容量，对照线性参考队列验证批量边界和多次回绕。 */
    for (uint32_t trial = 0U; trial < 30000U; ++trial) {
        random_state = random_state * 1664525U + 1013904223U;
        size_t num = (random_state >> 16) % sizeof(input);
        memset(output, 0xA5, sizeof(output));
        for (size_t i = 0U; i < sizeof(input); ++i) {
            input[i] = (uint8_t)(trial + i);
        }
        if ((random_state & 1U) != 0U) {
            ringbuffer_status_t status = ringbuffer_write(&rb, input, num);
            if (num <= sizeof(storage) - count) {
                assert(status == RB_OK);
                memcpy(expected + count, input, num);
                count += num;
            } else {
                assert(status == RB_FULL);
            }
        } else {
            ringbuffer_status_t status = ringbuffer_read(&rb, output, num);
            if (num <= count) {
                assert(status == RB_OK && memcmp(output, expected, num) == 0);
                memmove(expected, expected + num, count - num);
                count -= num;
            } else {
                assert(status == RB_EMPTY);
                for (size_t i = 0U; i < sizeof(output); ++i) {
                    assert(output[i] == 0xA5U);
                }
            }
        }
        assert(rb.count == count);
    }
    assert(ringbuffer_discard(&rb) == RB_OK && rb.count == 0U);
    assert(ringbuffer_discard(NULL) == RB_INVALID_ARGUMENT);
    puts("PASS ringbuffer: 30000 batch operations, non-power-of-two wrap, bounds, binary data, discard");
}

static void check_dma_transport(void)
{
    uint8_t input[64];
    uint8_t byte;
    bool broken;
    uart_stats_t before, after;
    /* 独立用例从已知 DMA 边界开始，不沿用前置角度帧的 11 字节偏移。 */
    huart1.ErrorCode = HAL_UART_ERROR_ORE;
    HAL_UART_ErrorCallback(&huart1);
    assert(uart_poll(&huart1, &broken) == HAL_OK && broken);
    unsigned starts = dma_starts;
    while (uart_read_byte(&huart1, &byte) == RB_OK) { }
    assert(uart_rx_init_dma(NULL, input, sizeof(input)) == HAL_ERROR);
    assert(uart_rx_init_dma(&huart1, NULL, sizeof(input)) == HAL_ERROR);
    assert(uart_rx_init_dma(&huart1, input, 1U) == HAL_ERROR);
    assert(uart_rx_init_dma(&huart1, input, 63U) == HAL_ERROR);
    assert(uart_rx_init_dma(&huart1, input, sizeof(input)) == HAL_BUSY);
    assert(uart_get_stats(&huart1, &before) == HAL_OK);
    /* 12800 字节连续流，没有任何 IDLE；跨很多次 DMA 和 FIFO 回绕。 */
    for (unsigned block = 0U; block < 200U; ++block) {
        for (unsigned i = 0U; i < sizeof(input); ++i) { input[i] = (uint8_t)(block + i); }
        dma_receive(input, sizeof(input), false);
        for (unsigned i = 0U; i < sizeof(input); ++i) {
            assert(uart_read_byte(&huart1, &byte) == RB_OK && byte == input[i]);
        }
        assert(uart_read_byte(&huart1, &byte) == RB_EMPTY);
    }
    /* IDLE 先处理，随后到达的旧 HT/TC 通知不能重复拷贝。 */
    defer_dma_callbacks = true;
    dma_receive(input, 17U, false);
    defer_dma_callbacks = false;
    HAL_UARTEx_RxEventCallback(&huart1, dma_position == 0U ? dma_size : dma_position);
    HAL_UARTEx_RxEventCallback(&huart1, dma_size / 2U);
    HAL_UARTEx_RxEventCallback(&huart1, dma_size);
    for (unsigned i = 0U; i < 17U; ++i) {
        assert(uart_read_byte(&huart1, &byte) == RB_OK && byte == input[i]);
    }
    assert(uart_read_byte(&huart1, &byte) == RB_EMPTY);
    assert(uart_get_stats(&huart1, &after) == HAL_OK);
    assert(after.rx_bytes - before.rx_bytes == 12817U);
    assert(after.rx_overflows == before.rx_overflows && dma_starts == starts);
    /* 非法 NDTR 必须报告错误并恢复，不能越界读取。 */
    rx_dma.counter = dma_size + 1U;
    HAL_UARTEx_RxEventCallback(&huart1, 1U);
    assert(uart_read_byte(&huart1, &byte) == RB_NOT_READY);
    assert(uart_poll(&huart1, &broken) == HAL_OK && broken);
    assert(dma_starts == starts + 1U);
    /* 已屏蔽中断的调用者，回调结束后也不能被擅自开中断。 */
    primask = 1U;
    HAL_UARTEx_RxEventCallback(&huart1, dma_size);
    assert(primask == 1U);
    primask = 0U;
    puts("PASS DMA: 12800-byte continuous stream, wrap, duplicate/stale events, invalid NDTR, recovery, no rearm");
}

static void check_uart_isolation(void)
{
    static UART_HandleTypeDef other = {.Init = {.BaudRate = 9600U}};
    static UART_HandleTypeDef third;
    uart_stats_t before;
    uart_stats_t after;
    uint8_t byte = 0U;
    bool broken = false;
    assert(uart_rx_init_it(NULL) == HAL_ERROR);
    assert(uart_rx_init_it(&other) == HAL_OK);
    assert(uart_rx_init_it(&other) == HAL_BUSY);
    assert(uart_rx_init_it(&third) == HAL_ERROR);
    assert(uart_get_stats(&huart1, &before) == HAL_OK);
    assert(uart_get_stats(NULL, &after) == HAL_ERROR);
    assert(uart_read_byte(&third, &byte) == RB_NOT_READY);
    assert(uart_read_byte(&other, NULL) == RB_INVALID_ARGUMENT);
    assert(uart_transmit(&other, NULL, 1U) == HAL_ERROR);
    primask = 1U;
    *other_rx_target = 0xA7U;
    other.RxState = HAL_UART_STATE_READY;
    HAL_UART_RxCpltCallback(&other);
    assert(primask == 1U);
    assert(uart_read_byte(&other, &byte) == RB_OK && byte == 0xA7U);
    assert(primask == 1U);
    assert(uart_read_byte(&other, &byte) == RB_EMPTY);
    assert(primask == 1U);
    primask = 0U;
    assert(uart_poll(&other, &broken) == HAL_OK && !broken);
    assert(uart_get_stats(&huart1, &after) == HAL_OK);
    assert(memcmp(&before, &after, sizeof(before)) == 0);
    assert(uart_get_stats(&other, &after) == HAL_OK && after.rx_bytes == 1U);
    puts("PASS UART isolation: independent ports, invalid handles, registration limits, PRIMASK restoration");
}

int main(void)
{
    check_ringbuffer();
    check_parser();
    check_oled_no_data();
    check_application();
    check_dma_transport();
    check_uart_isolation();
    check_oled();
    check_tft();
    return 0;
}
