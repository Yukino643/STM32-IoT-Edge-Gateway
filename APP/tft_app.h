#ifndef TFT_APP_H
#define TFT_APP_H

#include "bsp_system.h"

typedef enum {
    TFT_KEY_UP,
    TFT_KEY_DOWN,
    TFT_KEY_OK,
    TFT_KEY_BACK,
    TFT_KEY_NEXT_PAGE,
} tft_key_t;

void tft_rtos_task(void *pvParameters);

/* USART 接收和调度启动前调用；SPI 故障由 tft_task 每秒重试，不停止传感器。
 * 使用 get_status/get_errors 诊断；不把 SPI 写入成功当作屏幕实物在线证明。
 */
void tft_app_init(void);
/* 由 TFT 任务调用；LVGL 双缓冲渲染与 SPI DMA 写屏并行。
 * 仪表页每 200ms 读取快照，只更新变化的读数；动画页目标周期为 16ms。 */
void tft_task(void);
/* Queue a debounced press without blocking the key task. */
bool tft_app_post_key(tft_key_t key);
uint32_t tft_app_get_errors(void);
/* frames 是动画回调次数；completed_frames 是成功送完的刷新批次。 */
uint32_t tft_app_get_frames(void);
uint32_t tft_app_get_completed_frames(void);
uint32_t tft_app_get_max_render_ms(void);
HAL_StatusTypeDef tft_app_get_status(void);

#endif
