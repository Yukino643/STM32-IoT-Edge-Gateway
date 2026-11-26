#ifndef TFT_SPI_H
#define TFT_SPI_H

#include "bsp_system.h"

#define TFT_WIDTH 128U
#define TFT_HEIGHT 128U
#define TFT_TEXT_COLUMNS 16U
#define TFT_FONT_HEIGHT 16U
#define TFT_BLACK 0x0000U
#define TFT_WHITE 0xFFFFU
#define TFT_GREEN 0x07E0U
#define TFT_YELLOW 0xFFE0U
#define TFT_CYAN 0x07FFU

/* 主循环独占 SPI3：PB3=SCK、PB5=MOSI、PB4=RES，PD11/12/13=CS/DC/BL。
 * init 只启动复位；每毫秒调用 poll，HAL_BUSY 表示复位/唤醒尚未完成。
 * HAL_OK 只表示命令已发出，SPI 写屏没有应答，不能据此检测屏幕是否接入。
 */
HAL_StatusTypeDef tft_spi_init(void);
HAL_StatusTypeDef tft_spi_poll(void);
/* 主循环调用；每次写一条扫描线。失败返回 HAL 错误并关闭背光，需重新 init。 */
HAL_StatusTypeDef tft_spi_write_row(uint16_t y, const uint16_t *pixels, size_t count);
/* LVGL 部分刷新专用：每次最多写 TFT_AREA_MAX_ROWS 行，像素按行紧密排列。
 * 该常数同时决定驱动内部的转换缓冲区大小，调用方必须按它分块。 */
#define TFT_AREA_MAX_ROWS 16U
HAL_StatusTypeDef tft_spi_write_area_rows(uint16_t x1, uint16_t y,
                                          uint16_t x2, const uint16_t *pixels,
                                          size_t width, size_t rows);
/* ASCII 8x16 字模来自参考工程；长度必须 <=16，空余列填背景色。 */
HAL_StatusTypeDef tft_spi_text_row(uint16_t y, const char *text, size_t length,
                                  uint16_t foreground, uint16_t background);
HAL_StatusTypeDef tft_spi_backlight(bool enabled);

#endif
