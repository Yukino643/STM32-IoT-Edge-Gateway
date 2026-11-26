#include "ringbuffer.h"

static int valid(const ringbuffer_t *rb)
{
    return rb != NULL && rb->buffer != NULL && rb->capacity != 0U &&
           rb->w < rb->capacity && rb->r < rb->capacity && rb->count <= rb->capacity;
}

ringbuffer_status_t ringbuffer_init(ringbuffer_t *rb, uint8_t *storage, size_t capacity)
{
    if (rb == NULL || storage == NULL || capacity == 0U) {
        return RB_INVALID_ARGUMENT;
    }
    rb->buffer = storage;
    rb->capacity = capacity;
    rb->w = 0U;
    rb->r = 0U;
    rb->count = 0U;
    return RB_OK;
}

ringbuffer_status_t ringbuffer_write(ringbuffer_t *rb, const uint8_t *data, size_t num)
{
    if (!valid(rb) || (data == NULL && num != 0U)) {
        return RB_INVALID_ARGUMENT;
    }
    if (num > rb->capacity - rb->count) {
        return RB_FULL;
    }
    for (size_t i = 0U; i < num; ++i) {
        rb->buffer[rb->w] = data[i];
        if (++rb->w == rb->capacity) {
            rb->w = 0U;
        }
    }
    rb->count += num;
    return RB_OK;
}

ringbuffer_status_t ringbuffer_read(ringbuffer_t *rb, uint8_t *data, size_t num)
{
    if (!valid(rb) || (data == NULL && num != 0U)) {
        return RB_INVALID_ARGUMENT;
    }
    if (num > rb->count) {
        return RB_EMPTY;
    }
    for (size_t i = 0U; i < num; ++i) {
        data[i] = rb->buffer[rb->r];
        if (++rb->r == rb->capacity) {
            rb->r = 0U;
        }
    }
    rb->count -= num;
    return RB_OK;
}

ringbuffer_status_t ringbuffer_discard(ringbuffer_t *rb)
{
    if (!valid(rb)) {
        return RB_INVALID_ARGUMENT;
    }
    rb->r = rb->w;
    rb->count = 0U;
    return RB_OK;
}
