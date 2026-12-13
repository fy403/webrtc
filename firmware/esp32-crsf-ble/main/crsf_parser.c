#include "crsf_parser.h"

#include <string.h>

typedef enum {
    ST_SYNC = 0,   /* 等待同步字 0xC8 */
    ST_LEN,        /* 读取长度字节 */
    ST_PAYLOAD     /* 读取 type + payload + crc */
} parser_state_t;

static parser_state_t s_state = ST_SYNC;
static uint8_t s_len = 0;
static uint8_t s_buf[CRSF_FRAME_PAYLOAD_MAX];
static size_t s_idx = 0;
static crsf_stats_t s_stats;
static crsf_frame_cb_t s_frame_cb = NULL;
static void *s_frame_cb_arg = NULL;

/** 从位流中按 LSB-first 顺序取出 bit_count 位（与 Java writeBits 一致） */
static uint16_t unpack_bits(const uint8_t *data, int bit_offset, int bit_count)
{
    uint32_t value = 0;
    for (int i = 0; i < bit_count; i++) {
        int bit = bit_offset + i;
        if (data[bit >> 3] & (1u << (bit & 7))) {
            value |= (1u << i);
        }
    }
    return (uint16_t)value;
}

uint8_t crsf_crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0xD5) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

void crsf_build_channels_frame(const uint16_t channels[CRSF_CHANNEL_COUNT],
                               uint8_t frame[CRSF_CHANNELS_FRAME_SIZE])
{
    if (channels == NULL || frame == NULL) {
        return;
    }

    memset(frame, 0, CRSF_CHANNELS_FRAME_SIZE);
    frame[0] = CRSF_SYNC_BYTE;
    frame[1] = CRSF_CHANNELS_LEN;
    frame[2] = CRSF_TYPE_CHANNELS;

    for (int i = 0; i < CRSF_CHANNEL_COUNT; i++) {
        uint32_t bitpos = (uint32_t)i * 11;
        uint16_t value = channels[i] & 0x7FF;
        for (int b = 0; b < 11; b++) {
            if (value & (1u << b)) {
                frame[3 + (bitpos >> 3)] |= (uint8_t)(1u << (bitpos & 7));
            }
            bitpos++;
        }
    }
    frame[CRSF_CHANNELS_FRAME_SIZE - 1] = crsf_crc8(&frame[2], CRSF_CHANNELS_LEN - 1);
}

void crsf_parser_init(void)
{
    s_state = ST_SYNC;
    s_len = 0;
    s_idx = 0;
    memset(&s_stats, 0, sizeof(s_stats));
}

/** 一帧接收完成后的校验与解包，返回 true 表示得到有效通道帧 */
static bool crsf_handle_frame(uint16_t out[CRSF_CHANNEL_COUNT])
{
    uint8_t crc = crsf_crc8(s_buf, (size_t)s_len - 1);
    if (crc != s_buf[s_len - 1]) {
        s_stats.frames_crc_err++;
        return false;
    }

    if (s_buf[0] != CRSF_TYPE_CHANNELS || s_len != CRSF_CHANNELS_LEN) {
        s_stats.frames_other++;
        return false;
    }

    const uint8_t *payload = &s_buf[1]; /* 跳过 type */
    for (int i = 0; i < CRSF_CHANNEL_COUNT; i++) {
        out[i] = unpack_bits(payload, i * 11, 11);
    }
    s_stats.frames_ok++;

    if (s_frame_cb != NULL) {
        uint8_t frame[CRSF_FRAME_SIZE_MAX];
        frame[0] = CRSF_SYNC_BYTE;
        frame[1] = s_len;
        memcpy(&frame[2], s_buf, s_len);
        s_frame_cb(frame, (size_t)s_len + 2, s_frame_cb_arg);
    }
    return true;
}

bool crsf_parser_feed_byte(uint8_t byte, uint16_t out[CRSF_CHANNEL_COUNT])
{
    s_stats.bytes_in++;

    switch (s_state) {
    case ST_SYNC:
        if (byte == CRSF_SYNC_BYTE) {
            s_state = ST_LEN;
        } else {
            s_stats.bytes_dropped++;
        }
        return false;

    case ST_LEN:
        if (byte < 3 || byte > CRSF_FRAME_PAYLOAD_MAX) {
            s_stats.bytes_dropped++;
            /* 连续同步字时把当前字节当作新的同步字处理 */
            s_state = (byte == CRSF_SYNC_BYTE) ? ST_LEN : ST_SYNC;
            return false;
        }
        s_len = byte;
        s_idx = 0;
        s_state = ST_PAYLOAD;
        return false;

    case ST_PAYLOAD:
    default:
        s_buf[s_idx++] = byte;
        if (s_idx >= s_len) {
            bool ok = crsf_handle_frame(out);
            s_state = ST_SYNC;
            s_idx = 0;
            return ok;
        }
        return false;
    }
}

size_t crsf_parser_feed(const uint8_t *buf, size_t len, uint16_t out[CRSF_CHANNEL_COUNT])
{
    size_t frames = 0;
    if (buf == NULL) {
        return 0;
    }
    for (size_t i = 0; i < len; i++) {
        if (crsf_parser_feed_byte(buf[i], out)) {
            frames++;
        }
    }
    return frames;
}

void crsf_parser_set_frame_callback(crsf_frame_cb_t cb, void *arg)
{
    s_frame_cb = cb;
    s_frame_cb_arg = arg;
}

void crsf_parser_get_stats(crsf_stats_t *out)
{
    if (out != NULL) {
        *out = s_stats;
    }
}

void crsf_parser_reset_stats(void)
{
    memset(&s_stats, 0, sizeof(s_stats));
}
