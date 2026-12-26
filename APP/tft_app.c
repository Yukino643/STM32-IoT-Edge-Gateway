#include "tft_app.h"
#include "dtu_app.h"
#include "environment_app.h"
#include "rs485_app.h"
#include "ili9341.h"
#include "queue.h"
#include "uart_app.h"
#include "xpt2046.h"

#ifdef GATEWAY_OTA_AB
#include "../ota/flash_layout.h"
#endif

#define TFT_RETRY_MS 1000U
#define LVGL_BUFFER_LINES 12U
#define KEY_QUEUE_DEPTH 12U
#define ANIMATION_PERIOD_MS 16U
#define ANIMATION_CYCLE_MS 1056U
#define DASHBOARD_PERIOD_MS 200U
#define TOUCH_PERIOD_MS 20U
#define CAL_MARK_SIZE 17
#define CAL_ERROR_PX 20
#define CAL_MIN_DETERMINANT 500000
#define RADAR_CENTER_X 64
#define RADAR_CENTER_Y 75
#define RADAR_RADIUS 48
#define AURORA_POINT_COUNT 9U

static const int8_t sine_q7[32] = {
    0, 25, 49, 71, 90, 106, 117, 125,
    127, 125, 117, 106, 90, 71, 49, 25,
    0, -25, -49, -71, -90, -106, -117, -125,
    -127, -125, -117, -106, -90, -71, -49, -25
};

enum {
    SCENE_UPLINK,
    SCENE_DASHBOARD,
    SCENE_ORBIT,
    SCENE_AURORA,
    SCENE_RADAR,
    SCENE_FIRMWARE,
    SCENE_COUNT
};

static const char *const scene_titles[SCENE_COUNT] = {
    "4G UPLINK", "LIVE READINGS", "01 ORBIT", "02 AURORA", "03 RADAR", "FIRMWARE"
};

enum {
    ROW_TEMPERATURE,
    ROW_HUMIDITY,
    ROW_PRESSURE,
    ROW_MODBUS,
    ROW_COUNT
};

typedef struct {
    lv_obj_t *readings[ROW_COUNT];
    lv_obj_t *page_control_text;
    lv_obj_t *orbit_planets[2];
    lv_obj_t *aurora_lines[3];
    lv_obj_t *radar_sweep;
    lv_obj_t *radar_blips[3];
} scene_refs_t;

typedef struct {
    lv_obj_t *card;
    lv_obj_t *stamp;
    lv_obj_t *values[3];
} report_card_t;

/* While DMA sends one stripe, LVGL can render the next. */
_Alignas(LV_DRAW_BUF_ALIGN) static uint16_t draw_buffer[2][ILI9341_WIDTH * LVGL_BUFFER_LINES];
static StaticQueue_t key_queue_storage;
static uint8_t key_queue_items[KEY_QUEUE_DEPTH * sizeof(tft_key_t)];
static QueueHandle_t key_queue;
static lv_display_t *display;
static lv_indev_t *touch_input;
static lv_timer_t *animation_timer;
static scene_refs_t active_scene;
static char dashboard_text[ROW_COUNT][24];
static report_card_t report_cards[DTU_REPORT_COUNT];
static lv_obj_t *report_waiting;
static uint32_t shown_report;
static unsigned next_card;
static lv_point_precise_t aurora_points[3][AURORA_POINT_COUNT];
static lv_point_precise_t radar_points[2];
static uint32_t retry_since;
static uint32_t scene_retry_since;
static uint32_t dashboard_updated;
static uint32_t errors;
static uint32_t frames;
/* 与动画回调次数分开：仅成功送完一次刷新最后一块才累计 completed_frames。 */
static volatile uint32_t completed_frames;
static uint32_t max_render_ms;
static uint32_t animation_started;
static uint16_t animation_phase;
static uint8_t animation;
static uint8_t requested_animation;
static lv_obj_t *page_menu;
static lv_obj_t *menu_rows[SCENE_COUNT];
static uint8_t menu_selection;
static volatile HAL_StatusTypeDef last_status = HAL_BUSY;
static bool lvgl_ready;
static bool screen_ready;
static bool retry_required;
static bool backlight_pending;
static bool flush_pending;
static bool scene_retry_required;
static bool touch_available;
static bool touch_pressed;
static lv_point_t touch_point;
static uint32_t touch_polled;

static const lv_point_t calibration_targets[] = {{28, 24}, {291, 24}, {28, 215}, {291, 215}};
static xpt2046_point_t calibration_raw[4];
static int32_t calibration_det;
static lv_obj_t *calibration_panel;
static lv_obj_t *calibration_marker;
static lv_obj_t *calibration_message;
static unsigned calibration_index;
static unsigned calibration_samples;
static bool calibration_wait_release;

static int16_t sine_at(uint16_t phase)
{
    /* 32 点波形分成 256 个相位，线性插值减小高帧率下的位置跳变。 */
    uint16_t index = (uint16_t)((phase >> 3U) & 31U);
    int32_t first = sine_q7[index];
    int32_t second = sine_q7[(index + 1U) & 31U];
    return (int16_t)(first + (second - first) * (int32_t)(phase & 7U) / 8);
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
    lv_obj_set_pos(label, 16, y);
    lv_obj_set_style_text_color(label, lv_color_hex(0xC9F4FF), LV_PART_MAIN);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, LV_PART_MAIN);
    return label;
}

