/*
 * 通道 -> 引脚 输出映射层
 *
 * CH1~CH16 : 全部为 PWM 连续量输出（默认 50Hz，1000~2000us）
 *            CH1~CH8  用 LEDC（8 个硬件通道）
 *            CH9~CH16 用 MCPWM（8 个 generator，与 LEDC 同样的脉宽映射）
 * 失败保护 : 超过 XRTC_CRSF_FRAME_TIMEOUT_MS 未收到有效帧 / BLE 断连，
 *            16 路全部回到中立脉宽
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "crsf_parser.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XRTC_LEDC_PWM_COUNT   8
#define XRTC_MCPWM_PWM_COUNT  8
#define XRTC_PWM_COUNT        (XRTC_LEDC_PWM_COUNT + XRTC_MCPWM_PWM_COUNT)

typedef struct {
    int gpio;           /* 输出引脚 */
    uint16_t raw;       /* CRSF 原始通道值 */
    uint32_t pulse_us;  /* 当前输出脉宽(us) */
} xrtc_pwm_state_t;

/** 初始化 LEDC PWM 与 GPIO 输出，并置为失败保护状态 */
esp_err_t pwm_out_init(void);

/** 应用一帧 16 通道数据（刷新 PWM 脉宽与 GPIO 电平，并更新看门狗时间戳） */
void pwm_out_apply(const uint16_t ch[CRSF_CHANNEL_COUNT]);

/** 进入失败保护：16 路 PWM 全部中立 */
void pwm_out_failsafe(const char *reason);

bool pwm_out_is_failsafe(void);
int64_t pwm_out_last_frame_us(void);
uint32_t pwm_out_frame_count(void);

/** CRSF 原始通道值 -> 脉宽(us) */
uint32_t pwm_out_channel_to_us(uint16_t raw);

/** 当前配置下，失败保护中立脉宽对应的 CRSF 原始通道值 */
uint16_t pwm_out_neutral_raw(void);

const xrtc_pwm_state_t *pwm_out_pwm_states(void);

/** 最近一次应用的 16 通道原始值（失败保护时保留最后一次的值） */
const uint16_t *pwm_out_last_channels(void);

/** 看门狗每周期回调，failsafe_active 表示当前处于失败保护（须持续输出安全帧） */
typedef void (*xrtc_watchdog_tick_cb_t)(bool failsafe_active, void *arg);

/** 注册与看门狗共用的周期回调，须在 pwm_out_start_monitor() 前调用 */
void pwm_out_set_watchdog_tick_cb(xrtc_watchdog_tick_cb_t cb, void *arg);

/** 启动失败保护监测任务 */
void pwm_out_start_monitor(void);

#ifdef __cplusplus
}
#endif
