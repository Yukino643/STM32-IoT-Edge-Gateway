#ifndef OLED_H
#define OLED_H

#include "bsp_system.h"

#define OLED_WIDTH 128U
#define OLED_HEIGHT 64U
#define OLED_FRAME_BYTES (OLED_WIDTH * OLED_HEIGHT / 8U)
/* 7位地址0x3C；HAL接口要求左移一位。若模块焊接为0x3D，仅修改此处。 */
#define OLED_I2C_ADDRESS (0x3CU << 1U)

/* I2C2/PB10/PB11 独占。init 在 MX_I2C2_Init 后调用，只启动非阻塞状态机。
 * poll 每1ms调用：HAL_BUSY=上电/发送，HAL_OK=可绘制和提交，其他=需重试。
 * 失败后外设停止；再次init会复位I2C控制器。无在线设备也不会卡住调度器。
 */
HAL_StatusTypeDef oled_init(void);
HAL_StatusTypeDef oled_poll(void);
HAL_StatusTypeDef oled_status(void);
/* 以下接口仅由单一应用上下文使用；传输中返回HAL_BUSY，不修改正在发送的数据。 */
HAL_StatusTypeDef oled_clear(void);
/* 页=8像素高。font_height只能8或16，16像素需要占两个页；只接受可打印ASCII。 */
HAL_StatusTypeDef oled_text(uint8_t x, uint8_t page, const char *text, uint8_t font_height);
/* 固化当前画面，自动计算变化矩形并异步发送。无变化时直接成功。 */
HAL_StatusTypeDef oled_present(void);
uint32_t oled_get_frames(void);
uint32_t oled_get_errors(void);
uint32_t oled_get_last_hal_error(void);

#endif