static lv_obj_t *create_report_label(lv_obj_t *parent, const char *text,
                                    int32_t x, int32_t y, uint32_t color)
{
    lv_obj_t *label = create_label(parent, text, y);
    if (label != NULL) {
        lv_obj_set_x(label, x);
        lv_obj_set_style_text_color(label, lv_color_hex(color), LV_PART_MAIN);
    }
    return label;
}

static bool create_report_scene(lv_obj_t *screen, report_card_t *cards, lv_obj_t **waiting)
{
    static const struct {
        uint32_t fill;
        uint32_t border;
    } colors[DTU_REPORT_COUNT] = {
        {0x61B9FF, 0x1670D5},
        {0x40E4A3, 0x00835B},
        {0xFFBA50, 0xA95100},
        {0xFC85CB, 0xB3317E},
    };
    static const int32_t value_x[] = {12, 99, 184};
    for (unsigned i = 0U; i < DTU_REPORT_COUNT; ++i) {
        report_card_t *row = &cards[i];
        row->card = create_shape(screen, 10, 28 + (int32_t)i * 44,
                                 ILI9341_WIDTH - 20U, 40,
                                 colors[i].fill, colors[i].border, 2, 11);
        if (row->card == NULL) {
            return false;
        }
        row->stamp = create_report_label(row->card, "", 12, 2, 0x23354B);
        if (row->stamp == NULL) {
            return false;
        }
        for (unsigned field = 0U; field < 3U; ++field) {
            row->values[field] = create_report_label(row->card, "", value_x[field],
                                                     19, 0x0D1928);
            if (row->values[field] == NULL) {
                return false;
            }
        }
        lv_obj_set_hidden(row->card, true);
    }
    *waiting = create_report_label(screen, "Waiting for first report", 0, 0, 0xCCD8E4);
    if (*waiting == NULL) {
        return false;
    }
    lv_obj_center(*waiting);
    return true;
}

static void update_reports(void)
{
    dtu_report_t report;
    if (!dtu_app_next_report(shown_report, &report)) {
        return;
    }
    report_card_t *row = &report_cards[next_card];
    const unsigned long seconds = report.sent_ms / 1000U;
    const int temperature = report.temperature_deci_c;
    const unsigned magnitude = (unsigned)(temperature < 0 ? -temperature : temperature);
    const unsigned humidity = report.humidity_deci_pct;
    const unsigned long pressure = report.pressure_pa;
    char text[32];

    snprintf(text, sizeof(text), "#%lu  UP %02lu:%02lu:%02lu",
             (unsigned long)report.sequence, seconds / 3600UL,
             seconds / 60UL % 60UL, seconds % 60UL);
    lv_label_set_text(row->stamp, text);
    if (report.has_modbus) {
        snprintf(text, sizeof(text), "T %s%u.%u C", temperature < 0 ? "-" : "",
                 magnitude / 10U, magnitude % 10U);
        lv_label_set_text(row->values[0], text);
        snprintf(text, sizeof(text), "H %u.%u%%", humidity / 10U, humidity % 10U);
        lv_label_set_text(row->values[1], text);
    } else {
        lv_label_set_text_static(row->values[0], "T --");
        lv_label_set_text_static(row->values[1], "H --");
    }
    if (report.has_pressure) {
        snprintf(text, sizeof(text), "P %lu.%02lu hPa", pressure / 100UL, pressure % 100UL);
        lv_label_set_text(row->values[2], text);
    } else {
        lv_label_set_text_static(row->values[2], "P --");
    }
    if (shown_report == 0U) {
        lv_obj_set_hidden(report_waiting, true);
    }
    lv_obj_set_hidden(row->card, false);
    shown_report = report.sequence;
    next_card = (next_card + 1U) % DTU_REPORT_COUNT;
}

static bool create_dashboard_scene(lv_obj_t *screen, scene_refs_t *refs)
{
    static const char *const waiting[ROW_COUNT] = {"T: --", "H: --", "P: --", "MB: WAIT"};
    static const int32_t rows[ROW_COUNT] = {52, 88, 124, 160};
    for (unsigned i = 0U; i < ROW_COUNT; ++i) {
        refs->readings[i] = create_label(screen, waiting[i], rows[i]);
        if (refs->readings[i] == NULL) {
            return false;
        }
        lv_obj_set_width(refs->readings[i], (int32_t)ILI9341_WIDTH - 32);
    }
    return true;
}

static void update_reading(unsigned row, const char *text)
{
    char *const current = dashboard_text[row];
    if (strcmp(current, text) != 0) {
        memcpy(current, text, strlen(text) + 1U);
        /* LVGL borrows the buffer; only this display task changes it. */
        lv_label_set_text_static(active_scene.readings[row], current);
    }
}

