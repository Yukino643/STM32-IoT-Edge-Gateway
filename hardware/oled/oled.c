#include "oled.h"
#include "oled_font.h"

#define OLED_POWER_MS 100U
#define OLED_TRANSFER_TIMEOUT_MS 50U

typedef enum {
    OLED_OFF, OLED_POWER, OLED_INIT, OLED_READY,
    OLED_WINDOW, OLED_DATA, OLED_ENABLE, OLED_FAILED
} oled_state_t;

/* 供应商方向/对比度参数；水平寻址由SSD1315手册20h/21h/22h确认。
 * DB参数使用手册默认20h，修正供应商40h对保留位的写入。
 * AF延后到首帧完成，避免上电显示未初始化GDDRAM。 */
static uint8_t init_packet[] = {
    0x00, 0xAE, 0x40, 0x81, 0xCF, 0xA1, 0xC8, 0xA6,
    0xA8, 0x3F, 0xD3, 0x00, 0xD5, 0x80, 0xD9, 0xF1,
    0xDA, 0x12, 0xDB, 0x20, 0x20, 0x00, 0x8D, 0x14, 0xA4
};
static uint8_t enable_packet[] = {0x00, 0xAF};
static uint8_t window_packet[7];
static uint8_t framebuffer[OLED_FRAME_BYTES];
static uint8_t displayed[OLED_FRAME_BYTES];
/* I2C IT只借用指针；静态快照直到完成回调/外设停止后才允许复用。 */
static uint8_t tx_packet[OLED_FRAME_BYTES + 1U];
static uint16_t tx_length;
static uint8_t first_page, last_page, first_column, last_column;
static oled_state_t state;
static volatile bool complete_event;
static volatile bool error_event;
static volatile uint32_t hal_error;
static bool active;
static bool enabled;
static bool force_full;
static uint32_t state_since;
static uint32_t frames;
static uint32_t errors;
static HAL_StatusTypeDef failure;

static HAL_StatusTypeDef fail(HAL_StatusTypeDef status)
{
    /* 停止IRQ源/外设后，HAL不再读取tx_packet；复位放到下次init。
     * 不在ISR中恢复总线，也不使用依赖tick的阻塞等待。 */
    __HAL_I2C_DISABLE_IT(&hi2c2, I2C_IT_EVT | I2C_IT_BUF | I2C_IT_ERR);
    __HAL_I2C_DISABLE(&hi2c2);
    active = false;
    state = OLED_FAILED;
    failure = status;
    ++errors;
    return status;
}

HAL_StatusTypeDef oled_status(void)
{
    if (state == OLED_FAILED) {
        return failure;
    }
    return state == OLED_READY ? HAL_OK : HAL_BUSY;
}

HAL_StatusTypeDef oled_init(void)
{
    if (state != OLED_OFF && state != OLED_FAILED && state != OLED_READY) {
        return HAL_BUSY;
    }
    if (state == OLED_FAILED) {
        /* 总线独占；失败后重新初始化控制器，不影响UART/SPI。 */
        HAL_StatusTypeDef status = HAL_I2C_DeInit(&hi2c2);
        if (status != HAL_OK) {
            return fail(status);
        }
        status = HAL_I2C_Init(&hi2c2);
        if (status != HAL_OK) {
            return fail(status);
        }
    }
    memset(framebuffer, 0, sizeof(framebuffer));
    memset(displayed, 0, sizeof(displayed));
    active = false;
    complete_event = false;
    error_event = false;
    enabled = false;
    force_full = true;
    hal_error = HAL_I2C_ERROR_NONE;
    state_since = HAL_GetTick();
    state = OLED_POWER;
    return HAL_OK;
}

static HAL_StatusTypeDef start_packet(uint8_t *data, uint16_t size)
{
    /* F4 HAL的Transmit_IT入口也可能等待BUSY达25ms。
     * 单主机独占时先检查总线状态，避免把该等待放进协作调度器。 */
    if (HAL_I2C_GetState(&hi2c2) != HAL_I2C_STATE_READY ||
        __HAL_I2C_GET_FLAG(&hi2c2, I2C_FLAG_BUSY) != RESET) {
        return HAL_BUSY;
    }
    complete_event = false;
    error_event = false;
    __DMB();
    HAL_StatusTypeDef status = HAL_I2C_Master_Transmit_IT(&hi2c2, OLED_I2C_ADDRESS, data, size);
    if (status == HAL_OK) {
        active = true;
    }
    return status;
}

