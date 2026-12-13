#include "pwm_out.h"

#include <string.h>

#include "driver/ledc.h"
#include "driver/mcpwm_prelude.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "pwm_out";

/* 16 路 PWM 输出引脚：CH1~CH8 走 LEDC，CH9~CH16 走 MCPWM；均来自 menuconfig */
static const int s_pwm_gpios[XRTC_PWM_COUNT] = {
    CONFIG_XRTC_PWM_CH1_GPIO,
    CONFIG_XRTC_PWM_CH2_GPIO,
    CONFIG_XRTC_PWM_CH3_GPIO,
    CONFIG_XRTC_PWM_CH4_GPIO,
    CONFIG_XRTC_PWM_CH5_GPIO,
    CONFIG_XRTC_PWM_CH6_GPIO,
    CONFIG_XRTC_PWM_CH7_GPIO,
    CONFIG_XRTC_PWM_CH8_GPIO,
    CONFIG_XRTC_GPIO_OUT1_GPIO,
    CONFIG_XRTC_GPIO_OUT2_GPIO,
    CONFIG_XRTC_GPIO_OUT3_GPIO,
    CONFIG_XRTC_GPIO_OUT4_GPIO,
    CONFIG_XRTC_GPIO_OUT5_GPIO,
    CONFIG_XRTC_GPIO_OUT6_GPIO,
    CONFIG_XRTC_GPIO_OUT7_GPIO,
    CONFIG_XRTC_GPIO_OUT8_GPIO,
};

/* MCPWM：2 组 timer、4 个 operator（每 operator 2 个比较器/生成器）驱动后 8 路 */
#define MCPWM_TIMER_RES_HZ   1000000  /* 1us/tick */
#define MCPWM_TIMER_COUNT    2
#define MCPWM_OPER_COUNT     4

static mcpwm_timer_handle_t s_mcpwm_timer[MCPWM_TIMER_COUNT];
static mcpwm_oper_handle_t s_mcpwm_oper[MCPWM_OPER_COUNT];
static mcpwm_cmpr_handle_t s_mcpwm_cmpr[XRTC_MCPWM_PWM_COUNT];
static mcpwm_gen_handle_t s_mcpwm_gen[XRTC_MCPWM_PWM_COUNT];

static xrtc_pwm_state_t s_pwm[XRTC_PWM_COUNT];
static uint16_t s_last_ch[CRSF_CHANNEL_COUNT];

static volatile bool s_failsafe = true;
/* 保护 64 位时间戳与 failsafe 标志的跨任务访问（crsf_rx 任务写、monitor 任务读） */
static portMUX_TYPE s_state_mux = portMUX_INITIALIZER_UNLOCKED;
static int64_t s_last_frame_us = 0;
static uint32_t s_frame_count = 0;
static uint32_t s_max_duty = 0;
static uint32_t s_period_us = 20000;
static xrtc_watchdog_tick_cb_t s_watchdog_tick_cb = NULL;
static void *s_watchdog_tick_arg = NULL;

static uint32_t us_to_duty(uint32_t us)
{
    if (s_period_us == 0) {
        return 0;
    }
    if (us >= s_period_us) {
        return s_max_duty;
    }
    return (uint32_t)(((uint64_t)us * s_max_duty) / s_period_us);
}

static void pwm_set_pulse(int index, uint32_t us)
{
    if (index < XRTC_LEDC_PWM_COUNT) {
        uint32_t duty = us_to_duty(us);
        ledc_set_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)index, duty);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)index);
    } else {
        int mcpwm_index = index - XRTC_LEDC_PWM_COUNT;
        if (s_mcpwm_cmpr[mcpwm_index] != NULL) {
            mcpwm_comparator_set_compare_value(s_mcpwm_cmpr[mcpwm_index], us);
        }
    }
    s_pwm[index].pulse_us = us;
}

uint32_t pwm_out_channel_to_us(uint16_t raw)
{
    uint32_t vmin = (uint32_t)CONFIG_XRTC_CRSF_VALUE_MIN;
    uint32_t vmax = (uint32_t)CONFIG_XRTC_CRSF_VALUE_MAX;
    uint32_t pmin = (uint32_t)CONFIG_XRTC_PWM_MIN_US;
    uint32_t pmax = (uint32_t)CONFIG_XRTC_PWM_MAX_US;

    if (vmax <= vmin || raw <= vmin) {
        return pmin;
    }
    if (raw >= vmax) {
        return pmax;
    }
    return pmin + (uint32_t)(((uint64_t)(raw - vmin) * (uint64_t)(pmax - pmin)) / (vmax - vmin));
}

