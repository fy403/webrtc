/*
 * 状态指示灯（WS2812 RGB，ESP32-S3-DevKitC-1 板载灯，数据脚 GPIO48）
 * 注意：同型号 v1.1 板子的板载灯接的是 GPIO38，本板实测为 GPIO48。
 * 由 CONFIG_XRTC_STATUS_LED_GPIO 决定，见 GPIO_MAP.md。
 *
 * 用 RMT 外设产生 WS2812 单线时序（GRB 顺序，800kHz）。
 * 收到有效 CRSF 帧时闪一次绿灯（带最小间隔限频）；set(1)/set(0) 常亮/常灭。
 *
 * 原实现按普通 GPIO 高低电平点亮，但 DevKitC-1 的板载灯是 WS2812，
 * 普通电平点不亮，故改为 RMT 驱动。
 */
#include "status_led.h"

#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "status_led";

/* 8MHz：1 tick = 0.125us，便于对齐 WS2812 的 0.4/0.85/0.8/0.45us */
#define WS2812_RES_HZ 8000000

static rmt_channel_handle_t s_chan = NULL;
static rmt_encoder_handle_t s_copy_enc = NULL;
static int s_gpio = -1;
static int64_t s_last_pulse_us = 0;
static bool s_off_pending = false;
static esp_timer_handle_t s_off_timer = NULL;

static void ws2812_write(uint8_t r, uint8_t g, uint8_t b)
{
    if (s_chan == NULL || s_copy_enc == NULL) {
        return;
    }

    /* WS2812 数据顺序 GRB，每字节高位在前，每 bit 一个 RMT symbol */
    uint8_t data[3] = {g, r, b};
    rmt_symbol_word_t symbols[24 + 1];
    int si = 0;
    for (int byte = 0; byte < 3; byte++) {
        for (int bit = 7; bit >= 0; bit--) {
            bool one = (data[byte] >> bit) & 1;
            /* 逻辑1：高 0.8us(6 tick) + 低 0.45us(4 tick) */
            /* 逻辑0：高 0.4us(3 tick) + 低 0.85us(7 tick) */
            symbols[si].duration0 = one ? 6 : 3;
            symbols[si].level0 = 1;
            symbols[si].duration1 = one ? 4 : 7;
            symbols[si].level1 = 0;
            si++;
        }
    }
    /* 复位码：低电平 > 50us（8MHz -> 60us = 480 tick） */
    symbols[si].duration0 = 0;
    symbols[si].level0 = 0;
    symbols[si].duration1 = 480;
    symbols[si].level1 = 0;

    rmt_transmit_config_t tx_cfg = {0};
    if (rmt_transmit(s_chan, s_copy_enc, symbols, sizeof(symbols), &tx_cfg) == ESP_OK) {
        rmt_tx_wait_all_done(s_chan, pdMS_TO_TICKS(50));
    }
}

static void led_off_cb(void *arg)
{
    ws2812_write(0, 0, 0); /* 熄灭 */
    s_off_pending = false;
}

esp_err_t status_led_init(void)
{
    s_gpio = CONFIG_XRTC_STATUS_LED_GPIO;
    if (s_gpio < 0) {
        ESP_LOGI(TAG, "status LED disabled (gpio=%d)", s_gpio);
        return ESP_OK;
    }

    rmt_tx_channel_config_t tx_cfg = {
        .gpio_num = (gpio_num_t)s_gpio,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = WS2812_RES_HZ,
        .mem_block_symbols = 64,
        .trans_queue_depth = 4,
        .flags = {0},
    };
    esp_err_t err = rmt_new_tx_channel(&tx_cfg, &s_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "rmt_new_tx_channel failed: %s", esp_err_to_name(err));
        s_chan = NULL;
        return err;
    }
    rmt_enable(s_chan);

    rmt_copy_encoder_config_t copy_cfg = {};
    err = rmt_new_copy_encoder(&copy_cfg, &s_copy_enc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "rmt_new_copy_encoder failed: %s", esp_err_to_name(err));
        return err;
    }

    const esp_timer_create_args_t targs = {
        .callback = led_off_cb,
        .name = "status_led_off",
    };
    err = esp_timer_create(&targs, &s_off_timer);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_timer_create failed: %s", esp_err_to_name(err));
        return err;
    }

    ws2812_write(0, 0, 0); /* 初始熄灭 */
    ESP_LOGI(TAG, "status LED (WS2812) ready on GPIO%d (pulse=%dms, min interval=%dms)",
             s_gpio, CONFIG_XRTC_STATUS_LED_PULSE_MS,
             CONFIG_XRTC_STATUS_LED_MIN_INTERVAL_MS);
    return ESP_OK;
}

void status_led_pulse(void)
{
    if (s_gpio < 0 || s_off_timer == NULL) {
        return;
    }
    int64_t now = esp_timer_get_time();
    if (now - s_last_pulse_us < (int64_t)CONFIG_XRTC_STATUS_LED_MIN_INTERVAL_MS * 1000) {
        return; /* 限频 */
    }
    s_last_pulse_us = now;

    ws2812_write(0, 64, 0); /* 绿色闪一下 */
    if (s_off_pending) {
        esp_timer_stop(s_off_timer);
    }
    s_off_pending = true;
    esp_timer_start_once(s_off_timer, (int64_t)CONFIG_XRTC_STATUS_LED_PULSE_MS * 1000);
}

void status_led_set(int on)
{
    if (s_gpio < 0) {
        return;
    }
    if (s_off_pending) {
        esp_timer_stop(s_off_timer);
        s_off_pending = false;
    }
    if (on) {
        ws2812_write(0, 64, 0); /* 常亮绿 */
    } else {
        ws2812_write(0, 0, 0);  /* 熄灭 */
    }
}