HAL_StatusTypeDef oled_poll(void)
{
    uint32_t now = HAL_GetTick();
    if (state == OLED_OFF) {
        return HAL_ERROR;
    }
    if (state == OLED_READY || state == OLED_FAILED) {
        return oled_status();
    }
    if (state == OLED_POWER) {
        if ((uint32_t)(now - state_since) < OLED_POWER_MS) {
            return HAL_BUSY;
        }
        state = OLED_INIT;
        state_since = now;
    }
    if (error_event) {
        return fail(HAL_ERROR);
    }
    if (active && complete_event) {
        __DMB();
        active = false;
        complete_event = false;
        if (state == OLED_INIT || state == OLED_ENABLE) {
            enabled = state == OLED_ENABLE;
            state = OLED_READY;
            return HAL_OK;
        }
        if (state == OLED_WINDOW) {
            state = OLED_DATA;
        } else if (state == OLED_DATA) {
            size_t offset = 1U;
            size_t width = (size_t)last_column - first_column + 1U;
            for (uint8_t page = first_page; page <= last_page; ++page) {
                memcpy(displayed + (size_t)page * OLED_WIDTH + first_column,
                       tx_packet + offset, width);
                offset += width;
            }
            ++frames;
            force_full = false;
            state = enabled ? OLED_READY : OLED_ENABLE;
            if (state == OLED_READY) {
                return HAL_OK;
            }
        }
        state_since = now;
    }
    if ((uint32_t)(now - state_since) >= OLED_TRANSFER_TIMEOUT_MS) {
        hal_error |= HAL_I2C_ERROR_TIMEOUT;
        return fail(HAL_TIMEOUT);
    }
    if (!active) {
        HAL_StatusTypeDef status;
        if (state == OLED_INIT) {
            status = start_packet(init_packet, (uint16_t)sizeof(init_packet));
        } else if (state == OLED_WINDOW) {
            status = start_packet(window_packet, (uint16_t)sizeof(window_packet));
        } else if (state == OLED_DATA) {
            status = start_packet(tx_packet, tx_length);
        } else {
            status = start_packet(enable_packet, (uint16_t)sizeof(enable_packet));
        }
        if (status != HAL_OK && status != HAL_BUSY) {
            hal_error = hi2c2.ErrorCode;
            return fail(status);
        }
    }
    return HAL_BUSY;
}

HAL_StatusTypeDef oled_clear(void)
{
    HAL_StatusTypeDef status = oled_status();
    if (status == HAL_OK) {
        memset(framebuffer, 0, sizeof(framebuffer));
    }
    return status;
}

HAL_StatusTypeDef oled_text(uint8_t x, uint8_t page, const char *text, uint8_t font_height)
{
    if (text == NULL || (font_height != 8U && font_height != 16U) ||
        page >= OLED_HEIGHT / 8U || (font_height == 16U && page == 7U) || x >= OLED_WIDTH) {
        return HAL_ERROR;
    }
    size_t width = font_height == 8U ? 6U : 8U;
    size_t limit = (OLED_WIDTH - (size_t)x) / width;
    size_t length = 0U;
    /* 先验证全部输入，避免半个字符串写入后才发现越界。 */
    while (length <= limit && text[length] != '\0') {
        if ((uint8_t)text[length] < 32U || (uint8_t)text[length] > 126U) {
            return HAL_ERROR;
        }
        ++length;
    }
    if (length > limit) {
        return HAL_ERROR;
    }
    HAL_StatusTypeDef status = oled_status();
    if (status != HAL_OK) {
        return status;
    }
    for (size_t i = 0U; i < length; ++i) {
        uint8_t index = (uint8_t)text[i] - 32U;
        size_t offset = (size_t)page * OLED_WIDTH + x + i * width;
        if (font_height == 8U) {
            memcpy(framebuffer + offset, oled_asc2_0806[index], width);
        } else {
            memcpy(framebuffer + offset, oled_asc2_1608[index], width);
            memcpy(framebuffer + offset + OLED_WIDTH, oled_asc2_1608[index] + width, width);
        }
    }
    return HAL_OK;
}

HAL_StatusTypeDef oled_present(void)
{
    HAL_StatusTypeDef status = oled_status();
    if (status != HAL_OK) {
        return status;
    }
    first_page = 7U;
    last_page = 0U;
    first_column = 127U;
    last_column = 0U;
    bool changed = false;
    for (uint8_t page = 0U; page < 8U; ++page) {
        for (uint8_t column = 0U; column < OLED_WIDTH; ++column) {
            size_t offset = (size_t)page * OLED_WIDTH + column;
            if (force_full || framebuffer[offset] != displayed[offset]) {
                changed = true;
                if (page < first_page) { first_page = page; }
                if (page > last_page) { last_page = page; }
                if (column < first_column) { first_column = column; }
                if (column > last_column) { last_column = column; }
            }
        }
    }
    if (!changed) {
        return HAL_OK;
    }
    window_packet[0] = 0x00U;
    window_packet[1] = 0x21U;
    window_packet[2] = first_column;
    window_packet[3] = last_column;
    window_packet[4] = 0x22U;
    window_packet[5] = first_page;
    window_packet[6] = last_page;
    tx_packet[0] = 0x40U;
    size_t offset = 1U;
    size_t width = (size_t)last_column - first_column + 1U;
    for (uint8_t page = first_page; page <= last_page; ++page) {
        memcpy(tx_packet + offset, framebuffer + (size_t)page * OLED_WIDTH + first_column, width);
        offset += width;
    }
    tx_length = (uint16_t)offset;
    state = OLED_WINDOW;
    state_since = HAL_GetTick();
    return HAL_OK;
}

void HAL_I2C_MasterTxCpltCallback(I2C_HandleTypeDef *i2c)
{
    if (i2c == &hi2c2) {
        __DMB();
        complete_event = true;
    }
}

void HAL_I2C_ErrorCallback(I2C_HandleTypeDef *i2c)
{
    if (i2c == &hi2c2) {
        hal_error = i2c->ErrorCode;
        __DMB();
        error_event = true;
    }
}

uint32_t oled_get_frames(void) { return frames; }
uint32_t oled_get_errors(void) { return errors; }
uint32_t oled_get_last_hal_error(void) { return hal_error; }
