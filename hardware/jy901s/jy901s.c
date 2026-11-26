#include "jy901s.h"

/* 移植自用户库 jy901s_drive.c 的接收协议，不绑定具体芯片。
 * 55 TYPE D0..D7 SUM：11 字节，小端，前 10 字节累加取低 8 位。
 */
#define FRAME_SIZE 11U
#define FRAME_HEAD 0x55U
#define FRAME_ANGLE 0x53U

static uint8_t frame[FRAME_SIZE];
static uint8_t used;
static bool angle_pending;
static jy901s_angle_t latest;
static jy901s_stats_t counters;

static float decode_angle(uint8_t low, uint8_t high)
{
    uint32_t raw = (uint32_t)low | ((uint32_t)high << 8);
    /* 显式符号扩展，避免超范围无符号转有符号的实现相关行为。 */
    int32_t signed_raw = (raw >= 32768U) ? (int32_t)raw - 65536 : (int32_t)raw;
    return (float)signed_raw * (180.0f / 32768.0f);
}

void jy901s_init(void)
{
    used = 0U;
    angle_pending = false;
    memset(&latest, 0, sizeof(latest));
    memset(&counters, 0, sizeof(counters));
}

void jy901s_reset_parser(void)
{
    used = 0U;
}

jy901s_status_t jy901s_input_byte(uint8_t byte)
{
    uint8_t sum = 0U;
    uint8_t start;
    if ((used == 0U) && (byte != FRAME_HEAD)) {
        return JY901S_NO_DATA;
    }
    frame[used++] = byte;
    if (used < FRAME_SIZE) {
        return JY901S_NO_DATA;
    }
    for (uint8_t i = 0U; i < FRAME_SIZE - 1U; ++i) {
        sum = (uint8_t)(sum + frame[i]);
    }
    if ((sum == frame[FRAME_SIZE - 1U]) &&
        (frame[1] >= 0x50U) && (frame[1] <= 0x5FU)) {
        ++counters.valid_frames;
        if (frame[1] == FRAME_ANGLE) {
            latest.roll = decode_angle(frame[2], frame[3]);
            latest.pitch = decode_angle(frame[4], frame[5]);
            latest.yaw = decode_angle(frame[6], frame[7]);
            latest.sequence = ++counters.angle_frames;
            angle_pending = true;
        }
        used = 0U;
        return JY901S_OK;
    }
    ++counters.checksum_errors;
    /* 保留下一个候选帧头，在丢字节或噪声后重新同步。
     * 载荷中的 0x55 不会立即重启解析，避免截断正常帧。
     */
    for (start = 1U; start < FRAME_SIZE; ++start) {
        if (frame[start] == FRAME_HEAD) {
            break;
        }
    }
    used = (uint8_t)(FRAME_SIZE - start);
    if (used != 0U) {
        memmove(frame, &frame[start], used);
    }
    return JY901S_BAD_CHECKSUM;
}

jy901s_status_t jy901s_get_angle(jy901s_angle_t *angle)
{
    if (angle == NULL) {
        return JY901S_INVALID_ARGUMENT;
    }
    if (!angle_pending) {
        return JY901S_NO_DATA;
    }
    *angle = latest;
    angle_pending = false;
    return JY901S_OK;
}

jy901s_status_t jy901s_get_stats(jy901s_stats_t *stats)
{
    if (stats == NULL) {
        return JY901S_INVALID_ARGUMENT;
    }
    *stats = counters;
    return JY901S_OK;
}
