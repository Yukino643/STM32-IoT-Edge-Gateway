#include "tft_app.h"

#define TFT_RETRY_MS 1000U
#define LVGL_BUFFER_LINES 16U
#define ANIMATION_PERIOD_MS 16U
#define ANIMATION_CYCLE_MS 1056U
#define RADAR_CENTER_X 64
#define RADAR_CENTER_Y 75
#define RADAR_RADIUS 48
#define AURORA_POINT_COUNT 9U

/* 单缓冲由 TFT 任务独占；同步写屏完成后才释放缓冲区。
 * 不能依赖后续 scheduler tick 完成当前发送，否则 LVGL 等待缓冲区时会死锁。
 * 独立 DMA/ISR 完成通知可支持异步，但本驱动仍使用同步 SPI。 */

static const int8_t sine_q7[32] = {
    0, 25, 49, 71, 90, 106, 117, 125,
    127, 125, 117, 106, 90, 71, 49, 25,
    0, -25, -49, -71, -90, -106, -117, -125,
    -127, -125, -117, -106, -90, -71, -49, -25
};

static uint16_t draw_buffer[TFT_WIDTH * LVGL_BUFFER_LINES];
static lv_display_t *display;
static lv_timer_t *animation_timer;
static lv_obj_t *scene_title;
static lv_obj_t *orbit_planets[2];
static lv_obj_t *aurora_lines[3];
static lv_obj_t *radar_sweep;
static lv_obj_t *radar_blips[3];
static lv_point_precise_t aurora_points[3][AURORA_POINT_COUNT];
static lv_point_precise_t radar_points[2];
static uint32_t retry_since;
static uint32_t errors;
static uint32_t frames;
/* 与动画回调次数分开：仅成功送完一次刷新最后一块才累计 completed_frames。 */
static uint32_t completed_frames;
static uint32_t max_render_ms;
static uint32_t animation_started;
static uint16_t animation_phase;
static uint8_t animation;
static uint8_t requested_animation;
static TaskHandle_t tft_task_handle;
static HAL_StatusTypeDef last_status = HAL_BUSY;
static bool lvgl_ready;
static bool screen_ready;
static bool retry_required;
static bool backlight_pending;

static int16_t sine_at(uint16_t phase)
{
    /* 32 点波形分成 256 个相位，线性插值减小高帧率下的位置跳变。 */
    uint16_t index = (uint16_t)((phase >> 3U) & 31U);
    int32_t first = sine_q7[index];
    int32_t second = sine_q7[(index + 1U) & 31U];
    return (int16_t)(first + (second - first) * (int32_t)(phase & 7U) / 8);
}

static void clear_scene_refs(void)
{
    scene_title = NULL;
    orbit_planets[0] = NULL;
    orbit_planets[1] = NULL;
    for (unsigned i = 0U; i < 3U; ++i) {
        aurora_lines[i] = NULL;
        radar_blips[i] = NULL;
    }
    radar_sweep = NULL;
}

static lv_obj_t *create_shape(lv_obj_t *parent, int32_t x, int32_t y,
                              int32_t width, int32_t height,
                              uint32_t fill_color, uint32_t border_color,
                              int32_t border_width, int32_t radius)
{
    lv_obj_t *obj = lv_obj_create(parent);
    if (obj == NULL) {
        return NULL;
    }

    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, width, height);
    lv_obj_set_style_bg_color(obj, lv_color_hex(fill_color), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(obj, fill_color == 0U ? LV_OPA_TRANSP : LV_OPA_COVER,
                            LV_PART_MAIN);
    lv_obj_set_style_border_color(obj, lv_color_hex(border_color), LV_PART_MAIN);
    lv_obj_set_style_border_opa(obj, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(obj, border_width, LV_PART_MAIN);
    lv_obj_set_style_radius(obj, radius, LV_PART_MAIN);
    lv_obj_set_style_pad_all(obj, 0, LV_PART_MAIN);
    lv_obj_set_scrollable(obj, false);
    return obj;
}

static lv_obj_t *create_dot(lv_obj_t *parent, int32_t x, int32_t y,
                            int32_t size, uint32_t color)
{
    return create_shape(parent, x, y, size, size, color, 0U, 0, LV_RADIUS_CIRCLE);
}

static lv_obj_t *create_label(lv_obj_t *parent, const char *text, int32_t y)
{
    lv_obj_t *label = lv_label_create(parent);
    if (label == NULL) {
        return NULL;
    }

    lv_label_set_text_static(label, text);
    lv_obj_set_pos(label, 7, y);
    lv_obj_set_style_text_color(label, lv_color_hex(0xC9F4FF), LV_PART_MAIN);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, LV_PART_MAIN);
    return label;
}