static void update_dashboard(void)
{
    environment_sample_t env;
    modbus_sample_t mb;
    const environment_app_status_t env_status = environment_app_get_sample(&env);
    const modbus_status_t mb_status = rs485_app_get_sample(&mb);
    char text[sizeof(dashboard_text[0])];
    int length;

    if (mb_status == MODBUS_OK) {
        const int temp = mb.temperature_deci_c;
        const unsigned magnitude = (unsigned)(temp < 0 ? -temp : temp);
        const unsigned humidity = mb.humidity_deci_pct;
        length = snprintf(text, sizeof(text), "T: %s%u.%u C",
                          temp < 0 ? "-" : "", magnitude / 10U, magnitude % 10U);
        update_reading(ROW_TEMPERATURE, length > 0 && (size_t)length < sizeof(text) ? text : "T: ERR");
        length = snprintf(text, sizeof(text), "H: %u.%u %%", humidity / 10U, humidity % 10U);
        update_reading(ROW_HUMIDITY, length > 0 && (size_t)length < sizeof(text) ? text : "H: ERR");
    } else {
        update_reading(ROW_TEMPERATURE, "T: --");
        update_reading(ROW_HUMIDITY, "H: --");
    }

    if (env_status == ENVIRONMENT_APP_READY) {
        const unsigned long pressure = env.pressure_pa;
        length = snprintf(text, sizeof(text), "P: %lu.%02lu hPa", pressure / 100UL, pressure % 100UL);
        update_reading(ROW_PRESSURE, length > 0 && (size_t)length < sizeof(text) ? text : "P: ERR");
    } else {
        update_reading(ROW_PRESSURE, "P: --");
    }

    const char *message;
    switch (mb_status) {
    case MODBUS_OK:
        message = "MB: KTH2-R OK";
        break;
    case MODBUS_EXCEPTION:
        length = snprintf(text, sizeof(text), "MB: EX %02X", (unsigned)mb.exception_code);
        message = length > 0 && (size_t)length < sizeof(text) ? text : "MB: EX";
        break;
    case MODBUS_WAITING:     message = "MB: WAIT"; break;
    case MODBUS_NO_RESPONSE: message = "MB: TIMEOUT"; break;
    case MODBUS_BAD_FRAME:   message = "MB: FRAME"; break;
    case MODBUS_BAD_CRC:     message = "MB: CRC"; break;
    case MODBUS_BAD_VALUE:   message = "MB: VALUE ERR"; break;
    case MODBUS_UART_ERROR:
        length = snprintf(text, sizeof(text), "MB: RX 0x%03lX", (unsigned long)mb.uart_rx_faults);
        message = length > 0 && (size_t)length < sizeof(text) ? text : "MB: RX ERR";
        break;
    case MODBUS_TX_ERROR:    message = "MB: TX ERR"; break;
    case MODBUS_STALE:       message = "MB: STALE"; break;
    default:                 message = "MB: ERR"; break;
    }
    update_reading(ROW_MODBUS, message);
}

static bool create_orbit_scene(lv_obj_t *screen, scene_refs_t *refs)
{
    if (create_shape(screen, 17, 24, 94, 94, 0U, 0x197B9A, 1, LV_RADIUS_CIRCLE) == NULL ||
        create_shape(screen, 31, 38, 66, 66, 0U, 0x17516F, 1, LV_RADIUS_CIRCLE) == NULL ||
        create_shape(screen, 52, 59, 24, 24, 0xFFBE55, 0xFFE5A8, 1, LV_RADIUS_CIRCLE) == NULL) {
        return false;
    }

    refs->orbit_planets[0] = create_dot(screen, 96, 61, 9, 0x55E4D2);
    refs->orbit_planets[1] = create_dot(screen, 48, 89, 6, 0xF386C6);
    return refs->orbit_planets[0] != NULL && refs->orbit_planets[1] != NULL;
}

static bool create_aurora_scene(lv_obj_t *screen, scene_refs_t *refs)
{
    static const uint32_t colors[3] = {0x35F0CB, 0x48BDF2, 0xCD7CFF};
    for (unsigned layer = 0U; layer < 3U; ++layer) {
        const int32_t amplitude = 7 + (int32_t)layer * 2;
        for (unsigned point = 0U; point < AURORA_POINT_COUNT; ++point) {
            aurora_points[layer][point].x = (int32_t)(point * 14U);
            aurora_points[layer][point].y = amplitude;
        }
        lv_obj_t *line = lv_line_create(screen);
        if (line == NULL) {
            return false;
        }
        refs->aurora_lines[layer] = line;
        lv_line_set_points_mutable(line, aurora_points[layer], AURORA_POINT_COUNT);
        lv_obj_set_size(line, (AURORA_POINT_COUNT - 1U) * 14U + 1U, amplitude * 2 + 1);
        lv_obj_set_pos(line, 8, 58 + (int32_t)layer * 19 - amplitude);
        lv_obj_set_style_line_width(line, (int32_t)(4U - layer), LV_PART_MAIN);
        lv_obj_set_style_line_color(line, lv_color_hex(colors[layer]), LV_PART_MAIN);
        lv_obj_set_style_line_opa(line, (lv_opa_t)(LV_OPA_80 - layer * 16U),
                                  LV_PART_MAIN);
        lv_obj_set_style_line_rounded(line, true, LV_PART_MAIN);
    }
    return true;
}

