#ifndef JY901S_H
#define JY901S_H

/* 共享类型必须先于统一头文件中的应用声明可见。 */
#include <stdint.h>

typedef enum {
    JY901S_OK = 0,
    JY901S_NO_DATA,
    JY901S_BAD_CHECKSUM,
    JY901S_INVALID_ARGUMENT,
    JY901S_STALE
} jy901s_status_t;

typedef struct {
    float roll;                 /* X，单位：度。 */
    float pitch;                /* Y，单位：度。 */
    float yaw;                  /* Z，单位：度。 */
    uint32_t sequence;
} jy901s_angle_t;

typedef struct {
    uint32_t valid_frames;
    uint32_t angle_frames;
    uint32_t checksum_errors;
} jy901s_stats_t;

/* 先定义共享类型，再汇入统一头文件，使应用层能引用这些类型。 */
#include "bsp_system.h"

/* 只在主循环调用；中断中的原始字节由外部UART/环形队列驱动隔离。 */
void jy901s_init(void);
/* 丢弃半帧以恢复同步，保留最新角度及统计。 */
void jy901s_reset_parser(void);
/* NO_DATA 表示未完成一帧；只有校验通过的 0x53 帧更新角度。 */
jy901s_status_t jy901s_input_byte(uint8_t byte);
/* 成功复制并消费新角度；空指针报错，无新角度返回 NO_DATA。 */
jy901s_status_t jy901s_get_angle(jy901s_angle_t *angle);
jy901s_status_t jy901s_get_stats(jy901s_stats_t *stats);

#endif