uint16_t pwm_out_neutral_raw(void)
{
    int32_t vmin = CONFIG_XRTC_CRSF_VALUE_MIN;
    int32_t vmax = CONFIG_XRTC_CRSF_VALUE_MAX;
    int32_t pmin = CONFIG_XRTC_PWM_MIN_US;
    int32_t pmax = CONFIG_XRTC_PWM_MAX_US;
    int32_t neutral = CONFIG_XRTC_PWM_NEUTRAL_US;

    if (vmax <= vmin || pmax <= pmin) {
        return (uint16_t)vmin;
    }

    int64_t raw = (int64_t)vmin +
                  (((int64_t)(neutral - pmin) * (vmax - vmin) + (pmax - pmin) / 2) /
                   (pmax - pmin));
    if (raw < vmin) {
        raw = vmin;
    }
    if (raw > vmax) {
        raw = vmax;
    }
    return (uint16_t)raw;
}

/** CH9~CH16 的 MCPWM 硬件 PWM：与 LEDC 同为 50Hz、脉宽直接以 us 为比较值 */
static esp_err_t mcpwm_pwm_init(uint32_t neutral_us)
{
    for (int g = 0; g < MCPWM_TIMER_COUNT; g++) {
        mcpwm_timer_config_t timer_cfg = {
            .group_id = g,
            .clk_src = MCPWM_TIMER_CLK_SRC_DEFAULT,
            .resolution_hz = MCPWM_TIMER_RES_HZ,
            .period_ticks = s_period_us,
            .count_mode = MCPWM_TIMER_COUNT_MODE_UP,
        };
        ESP_ERROR_CHECK(mcpwm_new_timer(&timer_cfg, &s_mcpwm_timer[g]));
    }

    for (int i = 0; i < MCPWM_OPER_COUNT; i++) {
        int group = i / 3;  /* 前 3 个 operator 在 group0，第 4 个在 group1 */
        mcpwm_operator_config_t oper_cfg = {
            .group_id = group,
        };
        ESP_ERROR_CHECK(mcpwm_new_operator(&oper_cfg, &s_mcpwm_oper[i]));
        ESP_ERROR_CHECK(mcpwm_operator_connect_timer(s_mcpwm_oper[i], s_mcpwm_timer[group]));
    }

    for (int i = 0; i < XRTC_MCPWM_PWM_COUNT; i++) {
        int gpio = s_pwm_gpios[XRTC_LEDC_PWM_COUNT + i];
        if (gpio < 0) {
            ESP_LOGW(TAG, "CH%d MCPWM 引脚未配置(<0)，跳过", XRTC_LEDC_PWM_COUNT + i + 1);
            continue;
        }
        int oper = i / 2;  /* 每 operator 2 个 comparator / generator */
        mcpwm_comparator_config_t cmpr_cfg = {
            .flags.update_cmp_on_tez = true,
        };
        ESP_ERROR_CHECK(mcpwm_new_comparator(s_mcpwm_oper[oper], &cmpr_cfg, &s_mcpwm_cmpr[i]));

        mcpwm_generator_config_t gen_cfg = {
            .gen_gpio_num = gpio,
        };
        ESP_ERROR_CHECK(mcpwm_new_generator(s_mcpwm_oper[oper], &gen_cfg, &s_mcpwm_gen[i]));

        ESP_ERROR_CHECK(mcpwm_comparator_set_compare_value(s_mcpwm_cmpr[i], neutral_us));
        /* 计数归零拉高、达到比较值拉低 -> 与 LEDC 一致的 50Hz 舵机 PWM */
        ESP_ERROR_CHECK(mcpwm_generator_set_action_on_timer_event(s_mcpwm_gen[i],
            MCPWM_GEN_TIMER_EVENT_ACTION(MCPWM_TIMER_DIRECTION_UP, MCPWM_TIMER_EVENT_EMPTY, MCPWM_GEN_ACTION_HIGH)));
        ESP_ERROR_CHECK(mcpwm_generator_set_action_on_compare_event(s_mcpwm_gen[i],
            MCPWM_GEN_COMPARE_EVENT_ACTION(MCPWM_TIMER_DIRECTION_UP, s_mcpwm_cmpr[i], MCPWM_GEN_ACTION_LOW)));
    }

    for (int g = 0; g < MCPWM_TIMER_COUNT; g++) {
        ESP_ERROR_CHECK(mcpwm_timer_enable(s_mcpwm_timer[g]));
        ESP_ERROR_CHECK(mcpwm_timer_start_stop(s_mcpwm_timer[g], MCPWM_TIMER_START_NO_STOP));
    }
    return ESP_OK;
}