static bool create_radar_scene(lv_obj_t *screen, scene_refs_t *refs)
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

    lv_obj_t *radar_sweep = lv_line_create(screen);
    if (radar_sweep == NULL) {
        return false;
    }
    refs->radar_sweep = radar_sweep;
    radar_points[0].x = RADAR_RADIUS;
    radar_points[0].y = RADAR_RADIUS;
    radar_points[1].x = RADAR_RADIUS + 43;
    radar_points[1].y = RADAR_RADIUS;
    lv_line_set_points_mutable(radar_sweep, radar_points, 2U);
    lv_obj_set_size(radar_sweep, 2 * RADAR_RADIUS, 2 * RADAR_RADIUS);
    lv_obj_set_pos(radar_sweep, RADAR_CENTER_X - RADAR_RADIUS,
                   RADAR_CENTER_Y - RADAR_RADIUS);
    lv_obj_set_style_line_width(radar_sweep, 2, LV_PART_MAIN);
    lv_obj_set_style_line_color(radar_sweep, lv_color_hex(0x6CFFD7), LV_PART_MAIN);
    lv_obj_set_style_line_opa(radar_sweep, LV_OPA_COVER, LV_PART_MAIN);

    refs->radar_blips[0] = create_dot(screen, 75, 51, 5, 0xA6FFE0);
    refs->radar_blips[1] = create_dot(screen, 44, 79, 4, 0x80EFC4);
    refs->radar_blips[2] = create_dot(screen, 83, 94, 3, 0x55CFAF);
    return refs->radar_blips[0] != NULL && refs->radar_blips[1] != NULL && refs->radar_blips[2] != NULL;
}

static void next_page(lv_event_t *event)
{
    LV_UNUSED(event);
    requested_animation = (uint8_t)((requested_animation + 1U) % SCENE_COUNT);
}

static const char *page_control_text(void)
{
    if (touch_input == NULL) {
        return "Use board key";
    }
    return calibration_det == 0 ? "Tap to calibrate" : "Next page";
}

static bool create_page_control(lv_obj_t *screen, scene_refs_t *refs)
{
    lv_obj_t *control = create_shape(screen, 64, 204, 192, 32, 0x124156, 0x286781, 1, 7);
    if (control == NULL) {
        return false;
    }
    lv_obj_set_clickable(control, true);
    if (lv_obj_add_event_cb(control, next_page, LV_EVENT_CLICKED, NULL) == NULL) {
        return false;
    }
    refs->page_control_text = create_label(control, page_control_text(), 0);
    if (refs->page_control_text == NULL) {
        return false;
    }
    lv_obj_center(refs->page_control_text);
    return true;
}

static bool create_firmware_scene(lv_obj_t *screen)
{
    const char *slot = "Not assigned";
    const char *mode = "LOCAL";
    char version[12] = "DEV";
#ifdef GATEWAY_OTA_AB
    const uint32_t base = SCB->VTOR;
    slot = base == OTA_SLOT_A_BASE ? "Slot A" : base == OTA_SLOT_B_BASE ? "Slot B" : "Unknown";
    mode = "A/B OTA";
    snprintf(version, sizeof(version), "v%lu", (unsigned long)GATEWAY_OTA_VERSION);
#endif

    lv_obj_t *release = create_shape(screen, 12, 42, 296, 76, 0x164D88, 0x529DE8, 1, 12);
    lv_obj_t *active = create_shape(screen, 12, 128, 142, 60, 0x104C42, 0x329782, 1, 10);
    lv_obj_t *build = create_shape(screen, 164, 128, 144, 60, 0x243754, 0x52729D, 1, 10);
    if (release == NULL || active == NULL || build == NULL) {
        return false;
    }
    lv_obj_t *badge = create_shape(release, 176, 12, 106, 25, 0x0D325A, 0U, 0, 6);
    lv_obj_t *number = create_report_label(release, "", 14, 31, 0xFFFFFF);
    if (badge == NULL || number == NULL) {
        return false;
    }
    lv_label_set_text(number, version);
    lv_obj_t *mode_label = create_label(badge, mode, 0);
    if (mode_label == NULL) {
        return false;
    }
    lv_obj_center(mode_label);

    return create_report_label(release, "RUNNING RELEASE", 14, 9, 0xB8DEFF) != NULL &&
           create_report_label(release, "STM32F407ZGT6 Gateway", 14, 52, 0xD5EAFF) != NULL &&
           create_report_label(active, "ACTIVE SLOT", 12, 9, 0xA4E9D8) != NULL &&
           create_report_label(active, slot, 12, 31, 0xE7FFF9) != NULL &&
           create_report_label(build, "BUILD DATE", 12, 9, 0xC1D6F3) != NULL &&
           create_report_label(build, __DATE__, 12, 31, 0xF0F6FF) != NULL;
}

