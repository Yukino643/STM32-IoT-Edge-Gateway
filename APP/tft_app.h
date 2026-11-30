#ifndef TFT_APP_H
#define TFT_APP_H

#include "bsp_system.h"

void tft_rtos_task(void *pvParameters);
/* 创建 TFT 任务后、启动调度器前绑定句柄。 */
void tft_app_bind_task(TaskHandle_t task);

/* USART 接收和调度启动前调用；SPI 故障由 tft_task 每秒重试，不停止传感器。
 * 使用 get_status/get_errors 诊断；不把 SPI 写入成功当作屏幕实物在线证明。
 */
void tft_app_init(void);
/* 由 TFT 任务调用；LVGL 渲染与 SPI 写屏同步完成。
 * 仪表页每 200ms 读取快照，只更新变化的读数；动画页目标周期为 16ms。 */
void tft_task(void);
/* 按键稳定按下事件调用；显示任务轮转仪表页和三种动画。 */
void tft_app_next_animation(void);
uint32_t tft_app_get_errors(void);
/* frames 是动画回调次数；completed_frames 是成功送完的刷新批次。 */
uint32_t tft_app_get_frames(void);
uint32_t tft_app_get_completed_frames(void);
uint32_t tft_app_get_max_render_ms(void);
HAL_StatusTypeDef tft_app_get_status(void);

#endif