esp_err_t pwm_out_init(void)
{
    s_period_us = (CONFIG_XRTC_PWM_FREQ_HZ > 0) ? (1000000UL / (uint32_t)CONFIG_XRTC_PWM_FREQ_HZ) : 20000;
    s_max_duty = (1UL << CONFIG_XRTC_PWM_DUTY_RES_BITS) - 1;

    ESP_LOGI(TAG, "PWM: %dHz, %d~%dus, neutral=%dus, duty res=%dbit, timer=%d",
             CONFIG_XRTC_PWM_FREQ_HZ, CONFIG_XRTC_PWM_MIN_US, CONFIG_XRTC_PWM_MAX_US,
             CONFIG_XRTC_PWM_NEUTRAL_US, CONFIG_XRTC_PWM_DUTY_RES_BITS, CONFIG_XRTC_PWM_TIMER_INDEX);

    ledc_timer_config_t timer_cfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = (ledc_timer_bit_t)CONFIG_XRTC_PWM_DUTY_RES_BITS,
        .timer_num = (ledc_timer_t)CONFIG_XRTC_PWM_TIMER_INDEX,
        .freq_hz = (uint32_t)CONFIG_XRTC_PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    esp_err_t err = ledc_timer_config(&timer_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_timer_config failed: %s", esp_err_to_name(err));
        return err;
    }

    for (int i = 0; i < XRTC_PWM_COUNT; i++) {
        s_pwm[i].gpio = s_pwm_gpios[i];
        s_pwm[i].raw = 0;
        s_pwm[i].pulse_us = 0;
    }

    for (int i = 0; i < XRTC_LEDC_PWM_COUNT; i++) {
        if (s_pwm_gpios[i] < 0) {
            ESP_LOGW(TAG, "CH%d PWM 引脚未配置(<0)，跳过", i + 1);
            continue;
        }

        ledc_channel_config_t ch_cfg = {
            .gpio_num = s_pwm_gpios[i],
            .speed_mode = LEDC_LOW_SPEED_MODE,
            .channel = (ledc_channel_t)i,
            .intr_type = LEDC_INTR_DISABLE,
            .timer_sel = (ledc_timer_t)CONFIG_XRTC_PWM_TIMER_INDEX,
            .duty = 0,
            .hpoint = 0,
        };
        err = ledc_channel_config(&ch_cfg);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "CH%d ledc_channel_config(gpio=%d) failed: %s",
                     i + 1, s_pwm_gpios[i], esp_err_to_name(err));
        }
    }

    esp_err_t mcpwm_err = mcpwm_pwm_init((uint32_t)CONFIG_XRTC_PWM_NEUTRAL_US);
    if (mcpwm_err != ESP_OK) {
        return mcpwm_err;
    }

    pwm_out_failsafe("init");
    return ESP_OK;
}

void pwm_out_apply(const uint16_t ch[CRSF_CHANNEL_COUNT])
{
    if (ch == NULL) {
        return;
    }

    memcpy(s_last_ch, ch, sizeof(s_last_ch));

    taskENTER_CRITICAL(&s_state_mux);
    s_failsafe = false;
    s_last_frame_us = esp_timer_get_time();
    s_frame_count++;
    taskEXIT_CRITICAL(&s_state_mux);

    for (int i = 0; i < XRTC_PWM_COUNT; i++) {
        s_pwm[i].raw = ch[i];
        if (s_pwm_gpios[i] >= 0) {
            pwm_set_pulse(i, pwm_out_channel_to_us(ch[i]));
        }
    }

}