static bool create_orbit_scene(lv_obj_t *screen)
{
    if (create_shape(screen, 17, 24, 94, 94, 0U, 0x197B9A, 1, LV_RADIUS_CIRCLE) == NULL ||
        create_shape(screen, 31, 38, 66, 66, 0U, 0x17516F, 1, LV_RADIUS_CIRCLE) == NULL ||
        create_shape(screen, 52, 59, 24, 24, 0xFFBE55, 0xFFE5A8, 1, LV_RADIUS_CIRCLE) == NULL) {
        return false;
    }

    orbit_planets[0] = create_dot(screen, 96, 61, 9, 0x55E4D2);
    orbit_planets[1] = create_dot(screen, 48, 89, 6, 0xF386C6);
    return orbit_planets[0] != NULL && orbit_planets[1] != NULL;
}

static bool create_aurora_scene(lv_obj_t *screen)
{
    static const uint32_t colors[3] = {0x35F0CB, 0x48BDF2, 0xCD7CFF};
    for (unsigned layer = 0U; layer < 3U; ++layer) {
        for (unsigned point = 0U; point < AURORA_POINT_COUNT; ++point) {
            aurora_points[layer][point].x = (int32_t)(point * 14U);
            aurora_points[layer][point].y = (int32_t)(22U + layer * 9U);
        }
        aurora_lines[layer] = lv_line_create(screen);
        if (aurora_lines[layer] == NULL) {
            return false;
        }
        lv_line_set_points(aurora_lines[layer], aurora_points[layer], AURORA_POINT_COUNT);
        lv_obj_set_pos(aurora_lines[layer], 8, (int32_t)(36U + layer * 10U));
        lv_obj_set_style_line_width(aurora_lines[layer], (int32_t)(4U - layer), LV_PART_MAIN);
        lv_obj_set_style_line_color(aurora_lines[layer], lv_color_hex(colors[layer]), LV_PART_MAIN);
        lv_obj_set_style_line_opa(aurora_lines[layer], (lv_opa_t)(LV_OPA_80 - layer * 16U),
                                  LV_PART_MAIN);
        lv_obj_set_style_line_rounded(aurora_lines[layer], true, LV_PART_MAIN);
    }
    return true;
}

