#ifndef RINGBUFFER_H
#define RINGBUFFER_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    RB_OK = 0,
    RB_INVALID_ARGUMENT,
    RB_FULL,
    RB_EMPTY,
    RB_NOT_READY
} ringbuffer_status_t;

typedef struct {
    uint8_t *buffer;
    size_t capacity;
    size_t w;
    size_t r;
    size_t count;
} ringbuffer_t;

/* 先定义 FIFO 类型，再汇入工程统一头文件。 */
#include "bsp_system.h"

/* 存储由调用者持有；仅在停止使用队列后初始化。
 * 驱动不依赖 HAL；ISR/主循环共享时，调用者必须保护整个操作。
 * data 不得与队列存储重叠。零长度操作允许 data 为 NULL。
 * 批量操作全部成功或全部失败，失败不修改队列/目标数据。
 */
ringbuffer_status_t ringbuffer_init(ringbuffer_t *rb, uint8_t *storage, size_t capacity);
ringbuffer_status_t ringbuffer_write(ringbuffer_t *rb, const uint8_t *data, size_t num);
ringbuffer_status_t ringbuffer_read(ringbuffer_t *rb, uint8_t *data, size_t num);
ringbuffer_status_t ringbuffer_discard(ringbuffer_t *rb);

#endif
