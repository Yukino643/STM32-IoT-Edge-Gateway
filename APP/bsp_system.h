#ifndef BSP_SYSTEM_H
#define BSP_SYSTEM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "stdio.h"
#include "stdarg.h"
#include "string.h"
#include "freertos.h"
#include "task.h"

#include "main.h"
#include "usart.h"
#include "i2c.h"
#include "gpio.h"
#include "lvgl.h"

#include "jy901s.h"
#include "tft_spi.h"
#include "oled.h"
#include "ringbuffer.h"
#include "key.h"
#include "led.h"

#include "jy901s_app.h"
#include "scheduler.h"
#include "uart_app.h"
#include "tft_app.h"
#include "oled_app.h"
#include "key_app.h"
#include "led_app.h"



extern uint8_t  uart_rx_dma_buffer[128];

#endif