static bool create_radar_scene(lv_obj_t *screen)
{
    /* 外圈范围 x=16..111、y=27..122，给标题和屏幕底边留下余量。 */
    if (create_shape(screen, RADAR_CENTER_X - RADAR_RADIUS,
                     RADAR_CENTER_Y - RADAR_RADIUS, 96, 96,
                     0U, 0x2B8B7D, 1, LV_RADIUS_CIRCLE) == NULL ||
        create_shape(screen, RADAR_CENTER_X - 36, RADAR_CENTER_Y - 36,
                     72, 72, 0U, 0x23685F, 1, LV_RADIUS_CIRCLE) == NULL ||
        create_shape(screen, RADAR_CENTER_X - 24, RADAR_CENTER_Y - 24,
                     48, 48, 0U, 0x1B514B, 1, LV_RADIUS_CIRCLE) == NULL) {
        return false;
    }

    radar_sweep = lv_line_create(screen);
    if (radar_sweep == NULL) {
        return false;
    }
    radar_points[0].x = RADAR_RADIUS;
    radar_points[0].y = RADAR_RADIUS;
    radar_points[1].x = RADAR_RADIUS + 43;
    radar_points[1].y = RADAR_RADIUS;
    lv_line_set_points(radar_sweep, radar_points, 2U);
    lv_obj_set_pos(radar_sweep, RADAR_CENTER_X - RADAR_RADIUS,
                   RADAR_CENTER_Y - RADAR_RADIUS);
    lv_obj_set_style_line_width(radar_sweep, 2, LV_PART_MAIN);
    lv_obj_set_style_line_color(radar_sweep, lv_color_hex(0x6CFFD7), LV_PART_MAIN);
    lv_obj_set_style_line_opa(radar_sweep, LV_OPA_COVER, LV_PART_MAIN);

    radar_blips[0] = create_dot(screen, 75, 51, 5, 0xA6FFE0);
    radar_blips[1] = create_dot(screen, 44, 79, 4, 0x80EFC4);
    radar_blips[2] = create_dot(screen, 83, 94, 3, 0x55CFAF);
    return radar_blips[0] != NULL && radar_blips[1] != NULL && radar_blips[2] != NULL;
}

static bool build_scene(uint8_t scene)
{
    lv_obj_t *screen = lv_screen_active();
    if (screen == NULL) {
        return false;
    }

    lv_obj_clean(screen);
    clear_scene_refs();
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x07121F), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_scrollable(screen, false);

    static const char *const titles[3] = {"01 ORBIT", "02 AURORA", "03 RADAR"};
    scene_title = create_label(screen, titles[scene], 5);
    if (scene_title == NULL) {
        return false;
    }

    switch (scene) {
    case 0U:
        return create_orbit_scene(screen);
    case 1U:
        return create_aurora_scene(screen);
    default:
        return create_radar_scene(screen);
    }
}

static void animation_tick(lv_timer_t *timer)
{
    LV_UNUSED(timer);
    /* 无符号差值支持 HAL tick 回绕；刷新忙时跳到当前相位，不补跑旧帧。
     * 保持原先约 1.056 秒的基础周期，提升帧率不会使动画速度翻倍。 */
    uint32_t elapsed = (uint32_t)(HAL_GetTick() - animation_started);
    animation_phase = (uint16_t)((elapsed % ANIMATION_CYCLE_MS) * 256U /
                                  ANIMATION_CYCLE_MS);
    ++frames;

    if (animation == 0U) {
        int16_t sx = sine_at(animation_phase);
        int16_t sy = sine_at((uint16_t)(animation_phase + 64U));
        int16_t sx2 = sine_at((uint16_t)(animation_phase * 2U + 64U));
        int16_t sy2 = sine_at((uint16_t)(animation_phase * 2U + 128U));
        if (orbit_planets[0] != NULL) {
            lv_obj_set_pos(orbit_planets[0], 60 + sx * 37 / 127, 64 + sy * 37 / 127);
        }
        if (orbit_planets[1] != NULL) {
            lv_obj_set_pos(orbit_planets[1], 61 + sx2 * 24 / 127, 65 + sy2 * 24 / 127);
        }
    } else if (animation == 1U) {
        for (unsigned layer = 0U; layer < 3U; ++layer) {
            for (unsigned point = 0U; point < AURORA_POINT_COUNT; ++point) {
                uint16_t phase = (uint16_t)(animation_phase + point * 24U + layer * 72U);
                aurora_points[layer][point].y = 22 + (int32_t)layer * 9 +
                    sine_at(phase) * (int32_t)(7U + layer * 2U) / 127;
            }
            if (aurora_lines[layer] != NULL) {
                lv_line_set_points(aurora_lines[layer], aurora_points[layer], AURORA_POINT_COUNT);
            }
        }
    } else {
        int16_t dx = sine_at((uint16_t)(animation_phase + 64U));
        int16_t dy = sine_at(animation_phase);
        radar_points[1].x = RADAR_RADIUS + dx * 43 / 127;
        radar_points[1].y = RADAR_RADIUS + dy * 43 / 127;
        if (radar_sweep != NULL) {
            lv_line_set_points(radar_sweep, radar_points, 2U);
        }
        for (unsigned i = 0U; i < 3U; ++i) {
            uint16_t phase = (uint16_t)(animation_phase * (i + 1U) + i * 88U);
            int32_t half_size = (int32_t)(5U - i) / 2;
            int32_t x = RADAR_CENTER_X - half_size +
                sine_at((uint16_t)(phase + 64U)) * (int32_t)(18U + i * 10U) / 127;
            int32_t y = RADAR_CENTER_Y - half_size +
                sine_at(phase) * (int32_t)(18U + i * 8U) / 127;
            if (radar_blips[i] != NULL) {
                lv_obj_set_pos(radar_blips[i], x, y);
            }
        }
    }
}

