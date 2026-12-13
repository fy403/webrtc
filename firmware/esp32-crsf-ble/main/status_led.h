/*
 * 状态指示灯：收到有效 CRSF 信号时闪一次，带最小间隔限频
 *
 * 连续接收（约 50Hz）时若每次都点亮，灯会常亮看不出"信号来了"。
 * 因此 pulse() 内置限频：距上次闪灯不足 XRTC_STATUS_LED_MIN_INTERVAL_MS
 * 时忽略本次请求，保证灯以受限频率闪烁，肉眼可辨。
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 初始化状态灯 GPIO（CONFIG_XRTC_STATUS_LED_GPIO < 0 时禁用）。 */
esp_err_t status_led_init(void);

/**
 * 请求闪灯一次。受最小间隔限频：连续调用只在间隔足够时真正点亮。
 * 典型用法：每解析出一帧有效 CRSF 就调一次。
 */
void status_led_pulse(void);

/** 常亮/常灭（on=1 亮，on=0 灭），用于连接等稳态指示。 */
void status_led_set(int on);

#ifdef __cplusplus
}
#endif