static bool build_scene(uint8_t scene)
{
    if (scene >= SCENE_COUNT) {
        return false;
    }

    /* Build off-screen so an allocation failure leaves the previous page intact. */
    lv_obj_t *screen = lv_obj_create(NULL);
    if (screen == NULL) {
        return false;
    }

    const bool uplink = scene == SCENE_UPLINK;
    lv_obj_set_style_bg_color(screen, lv_color_hex(uplink ? 0x151C25 : 0x07121F), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_scrollable(screen, false);

    scene_refs_t next = {0};
    report_card_t cards[DTU_REPORT_COUNT];
    lv_obj_t *waiting = NULL;
    bool ready = false;
    if (create_report_label(screen, scene_titles[scene], 16, uplink ? 9 : 16,
                            uplink ? 0xF4F8FC : 0xC9F4FF) != NULL) {
        if (uplink) {
            ready = create_report_scene(screen, cards, &waiting);
        } else if (scene == SCENE_DASHBOARD) {
            ready = create_dashboard_scene(screen, &next);
        } else if (scene == SCENE_FIRMWARE) {
            ready = create_firmware_scene(screen);
        } else {
            lv_obj_t *canvas = create_shape(screen, 96, 58, 128, 128, 0U, 0U, 0, 0);
            if (canvas != NULL) {
                switch (scene) {
                case SCENE_ORBIT:  ready = create_orbit_scene(canvas, &next); break;
                case SCENE_AURORA: ready = create_aurora_scene(canvas, &next); break;
                case SCENE_RADAR:  ready = create_radar_scene(canvas, &next); break;
                default: break;
                }
            }
        }
    }
    if (!ready || !create_page_control(screen, &next)) {
        lv_obj_delete(screen);
        return false;
    }

    lv_screen_load_anim(screen, LV_SCREEN_LOAD_ANIM_NONE, 0U, 0U, true);
    active_scene = next;
    if (uplink) {
        memcpy(report_cards, cards, sizeof(report_cards));
        report_waiting = waiting;
        shown_report = 0U;
        next_card = 0U;
    } else if (scene == SCENE_DASHBOARD) {
        memset(dashboard_text, 0, sizeof(dashboard_text));
    }
    return true;
}

static int32_t touch_cross(int32_t ax, int32_t ay, int32_t bx, int32_t by)
{
    return ax * by - ay * bx;
}

static lv_point_t map_touch(xpt2046_point_t raw)
{
    /* First three targets form the affine basis. This also handles reversed or
     * exchanged axes. Keep intermediate numerators wide before dividing. */
    const int32_t ax = (int32_t)calibration_raw[1].x - calibration_raw[0].x;
    const int32_t ay = (int32_t)calibration_raw[1].y - calibration_raw[0].y;
    const int32_t bx = (int32_t)calibration_raw[2].x - calibration_raw[0].x;
    const int32_t by = (int32_t)calibration_raw[2].y - calibration_raw[0].y;
    const int32_t x = (int32_t)raw.x - calibration_raw[0].x;
    const int32_t y = (int32_t)raw.y - calibration_raw[0].y;
    const lv_point_t origin = calibration_targets[0];
    const int64_t along_x = touch_cross(x, y, bx, by);
    const int64_t along_y = touch_cross(ax, ay, x, y);
    return (lv_point_t){
        .x = origin.x + (int32_t)(along_x * (calibration_targets[1].x - origin.x) / calibration_det),
        .y = origin.y + (int32_t)(along_y * (calibration_targets[2].y - origin.y) / calibration_det),
    };
}

static bool accept_calibration(void)
{
    calibration_det = touch_cross((int32_t)calibration_raw[1].x - calibration_raw[0].x,
                                  (int32_t)calibration_raw[1].y - calibration_raw[0].y,
                                  (int32_t)calibration_raw[2].x - calibration_raw[0].x,
                                  (int32_t)calibration_raw[2].y - calibration_raw[0].y);
    if (calibration_det > -CAL_MIN_DETERMINANT && calibration_det < CAL_MIN_DETERMINANT) {
        calibration_det = 0;
        return false;
    }
    const lv_point_t check = map_touch(calibration_raw[3]);
    const int32_t dx = check.x - calibration_targets[3].x;
    const int32_t dy = check.y - calibration_targets[3].y;
    if (dx < -CAL_ERROR_PX || dx > CAL_ERROR_PX || dy < -CAL_ERROR_PX || dy > CAL_ERROR_PX) {
        calibration_det = 0;
        return false;
    }
    return true;
}

static void move_calibration_marker(void)
{
    const lv_point_t target = calibration_targets[calibration_index];
    lv_obj_set_pos(calibration_marker, target.x - CAL_MARK_SIZE / 2, target.y - CAL_MARK_SIZE / 2);
}

static void close_calibration(void)
{
    lv_obj_delete(calibration_panel);
    calibration_panel = NULL;
    lv_label_set_text_static(active_scene.page_control_text, page_control_text());
}

static void close_page_menu(void)
{
    lv_obj_delete(page_menu);
    page_menu = NULL;
    if (touch_input != NULL) {
        lv_indev_wait_release(touch_input);
    }
}

static bool open_page_menu(void)
{
    const int32_t height = 36 + SCENE_COUNT * 27;
    page_menu = create_shape(lv_layer_top(), 78, (ILI9341_HEIGHT - height) / 2, 164, height,
                             0x102B39, 0x31839B, 1, 12);
    if (page_menu == NULL) {
        return false;
    }
    if (create_label(page_menu, "SELECT PAGE", 9) == NULL) {
        close_page_menu();
        return false;
    }
    menu_selection = requested_animation;
    for (unsigned i = 0U; i < SCENE_COUNT; ++i) {
        const uint32_t fill = i == menu_selection ? 0x18647A : 0x102B39;
        menu_rows[i] = create_shape(page_menu, 8, 34 + (int32_t)i * 27,
                                   146, 25, fill, 0U, 0, 6);
        if (menu_rows[i] == NULL || create_label(menu_rows[i], scene_titles[i], 4) == NULL) {
            close_page_menu();
            return false;
        }
    }
    return true;
}

static void handle_key(tft_key_t key)
{
    if (calibration_panel != NULL) {
        if (key == TFT_KEY_BACK || key == TFT_KEY_NEXT_PAGE) {
            close_calibration();
            calibration_wait_release = true;
        }
        return;
    }
    if (key == TFT_KEY_BACK || key == TFT_KEY_NEXT_PAGE) {
        if (page_menu != NULL) {
            close_page_menu();
        } else if (key == TFT_KEY_BACK) {
            requested_animation = SCENE_UPLINK;
        }
        if (key == TFT_KEY_NEXT_PAGE) {
            requested_animation = (uint8_t)((requested_animation + 1U) % SCENE_COUNT);
        }
        return;
    }
    if (page_menu == NULL) {
        if (!open_page_menu()) {
            ++errors;
            return;
        }
        if (key == TFT_KEY_OK) {
            return;
        }
    }
    if (key == TFT_KEY_OK) {
        requested_animation = menu_selection;
        close_page_menu();
        return;
    }

    lv_obj_set_style_bg_color(menu_rows[menu_selection], lv_color_hex(0x102B39), LV_PART_MAIN);
    const unsigned step = key == TFT_KEY_DOWN ? 1U : SCENE_COUNT - 1U;
    menu_selection = (uint8_t)((menu_selection + step) % SCENE_COUNT);
    lv_obj_set_style_bg_color(menu_rows[menu_selection], lv_color_hex(0x18647A), LV_PART_MAIN);
}

static bool open_calibration(void)
{
    lv_obj_t *panel = create_shape(lv_layer_top(), 0, 0, ILI9341_WIDTH, ILI9341_HEIGHT,
                                   0x07121F, 0U, 0, 0);
    if (panel == NULL) {
        return false;
    }
    calibration_marker = create_dot(panel, 0, 0, CAL_MARK_SIZE, 0xFFBE55);
    calibration_message = create_label(panel, "Press and release each dot", 0);
    if (calibration_marker == NULL || calibration_message == NULL) {
        lv_obj_delete(panel);
        return false;
    }
    lv_obj_center(calibration_message);
    calibration_panel = panel;
    calibration_index = 0U;
    calibration_samples = 0U;
    calibration_wait_release = true;
    move_calibration_marker();
    return true;
}

static void poll_touch(void)
{
    const uint32_t now = HAL_GetTick();
    if (touch_input == NULL || now - touch_polled < TOUCH_PERIOD_MS) {
        return;
    }
    touch_polled = now;
    xpt2046_point_t raw;
    const xpt2046_result_t result = xpt2046_read(&raw);

    if (calibration_det != 0) {
        if (result == XPT2046_PRESSED) {
            lv_point_t point = map_touch(raw);
            touch_point.x = LV_CLAMP(0, point.x, (int32_t)ILI9341_WIDTH - 1);
            touch_point.y = LV_CLAMP(0, point.y, (int32_t)ILI9341_HEIGHT - 1);
            touch_pressed = true;
        } else if (result == XPT2046_RELEASED) {
            touch_pressed = false;
        } else if (result == XPT2046_IO_ERROR && touch_pressed) {
            lv_indev_wait_release(touch_input);
            touch_pressed = false;
        }
        lv_indev_read(touch_input);
        return;
    }
    if (calibration_panel == NULL) {
        if (result == XPT2046_PRESSED && !calibration_wait_release && !open_calibration()) {
            ++errors;
            calibration_wait_release = true;
        } else if (result == XPT2046_RELEASED) {
            calibration_wait_release = false;
        }
        return;
    }
    if (calibration_wait_release) {
        if (result == XPT2046_RELEASED) {
            calibration_wait_release = false;
        }
        return;
    }
    if (result == XPT2046_PRESSED) {
        calibration_raw[calibration_index] = raw;
        if (calibration_samples < 2U) {
            ++calibration_samples;
        }
    } else if (result == XPT2046_RELEASED) {
        const bool captured = calibration_samples >= 2U;
        calibration_samples = 0U;
        if (!captured) {
            return;
        }
        if (++calibration_index == sizeof(calibration_targets) / sizeof(calibration_targets[0])) {
            if (accept_calibration()) {
                close_calibration();
                return;
            }
            calibration_index = 0U;
            lv_label_set_text_static(calibration_message, "Try again: press each dot");
        }
        move_calibration_marker();
    } else if (result == XPT2046_IO_ERROR) {
        calibration_samples = 0U;
    }
}

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    LV_UNUSED(indev);
    data->point = touch_point;
    data->state = touch_pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void animation_tick(lv_timer_t *timer)
{
    LV_UNUSED(timer);
    if (animation <= SCENE_DASHBOARD || animation == SCENE_FIRMWARE || page_menu != NULL) {
        return;
    }
    /* 无符号差值支持 HAL tick 回绕；刷新忙时跳到当前相位，不补跑旧帧。
     * 保持原先约 1.056 秒的基础周期，提升帧率不会使动画速度翻倍。 */
    uint32_t elapsed = (uint32_t)(HAL_GetTick() - animation_started);
    animation_phase = (uint16_t)((elapsed % ANIMATION_CYCLE_MS) * 256U /
                                  ANIMATION_CYCLE_MS);
    ++frames;

    if (animation == SCENE_ORBIT) {
        int16_t sx = sine_at(animation_phase);
        int16_t sy = sine_at((uint16_t)(animation_phase + 64U));
        int16_t sx2 = sine_at((uint16_t)(animation_phase * 2U + 64U));
        int16_t sy2 = sine_at((uint16_t)(animation_phase * 2U + 128U));
        if (active_scene.orbit_planets[0] != NULL) {
            lv_obj_set_pos(active_scene.orbit_planets[0], 60 + sx * 37 / 127, 64 + sy * 37 / 127);
        }
        if (active_scene.orbit_planets[1] != NULL) {
            lv_obj_set_pos(active_scene.orbit_planets[1], 61 + sx2 * 24 / 127, 65 + sy2 * 24 / 127);
        }
    } else if (animation == SCENE_AURORA) {
        for (unsigned layer = 0U; layer < 3U; ++layer) {
            const int32_t amplitude = 7 + (int32_t)layer * 2;
            for (unsigned point = 0U; point < AURORA_POINT_COUNT; ++point) {
                uint16_t phase = (uint16_t)(animation_phase + point * 24U + layer * 72U);
                aurora_points[layer][point].y = amplitude + sine_at(phase) * amplitude / 127;
            }
            lv_obj_invalidate(active_scene.aurora_lines[layer]);
        }
    } else {
        int16_t dx = sine_at((uint16_t)(animation_phase + 64U));
        int16_t dy = sine_at(animation_phase);
        const lv_point_precise_t previous = radar_points[1];
        const lv_point_precise_t next = {RADAR_RADIUS + dx * 43 / 127,
                                         RADAR_RADIUS + dy * 43 / 127};
        lv_area_t sweep;
        lv_obj_get_coords(active_scene.radar_sweep, &sweep);
        /* Redraw only the old and new sweep, including the antialiased edge. */
        const lv_area_t changed = {
            .x1 = sweep.x1 + LV_MIN(RADAR_RADIUS, LV_MIN(previous.x, next.x)) - 2,
            .y1 = sweep.y1 + LV_MIN(RADAR_RADIUS, LV_MIN(previous.y, next.y)) - 2,
            .x2 = sweep.x1 + LV_MAX(RADAR_RADIUS, LV_MAX(previous.x, next.x)) + 2,
            .y2 = sweep.y1 + LV_MAX(RADAR_RADIUS, LV_MAX(previous.y, next.y)) + 2,
        };
        radar_points[1] = next;
        lv_obj_invalidate_area(active_scene.radar_sweep, &changed);
        for (unsigned i = 0U; i < 3U; ++i) {
            uint16_t phase = (uint16_t)(animation_phase * (i + 1U) + i * 88U);
            int32_t half_size = (int32_t)(5U - i) / 2;
            int32_t x = RADAR_CENTER_X - half_size +
                sine_at((uint16_t)(phase + 64U)) * (int32_t)(18U + i * 10U) / 127;
            int32_t y = RADAR_CENTER_Y - half_size +
                sine_at(phase) * (int32_t)(18U + i * 8U) / 127;
            if (active_scene.radar_blips[i] != NULL) {
                lv_obj_set_pos(active_scene.radar_blips[i], x, y);
            }
        }
    }
}

static void record_failure(HAL_StatusTypeDef status, uint32_t now);

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *pixels)
{
    /* 失败路径同样要通知 LVGL，否则它会一直等这一块发送完成。 */
    if (area == NULL || pixels == NULL || area->x1 < 0 || area->y1 < 0 ||
        area->x2 >= (int32_t)ILI9341_WIDTH || area->y2 >= (int32_t)ILI9341_HEIGHT ||
        area->x2 < area->x1 || area->y2 < area->y1) {
        ++errors;
        last_status = HAL_ERROR;
        lv_display_flush_ready(disp);
        return;
    }
    /* 屏幕正在复位或等待重试：丢弃本帧，ILI9341 就绪后重绘。 */
    if (!screen_ready) {
        lv_display_flush_ready(disp);
        return;
    }

    const size_t width = (size_t)(area->x2 - area->x1 + 1);
    const size_t height = (size_t)(area->y2 - area->y1 + 1);
    HAL_StatusTypeDef status = ili9341_start_write((uint16_t)area->x1, (uint16_t)area->y1,
                                                  (const uint16_t *)pixels, width, height);
    if (status == HAL_OK) {
        flush_pending = true;
    } else {
        record_failure(status, HAL_GetTick());
        lv_display_flush_ready(disp);
    }
}

