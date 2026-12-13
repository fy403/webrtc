/*
 * CRSF 协议解析（字节流状态机）
 *
 * 帧格式（与 Java 端 CrsfEncoder 保持一致）：
 *   [0xC8][len][type][payload...][crc8]
 *   RC_CHANNELS_PACKED(type=0x16): len=24 = type(1) + payload(22) + crc(1)
 *   payload 为 16 个通道、每通道 11bit 小端位打包，共 176bit = 22 字节
 *   CRC8 多项式 0xD5，初值 0，覆盖 type + payload（即 len 字节中的前 len-1 个）
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CRSF_CHANNEL_COUNT      16
#define CRSF_SYNC_BYTE          0xC8
#define CRSF_TYPE_CHANNELS      0x16
/** len 字段值：type(1) + payload(22) + crc(1) */
#define CRSF_CHANNELS_LEN       24
/** 单帧最大接收长度（len 字段上限） */
#define CRSF_FRAME_PAYLOAD_MAX  62
/** 完整帧最大字节数：sync(1) + len(1) + len */
#define CRSF_FRAME_SIZE_MAX     (CRSF_FRAME_PAYLOAD_MAX + 2)
/** RC_CHANNELS_PACKED 完整帧字节数：sync + len + 24 */
#define CRSF_CHANNELS_FRAME_SIZE (CRSF_CHANNELS_LEN + 2)

/** 完整有效 CRSF 帧回调，frame 包含 sync/len/type/payload/crc */
typedef void (*crsf_frame_cb_t)(const uint8_t *frame, size_t len, void *arg);

typedef struct {
    uint32_t frames_ok;        /* 解析成功的通道帧数 */
    uint32_t frames_crc_err;   /* CRC 校验失败帧数 */
    uint32_t frames_other;     /* 非通道帧（其它 type）数 */
    uint32_t bytes_in;         /* 输入字节数 */
    uint32_t bytes_dropped;    /* 丢弃字节数（非同步/非法长度） */
} crsf_stats_t;

void crsf_parser_init(void);

/**
 * 喂入一段字节流。
 * @param buf 输入数据
 * @param len 输入长度
 * @param out 长度 16 的通道数组，成功解析时写入最新的 16 通道原始值
 * @return 本次解析出的完整有效通道帧数量（0 或更多）
 */
size_t crsf_parser_feed(const uint8_t *buf, size_t len, uint16_t out[CRSF_CHANNEL_COUNT]);

/** 喂入单个字节，返回 true 表示本字节完成了一帧有效通道帧 */
bool crsf_parser_feed_byte(uint8_t byte, uint16_t out[CRSF_CHANNEL_COUNT]);

/** CRSF CRC8（多项式 0xD5，初值 0） */
uint8_t crsf_crc8(const uint8_t *data, size_t len);

/** 由 16 个原始通道值构造 26 字节 RC_CHANNELS 帧 */
void crsf_build_channels_frame(const uint16_t channels[CRSF_CHANNEL_COUNT],
                               uint8_t frame[CRSF_CHANNELS_FRAME_SIZE]);

/** 注册完整有效帧回调；传入 NULL 可取消 */
void crsf_parser_set_frame_callback(crsf_frame_cb_t cb, void *arg);

void crsf_parser_get_stats(crsf_stats_t *out);
void crsf_parser_reset_stats(void);

#ifdef __cplusplus
}
#endif