void pwm_out_failsafe(const char *reason)
{
    uint32_t neutral = (uint32_t)CONFIG_XRTC_PWM_NEUTRAL_US;

    for (int i = 0; i < XRTC_PWM_COUNT; i++) {
        s_pwm[i].raw = 0;
        if (s_pwm_gpios[i] >= 0) {
            pwm_set_pulse(i, neutral);
        }
    }
    taskENTER_CRITICAL(&s_state_mux);
    s_failsafe = true;
    taskEXIT_CRITICAL(&s_state_mux);
    ESP_LOGW(TAG, "FAILSAFE(%s): 16CH PWM=%uus", (reason != NULL) ? reason : "-", (unsigned)neutral);

    /* 立即让 UART 镜像输出安全帧，不等下一个 20ms 看门狗周期；
       否则这 20ms（以及后续周期）里 UART 仍会重复失控前的最后一帧 */
    if (s_watchdog_tick_cb != NULL) {
        s_watchdog_tick_cb(true, s_watchdog_tick_arg);
    }
}

bool pwm_out_is_failsafe(void)
{
    taskENTER_CRITICAL(&s_state_mux);
    bool v = s_failsafe;
    taskEXIT_CRITICAL(&s_state_mux);
    return v;
}

int64_t pwm_out_last_frame_us(void)
{
    taskENTER_CRITICAL(&s_state_mux);
    int64_t v = s_last_frame_us;
    taskEXIT_CRITICAL(&s_state_mux);
    return v;
}

uint32_t pwm_out_frame_count(void)
{
    return s_frame_count;
}

const xrtc_pwm_state_t *pwm_out_pwm_states(void)
{
    return s_pwm;
}

const uint16_t *pwm_out_last_channels(void)
{
    return s_last_ch;
}

static void pwm_out_monitor_task(void *arg)
{
    const TickType_t period_ticks = pdMS_TO_TICKS(CONFIG_XRTC_WATCHDOG_CHECK_MS);
    const int64_t timeout_us = (int64_t)CONFIG_XRTC_CRSF_FRAME_TIMEOUT_MS * 1000;
    int64_t last_log_us = 0;

    while (1) {
        vTaskDelay(period_ticks);

        int64_t now = esp_timer_get_time();
        bool timeout_hit = false;
        taskENTER_CRITICAL(&s_state_mux);
        if (timeout_us > 0 && !s_failsafe && s_last_frame_us > 0 &&
            (now - s_last_frame_us) > timeout_us) {
            timeout_hit = true;
        }
        bool failsafe_active = s_failsafe;
        taskEXIT_CRITICAL(&s_state_mux);

        if (timeout_hit) {
            /* 内部立即刷新 UART 安全帧，本周期不再重复写 UART */
            pwm_out_failsafe("frame timeout");
        } else if (s_watchdog_tick_cb != NULL) {
            /* 只要处于失败保护，每周期都输出居中帧，不能残留失控前的最后一帧 */
            s_watchdog_tick_cb(failsafe_active, s_watchdog_tick_arg);
        }

#if CONFIG_XRTC_STATUS_LOG_INTERVAL_MS > 0
        if (now - last_log_us >= (int64_t)CONFIG_XRTC_STATUS_LOG_INTERVAL_MS * 1000) {
            last_log_us = now;
            const xrtc_pwm_state_t *pwm = pwm_out_pwm_states();
            ESP_LOGI(TAG, "frames=%u failsafe=%d | PWM:", (unsigned)s_frame_count, (int)s_failsafe);
            for (int i = 0; i < XRTC_PWM_COUNT; i++) {
                ESP_LOGI(TAG, "  CH%d gpio=%d raw=%u %uus", i + 1, pwm[i].gpio,
                         (unsigned)pwm[i].raw, (unsigned)pwm[i].pulse_us);
            }
        }
#endif
    }
}

void pwm_out_set_watchdog_tick_cb(xrtc_watchdog_tick_cb_t cb, void *arg)
{
    s_watchdog_tick_cb = cb;
    s_watchdog_tick_arg = arg;
}

void pwm_out_start_monitor(void)
{
    xTaskCreate(pwm_out_monitor_task, "pwm_monitor", 3072, NULL, 4, NULL);
}
