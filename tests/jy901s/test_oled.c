#include "oled_app.h"
#include "oled_font.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

void test_tft_set_tick(uint32_t);
void test_tft_feed_angles(void);
void test_tft_complete_tx(void);
void test_oled_feed_angles(int, int, int);

I2C_HandleTypeDef hi2c2 = {.enabled = 1U};
static const uint8_t *pending;
static uint8_t snapshot[OLED_FRAME_BYTES + 1U];
static uint16_t pending_size;
static uint32_t started, duration;
static bool stall, nack, fail_start, fail_init;
static bool panel_on;
static uint8_t gram[OLED_FRAME_BYTES];
static uint8_t column0, column1 = 127U, page0, page1 = 7U;
static unsigned packets, full_frames, data_size, reinits;

uint32_t HAL_I2C_GetState(I2C_HandleTypeDef *h) { return h->State; }
void test_oled_disable(I2C_HandleTypeDef *h)
{
    assert(h == &hi2c2);
    h->enabled = 0U;
    h->busy = 0U;
    pending = NULL;
}
HAL_StatusTypeDef HAL_I2C_DeInit(I2C_HandleTypeDef *h)
{
    test_oled_disable(h);
    return HAL_OK;
}
HAL_StatusTypeDef HAL_I2C_Init(I2C_HandleTypeDef *h)
{
    ++reinits;
    if (fail_init) { return HAL_ERROR; }
    h->State = HAL_I2C_STATE_READY;
    h->ErrorCode = HAL_I2C_ERROR_NONE;
    h->enabled = 1U;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_I2C_Master_Transmit_IT(I2C_HandleTypeDef *h, uint16_t address,
                                           uint8_t *data, uint16_t size)
{
    assert(h == &hi2c2 && address == 0x78U && __get_PRIMASK() == 0U);
    assert(pending == NULL && !h->busy && h->State == HAL_I2C_STATE_READY);
    assert(data != NULL && size > 0U && size <= sizeof(snapshot));
    if (fail_start) { h->ErrorCode = HAL_I2C_ERROR_AF; return HAL_ERROR; }
    h->enabled = 1U;
    h->State = HAL_I2C_STATE_BUSY_TX;
    h->busy = 1U;
    pending = data;
    pending_size = size;
    memcpy(snapshot, data, size);
    started = HAL_GetTick();
    /* 400kHz，含地址及每字节ACK。向上取整为毫秒，不假装同步完成。 */
    duration = (((uint32_t)size + 1U) * 9U * 1000U + 399999U) / 400000U;
    ++packets;
    return HAL_OK;
}

void test_oled_step(void)
{
    if (pending == NULL) { return; }
    assert(memcmp(pending, snapshot, pending_size) == 0); /* 异步生命周期 */
    if (stall || (uint32_t)(HAL_GetTick() - started) < duration) { return; }
    hi2c2.busy = 0U;
    hi2c2.State = HAL_I2C_STATE_READY;
    pending = NULL;
    if (nack) {
        nack = false;
        hi2c2.ErrorCode = HAL_I2C_ERROR_AF;
        HAL_I2C_ErrorCallback(&hi2c2);
        return;
    }
    if (snapshot[0] == 0x40U) {
        unsigned width = (unsigned)column1 - column0 + 1U;
        unsigned height = (unsigned)page1 - page0 + 1U;
        assert(pending_size == 1U + width * height);
        unsigned offset = 1U;
        for (unsigned page = page0; page <= page1; ++page) {
            memcpy(gram + page * OLED_WIDTH + column0, snapshot + offset, width);
            offset += width;
        }
        data_size = pending_size - 1U;
        if (data_size == OLED_FRAME_BYTES) { ++full_frames; }
    } else {
        assert(snapshot[0] == 0x00U);
        if (snapshot[1] == 0x21U) {
            assert(pending_size == 7U && snapshot[4] == 0x22U);
            column0 = snapshot[2]; column1 = snapshot[3];
            page0 = snapshot[5]; page1 = snapshot[6];
            assert(column0 <= column1 && column1 < 128U && page0 <= page1 && page1 < 8U);
        } else if (snapshot[1] == 0xAFU) {
            assert(full_frames > 0U); /* 开屏前已初始化全部GDDRAM */
            panel_on = true;
        } else {
            assert(snapshot[1] == 0xAEU && pending_size == 25U);
            /* SSD1315手册DB仅允许[5:4]，20h为复位电压；20h/00h水平寻址。 */
            assert(snapshot[18] == 0xDBU && snapshot[19] == 0x20U);
            assert(snapshot[20] == 0x20U && snapshot[21] == 0x00U);
            panel_on = false;
        }
    }
    HAL_I2C_MasterTxCpltCallback(&hi2c2);
}

static void advance(unsigned ms, bool app)
{
    while (ms-- != 0U) {
        test_tft_set_tick(HAL_GetTick() + 1U);
        test_oled_step();
        if (app) { oled_task(); }
        else { HAL_StatusTypeDef s = oled_poll(); assert(s == HAL_OK || s == HAL_BUSY); }
    }
}

static void assert_text(unsigned x, unsigned page, const char *text, unsigned height)
{
    for (unsigned i = 0U; text[i] != '\0'; ++i) {
        unsigned index = (unsigned char)text[i] - 32U;
        unsigned width = height == 8U ? 6U : 8U;
        const uint8_t *font = height == 8U ? oled_asc2_0806[index] : oled_asc2_1608[index];
        assert(memcmp(gram + page * 128U + x + i * width, font, width) == 0);
        if (height == 16U) {
            assert(memcmp(gram + (page + 1U) * 128U + x + i * width, font + width, width) == 0);
        }
    }
}

static void dump_oled(void)
{
    const char *dir = getenv("F407_PREVIEW_DIR");
    if (dir == NULL) { return; }
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/oled.pgm", dir);
    assert(n > 0 && (size_t)n < sizeof(path));
    FILE *out = fopen(path, "wb");
    assert(out != NULL);
    fprintf(out, "P5\n128 64\n255\n");
    for (unsigned y = 0U; y < 64U; ++y) {
        for (unsigned x = 0U; x < 128U; ++x) {
            fputc((gram[y / 8U * 128U + x] & (1U << (y % 8U))) != 0U ? 255 : 0, out);
        }
    }
    assert(fclose(out) == 0);
}

void check_oled_no_data(void)
{
    uint32_t saved_tick = HAL_GetTick();
    oled_app_init();
    advance(160U, true);
    assert(panel_on && oled_app_get_status() == HAL_OK);
    assert_text(0U, 0U, "JY901S | NO DATA", 8U);
    test_tft_set_tick(saved_tick);
    puts("PASS OLED startup: NO DATA before first valid angle");
}

void check_oled(void)
{
    /* 先排空上一调度器用例提交的异步帧，再切换测试时钟。 */
    advance(40U, false);
    uint32_t initial_frames = oled_get_frames();
    unsigned initial_full = full_frames;
    test_tft_set_tick(UINT32_MAX - 50U);
    assert(oled_init() == HAL_OK);
    assert(oled_init() == HAL_BUSY);
    advance(110U, false);
    assert(oled_status() == HAL_OK);
    assert(oled_clear() == HAL_OK);
    assert(oled_text(0U, 2U, "Roll + 22.50", 16U) == HAL_OK);
    assert(oled_text(127U, 0U, "x", 8U) == HAL_ERROR);
    assert(oled_text(0U, 7U, "x", 16U) == HAL_ERROR);
    assert(oled_text(0U, 0U, NULL, 8U) == HAL_ERROR);
    assert(oled_text(0U, 0U, "\x01", 8U) == HAL_ERROR);
    assert(oled_present() == HAL_OK);
    assert(oled_clear() == HAL_BUSY && oled_text(0U, 0U, "bad", 8U) == HAL_BUSY);
    advance(35U, false);
    assert(panel_on && full_frames == initial_full + 1U && oled_get_frames() == initial_frames + 1U);
    assert_text(0U, 2U, "Roll + 22.50", 16U);
    unsigned before = packets;
    assert(oled_present() == HAL_OK);
    advance(30U, false);
    assert(packets == before); /* 静止画面不浪费带宽 */
    assert(oled_text(0U, 2U, "Roll + 23.50", 16U) == HAL_OK);
    assert(oled_present() == HAL_OK);
    advance(15U, false);
    assert(data_size < 32U && oled_get_frames() == initial_frames + 2U);
    assert_text(0U, 2U, "Roll + 23.50", 16U);

    /* 其它I2C实例的回调不得推进本屏状态。 */
    I2C_HandleTypeDef other = {0};
    other.ErrorCode = HAL_I2C_ERROR_AF;
    HAL_I2C_ErrorCallback(&other);
    HAL_I2C_MasterTxCpltCallback(&other);
    assert(oled_poll() == HAL_OK);

    nack = true;
    assert(oled_text(0U, 2U, "Roll + 24.50", 16U) == HAL_OK);
    assert(oled_present() == HAL_OK);
    test_tft_set_tick(HAL_GetTick() + 1U);
    assert(oled_poll() == HAL_BUSY);
    test_tft_set_tick(HAL_GetTick() + 1U);
    test_oled_step();
    assert(oled_poll() == HAL_ERROR && oled_get_errors() == 1U);
    assert(oled_get_last_hal_error() == HAL_I2C_ERROR_AF && !hi2c2.enabled);
    assert(oled_init() == HAL_OK);
    advance(110U, false);
    assert(oled_status() == HAL_OK);

    /* HAL入口失败必须向上传递，不能假装已发送。 */
    fail_start = true;
    assert(oled_text(0U, 0U, "x", 8U) == HAL_OK);
    assert(oled_present() == HAL_OK);
    assert(oled_poll() == HAL_ERROR);
    fail_start = false;
    assert(oled_init() == HAL_OK);
    advance(110U, false);
    /* 总线持续BUSY时不进入HAL的忙等路径，50ms报告超时。 */
    hi2c2.busy = 1U;
    assert(oled_present() == HAL_OK);
    before = packets;
    for (unsigned i = 0U; i < 51U; ++i) {
        test_tft_set_tick(HAL_GetTick() + 1U);
        HAL_StatusTypeDef s = oled_poll();
        assert(s == HAL_BUSY || s == HAL_TIMEOUT);
    }
    assert(packets == before && oled_status() == HAL_TIMEOUT);
    assert((oled_get_last_hal_error() & HAL_I2C_ERROR_TIMEOUT) != 0U);

    /* 丢失完成中断后停止引用TX快照；1s重试恢复，不阻塞调用者。 */
    oled_app_init();
    stall = true;
    advance(180U, true);
    assert(oled_app_get_status() == HAL_TIMEOUT && oled_app_get_errors() == 1U);
    assert(pending == NULL);
    unsigned init_before = reinits;
    stall = false;
    advance(800U, true);
    assert(reinits == init_before);
    advance(500U, true);
    assert(oled_app_get_status() == HAL_OK && panel_on && reinits == init_before + 1U);
    advance(30U, true);
    assert_text(0U, 0U, "JY901S | STALE  deg", 8U);
    test_tft_feed_angles(); jy901s_task();
    advance(40U, true);
    assert_text(0U, 0U, "JY901S | LIVE   deg", 8U);
    assert_text(0U, 2U, "Roll  + 22.50", 16U);
    assert_text(0U, 4U, "Pitch - 45.00", 16U);
    assert_text(0U, 6U, "Yaw   + 90.00", 16U);
    dump_oled();
    before = packets;
    advance(100U, true);
    assert(packets == before);
    /* 数字持续变化时测量异步I2C模型的刷新吞吐；不能替代板上时序测试。 */
    uint32_t frame_before = oled_get_frames();
    for (unsigned i = 0U; i < 1000U; ++i) {
        test_tft_set_tick(HAL_GetTick() + 1U);
        if (i % 20U == 0U) {
            test_oled_feed_angles(4000 + (int)i, -8000 - (int)i, 16000 + (int)i);
            jy901s_task();
        }
        test_oled_step();
        oled_task();
    }
    uint32_t measured = oled_get_frames() - frame_before;
    assert(measured >= 48U && measured <= 51U);
    printf("PASS OLED throughput: %lu completed changing frames/1000ms (400kHz host model)\n",
           (unsigned long)measured);
    advance(40U, true);
    /* 恢复控制器自身失败也需要可诊断。 */
    nack = true;
    assert(oled_status() == HAL_OK);
    assert(oled_text(0U, 0U, "fault", 8U) == HAL_OK);
    assert(oled_present() == HAL_OK);
    advance(5U, true);
    fail_init = true;
    advance(1100U, true);
    assert(oled_app_get_status() == HAL_ERROR);
    fail_init = false;
    advance(1250U, true);
    assert(oled_app_get_status() == HAL_OK);
    puts("PASS OLED: 400kHz async model, init, bounds, rollover, stable TX, dirty window, no-change skip");
    puts("PASS OLED failures: NACK/start error/BUSY/lost IRQ, error propagation, bounded retry, LIVE/STALE");
}