static void flush_wait_cb(lv_display_t *disp)
{
    if (!flush_pending) {
        return;
    }
    flush_pending = false;
    const bool last_flush = lv_display_flush_is_last(disp);
    HAL_StatusTypeDef status = ili9341_wait_write();
    if (status == HAL_OK && backlight_pending && last_flush) {
        status = ili9341_backlight(true);
        if (status == HAL_OK) {
            backlight_pending = false;
        }
    }
    if (status == HAL_OK) {
        last_status = HAL_OK;
        if (last_flush) {
            ++completed_frames;
        }
    } else {
        record_failure(status, HAL_GetTick());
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

    display = lv_display_create(ILI9341_WIDTH, ILI9341_HEIGHT);
    if (display == NULL) {
        return false;
    }
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(display, flush_cb);
    lv_display_set_flush_wait_cb(display, flush_wait_cb);
    lv_display_set_buffers(display, draw_buffer[0], draw_buffer[1], sizeof(draw_buffer[0]),
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    if (lv_display_get_buf_active(display) == NULL) {
        return false;
    }
    lv_timer_t *refresh_timer = lv_display_get_refr_timer(display);
    if (refresh_timer == NULL) {
        return false;
    }
    lv_timer_set_period(refresh_timer, ANIMATION_PERIOD_MS);

    if (touch_available) {
        touch_input = lv_indev_create();
        if (touch_input != NULL) {
            lv_indev_set_type(touch_input, LV_INDEV_TYPE_POINTER);
            lv_indev_set_display(touch_input, display);
            lv_indev_set_read_cb(touch_input, touch_read_cb);
            lv_indev_set_mode(touch_input, LV_INDEV_MODE_EVENT);
        }
    }
    animation_timer = lv_timer_create(animation_tick, ANIMATION_PERIOD_MS, NULL);
    if (animation_timer == NULL) {
        return false;
    }
    lv_timer_pause(animation_timer);
    return build_scene(SCENE_UPLINK);
}

void tft_app_init(void)
{
    key_queue = xQueueCreateStatic(KEY_QUEUE_DEPTH, sizeof(tft_key_t),
                                   key_queue_items, &key_queue_storage);
    errors = 0U;
    frames = 0U;
    completed_frames = 0U;
    max_render_ms = 0U;
    animation_started = HAL_GetTick();
    animation_phase = 0U;
    animation = SCENE_UPLINK;
    requested_animation = SCENE_UPLINK;
    dashboard_updated = animation_started - DASHBOARD_PERIOD_MS;
    scene_retry_required = false;
    screen_ready = false;
    retry_required = false;
    backlight_pending = true;
    touch_available = xpt2046_init() == HAL_OK;
    touch_polled = animation_started - TOUCH_PERIOD_MS;
    lvgl_ready = lvgl_port_init();
    if (!lvgl_ready) {
        ++errors;
        last_status = HAL_ERROR;
        return;
    }

    HAL_StatusTypeDef status = ili9341_init();
    last_status = status == HAL_OK ? HAL_BUSY : status;
    if (status != HAL_OK) {
        record_failure(status, HAL_GetTick());
    }
}

bool tft_app_post_key(tft_key_t key)
{
    return xQueueSend(key_queue, &key, 0U) == pdPASS;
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
        HAL_StatusTypeDef status = ili9341_init();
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
        HAL_StatusTypeDef status = ili9341_poll();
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
        lv_obj_invalidate(lv_layer_top());
    }

    tft_key_t key;
    if (xQueueReceive(key_queue, &key, 0U) == pdPASS) {
        do {
            handle_key(key);
        } while (xQueueReceive(key_queue, &key, 0U) == pdPASS);
        lv_timer_ready(lv_display_get_refr_timer(display));
    }

    if (requested_animation == animation) {
        scene_retry_required = false;
    } else if (!scene_retry_required || (uint32_t)(now - scene_retry_since) >= TFT_RETRY_MS) {
        if (build_scene(requested_animation)) {
            animation = requested_animation;
            animation_phase = 0U;
            animation_started = now;
            scene_retry_required = false;
            if (animation <= SCENE_DASHBOARD || animation == SCENE_FIRMWARE) {
                lv_timer_pause(animation_timer);
                dashboard_updated = now - DASHBOARD_PERIOD_MS;
            } else {
                lv_timer_reset(animation_timer);
                lv_timer_resume(animation_timer);
            }
            lv_obj_invalidate(lv_screen_active());
        } else {
            ++errors;
            last_status = HAL_ERROR;
            scene_retry_since = now;
            scene_retry_required = true;
        }
    }

    if (animation <= SCENE_DASHBOARD && (uint32_t)(now - dashboard_updated) >= DASHBOARD_PERIOD_MS) {
        dashboard_updated = now;
        if (animation == SCENE_UPLINK) {
            update_reports();
        } else {
            update_dashboard();
        }
    }

    if (page_menu == NULL) {
        poll_touch();
    }
    uint32_t render_started = HAL_GetTick();
    (void)lv_timer_handler();
    flush_wait_cb(display);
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
    HAL_StatusTypeDef reported_status = HAL_BUSY;

    configASSERT(period > 0U);

    for (;;) {
        tft_task();

        const HAL_StatusTypeDef status = last_status;
        if (status != reported_status && status != HAL_BUSY &&
            (status != HAL_OK || !backlight_pending)) {
            char message[96];
            const int size = snprintf(message, sizeof(message),
                                      "[TFT] status=%u lvgl=%u ready=%u frames=%lu errors=%lu\r\n",
                                      (unsigned)status, (unsigned)lvgl_ready, (unsigned)screen_ready,
                                      (unsigned long)completed_frames, (unsigned long)errors);
            if (size > 0 && (size_t)size < sizeof(message) &&
                uart_transmit(&huart1, (const uint8_t *)message, (uint16_t)size) == HAL_OK) {
                reported_status = status;
            }
        }

        /* 超期时阻塞至少一个 tick，避免连续补跑占满 CPU。 */
        if (xTaskDelayUntil(&last_wake, period) == pdFALSE) {
            last_wake = xTaskGetTickCount();
            vTaskDelay(1U);
        }
    }
}