static void record_failure(HAL_StatusTypeDef status, uint32_t now);

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *pixels)
{
    /* 失败路径同样要通知 LVGL，否则它会一直等这一块发送完成。 */
    if (area == NULL || pixels == NULL || area->x1 < 0 || area->y1 < 0 ||
        area->x2 >= (int32_t)TFT_WIDTH || area->y2 >= (int32_t)TFT_HEIGHT ||
        area->x2 < area->x1 || area->y2 < area->y1) {
        ++errors;
        last_status = HAL_ERROR;
        lv_display_flush_ready(disp);
        return;
    }
    /* 屏幕正在复位或等待重试：丢弃本帧，tft_spi_init 成功后整屏重新失效。 */
    if (!screen_ready) {
        lv_display_flush_ready(disp);
        return;
    }

    uint16_t width = (uint16_t)(area->x2 - area->x1 + 1);
    uint16_t height = (uint16_t)(area->y2 - area->y1 + 1);
    const uint16_t *row_pixels = (const uint16_t *)pixels;
    uint32_t now = HAL_GetTick();
    HAL_StatusTypeDef status = HAL_OK;

    /* 驱动内部转换区只有 TFT_AREA_MAX_ROWS 行，按块同步写完整个刷新区。 */
    for (uint16_t row = 0U; row < height; row = (uint16_t)(row + TFT_AREA_MAX_ROWS)) {
        uint16_t rows = (uint16_t)(height - row);
        if (rows > TFT_AREA_MAX_ROWS) {
            rows = TFT_AREA_MAX_ROWS;
        }
        status = tft_spi_write_area_rows((uint16_t)area->x1, (uint16_t)(area->y1 + row),
                                         (uint16_t)area->x2,
                                         row_pixels + (size_t)row * width, width, rows);
        if (status != HAL_OK) {
            break;
        }
    }

    if (status == HAL_OK && backlight_pending) {
        status = tft_spi_backlight(true);
        if (status == HAL_OK) {
            backlight_pending = false;
        }
    }
    if (status == HAL_OK) {
        last_status = HAL_OK;
        if (lv_display_flush_is_last(disp)) {
            ++completed_frames;
        }
    } else {
        record_failure(status, now);
    }
    lv_display_flush_ready(disp);
}

static void record_failure(HAL_StatusTypeDef status, uint32_t now)
{
    ++errors;
    last_status = status;
    retry_since = now;
    retry_required = true;
    screen_ready = false;
    backlight_pending = true;
}

static bool lvgl_port_init(void)
{
    lv_init();
    lv_tick_set_cb(HAL_GetTick);

    display = lv_display_create(TFT_WIDTH, TFT_HEIGHT);
    if (display == NULL) {
        return false;
    }
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(display, flush_cb);
    lv_display_set_buffers(display, draw_buffer, NULL, sizeof(draw_buffer),
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_timer_t *refresh_timer = lv_display_get_refr_timer(display);
    if (refresh_timer == NULL) {
        return false;
    }
    lv_timer_set_period(refresh_timer, ANIMATION_PERIOD_MS);

    if (!build_scene(0U)) {
        return false;
    }
    animation_timer = lv_timer_create(animation_tick, ANIMATION_PERIOD_MS, NULL);
    return animation_timer != NULL;
}

void tft_app_init(void)
{
    errors = 0U;
    frames = 0U;
    completed_frames = 0U;
    max_render_ms = 0U;
    animation_started = HAL_GetTick();
    animation_phase = 0U;
    animation = 0U;
    requested_animation = 0U;
    screen_ready = false;
    retry_required = false;
    backlight_pending = true;
    lvgl_ready = lvgl_port_init();
    if (!lvgl_ready) {
        ++errors;
        last_status = HAL_ERROR;
        return;
    }

    HAL_StatusTypeDef status = tft_spi_init();
    last_status = status == HAL_OK ? HAL_BUSY : status;
    if (status != HAL_OK) {
        record_failure(status, HAL_GetTick());
    }
}

void tft_app_bind_task(TaskHandle_t task)
{
    configASSERT(task != NULL);
    tft_task_handle = task;
}

void tft_app_next_animation(void)
{
    /* 按键只增加通知计数，LVGL 仍由 TFT 任务操作。 */
    configASSERT(tft_task_handle != NULL);
    if (xTaskNotifyGive(tft_task_handle) != pdPASS) {
        Error_Handler();
    }
}

uint32_t tft_app_get_errors(void) { return errors; }
uint32_t tft_app_get_frames(void) { return frames; }
HAL_StatusTypeDef tft_app_get_status(void) { return last_status; }
uint32_t tft_app_get_completed_frames(void) { return completed_frames; }
uint32_t tft_app_get_max_render_ms(void) { return max_render_ms; }

void tft_task(void)
{
    if (!lvgl_ready) {
        return;
    }

    uint32_t now = HAL_GetTick();
    if (retry_required) {
        if ((uint32_t)(now - retry_since) < TFT_RETRY_MS) {
            return;
        }
        HAL_StatusTypeDef status = tft_spi_init();
        if (status != HAL_OK) {
            record_failure(status, now);
            return;
        }
        retry_required = false;
        screen_ready = false;
        last_status = HAL_BUSY;
        return;
    }

    if (!screen_ready) {
        HAL_StatusTypeDef status = tft_spi_poll();
        if (status == HAL_BUSY) {
            last_status = HAL_BUSY;
            return;
        }
        if (status != HAL_OK) {
            record_failure(status, now);
            return;
        }
        screen_ready = true;
        lv_obj_invalidate(lv_screen_active());
    }

    if (requested_animation != animation) {
        animation = requested_animation;
        animation_phase = 0U;
        animation_started = now;
        if (!build_scene(animation)) {
            record_failure(HAL_ERROR, now);
            return;
        }
        lv_obj_invalidate(lv_screen_active());
    }

    /* 同步发送完成再归还 LVGL 缓冲区；不在任务中忙等下一帧。 */
    uint32_t render_started = HAL_GetTick();
    (void)lv_timer_handler();
    uint32_t duration = (uint32_t)(HAL_GetTick() - render_started);
    if (duration > max_render_ms) {
        max_render_ms = duration;
    }
}

void tft_rtos_task(void *pvParameters)
{
    (void)pvParameters;

    const TickType_t period = pdMS_TO_TICKS(2U);
    TickType_t last_wake = xTaskGetTickCount();

    configASSERT(period > 0U);

    for (;;) {
        /* 取走累计按下次数，同时保留原来的周期刷新。 */
        const uint32_t presses = ulTaskNotifyTake(pdTRUE, 0U);
        requested_animation = (uint8_t)((requested_animation + presses % 3U) % 3U);
        tft_task();

        /* 超期时阻塞至少一个 tick，避免连续补跑占满 CPU。 */
        if (xTaskDelayUntil(&last_wake, period) == pdFALSE) {
            last_wake = xTaskGetTickCount();
            vTaskDelay(1U);
        }
    }
}


