/*
 * XRTC CRSF over BLE —— ESP32-S3 固件入口
 *
 * 数据流：手机(App) --BLE NUS 串口--> ESP32 --CRSF 解析--> 16 通道
 *         CH1~CH8  -> LEDC 50Hz 舵机 PWM
 *         CH9~CH16 -> GPIO 电平使能
 * 所有可调参数见 menuconfig（Component config -> XRTC CRSF BLE）
 */
#include <stdio.h>
#include <string.h>

#include "ble_uart.h"
#include "cli_console.h"
#include "crsf_parser.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "pwm_out.h"
#include "status_led.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "pwm_out.h"

#ifndef CONFIG_XRTC_UART_CRSF_INVERT_TX
#define CONFIG_XRTC_UART_CRSF_INVERT_TX 0
#endif

static const char *TAG = "xrtc_main";

static uint16_t s_channels[CRSF_CHANNEL_COUNT];

#if CONFIG_XRTC_UART_CRSF_MIRROR
static const uart_port_t s_crsf_uart = UART_NUM_1;
static bool s_crsf_uart_ready = false;
static portMUX_TYPE s_crsf_uart_mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t s_last_crsf_frame[CRSF_CHANNELS_FRAME_SIZE];
static size_t s_last_crsf_len = 0;
static bool s_has_crsf_frame = false;
static uint8_t s_center_frame[CRSF_CHANNELS_FRAME_SIZE];
static size_t s_center_frame_len = 0;

static void crsf_uart_write(const uint8_t *frame, size_t len)
{
    if (!s_crsf_uart_ready || frame == NULL || len == 0) {
        return;
    }

    int written = uart_write_bytes(s_crsf_uart, (const char *)frame, len);
    if (written != (int)len) {
        ESP_LOGW(TAG, "CRSF UART short write: %d/%u", written, (unsigned)len);
    }
}

/** 有效帧到达时只更新 last_frame；发送统一由看门狗周期回调完成 */
static void crsf_uart_on_frame(const uint8_t *frame, size_t len, void *arg)
{
    (void)arg;
    if (frame == NULL || len == 0 || len > sizeof(s_last_crsf_frame)) {
        return;
    }

    taskENTER_CRITICAL(&s_crsf_uart_mux);
    memcpy(s_last_crsf_frame, frame, len);
    s_last_crsf_len = len;
    s_has_crsf_frame = true;
    taskEXIT_CRITICAL(&s_crsf_uart_mux);
}

/**
 * 启动/失败保护时 UART 镜像发出的居中帧：16 通道全部为连续量中立值。
 * 不区分"前 8 连续量 / 后 8 GPIO 开关量"，也不使用 0/1 状态帧；
 * 这样无帧、失败保护、正常帧三种状态下 CH9~CH16 都停在中立，不会跳位置。
 */
static size_t crsf_uart_build_center_frame(uint8_t frame[CRSF_CHANNELS_FRAME_SIZE])
{
    uint16_t channels[CRSF_CHANNEL_COUNT];
    uint16_t neutral = pwm_out_neutral_raw();

    for (int i = 0; i < CRSF_CHANNEL_COUNT; i++) {
        channels[i] = neutral;
    }
    crsf_build_channels_frame(channels, frame);
    return CRSF_CHANNELS_FRAME_SIZE;
}

/** 复用 pwm_out 看门狗周期：失败保护期间持续输出居中帧，绝不残留失控前的最后一帧 */
static void crsf_uart_watchdog_tick(bool failsafe_active, void *arg)
{
    (void)arg;
    uint8_t frame[CRSF_CHANNELS_FRAME_SIZE];
    size_t len = 0;

    if (failsafe_active && s_center_frame_len > 0) {
        taskENTER_CRITICAL(&s_crsf_uart_mux);
        memcpy(s_last_crsf_frame, s_center_frame, s_center_frame_len);
        s_last_crsf_len = s_center_frame_len;
        s_has_crsf_frame = true;
        taskEXIT_CRITICAL(&s_crsf_uart_mux);
    }

    taskENTER_CRITICAL(&s_crsf_uart_mux);
    if (s_has_crsf_frame && s_last_crsf_len > 0) {
        memcpy(frame, s_last_crsf_frame, s_last_crsf_len);
        len = s_last_crsf_len;
    }
    taskEXIT_CRITICAL(&s_crsf_uart_mux);

    crsf_uart_write(frame, len);
}

static esp_err_t crsf_uart_init(void)
{
#if CONFIG_ESP_CONSOLE_UART_DEFAULT
    ESP_LOGW(TAG, "CRSF UART mirror uses GPIO%d/GPIO%d; console on UART0 may conflict",
             CONFIG_XRTC_UART_CRSF_TX_GPIO, CONFIG_XRTC_UART_CRSF_RX_GPIO);
#endif

    uart_config_t cfg = {
        .baud_rate = CONFIG_XRTC_UART_CRSF_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_APB,
    };
    ESP_ERROR_CHECK(uart_param_config(s_crsf_uart, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(s_crsf_uart,
                                 CONFIG_XRTC_UART_CRSF_TX_GPIO,
                                 CONFIG_XRTC_UART_CRSF_RX_GPIO,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(s_crsf_uart, 256, 256, 0, NULL, 0));
#if CONFIG_XRTC_UART_CRSF_INVERT_TX
    ESP_ERROR_CHECK(uart_set_line_inverse(s_crsf_uart, UART_SIGNAL_TXD_INV));
#endif

    /* 居中帧只依赖编译配置，启动时构建一次并作为 last_frame 初值 */
    s_center_frame_len = crsf_uart_build_center_frame(s_center_frame);
    memcpy(s_last_crsf_frame, s_center_frame, s_center_frame_len);
    s_last_crsf_len = s_center_frame_len;
    s_has_crsf_frame = true;

    s_crsf_uart_ready = true;
    ESP_LOGI(TAG, "CRSF UART ready: UART1 TX=GPIO%d RX=GPIO%d %d baud 8N1 %dHz%s",
             CONFIG_XRTC_UART_CRSF_TX_GPIO, CONFIG_XRTC_UART_CRSF_RX_GPIO,
             CONFIG_XRTC_UART_CRSF_BAUD, 1000 / CONFIG_XRTC_WATCHDOG_CHECK_MS,
             CONFIG_XRTC_UART_CRSF_INVERT_TX ? " (TX inverted)" : "");
    return ESP_OK;
}
#endif

/** 接收 BLE 写入的字节流并解析 CRSF，解析成功后刷新输出 */
static void crsf_rx_task(void *arg)
{
    uint8_t buf[256];

    ESP_LOGI(TAG, "CRSF RX task started");
    crsf_parser_init();

    while (1) {
        size_t n = ble_uart_read(buf, sizeof(buf), pdMS_TO_TICKS(50));
        if (n > 0) {
            size_t frames = crsf_parser_feed(buf, n, s_channels);
            if (frames > 0) {
                pwm_out_apply(s_channels);
                status_led_pulse(); /* 收到信号闪灯一次（内部限频） */
            }
        }
    }
}

/** 周期性通过 BLE TX 特征值回传状态文本（可配置间隔，0 关闭） */
static void ble_status_task(void *arg)
{
    char line[256];
    int64_t last_notify_us = 0;
    const int64_t interval_us = (int64_t)CONFIG_XRTC_BLE_NOTIFY_INTERVAL_MS * 1000;

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(200));

        int64_t now = esp_timer_get_time();
        if (now - last_notify_us < interval_us) {
            continue;
        }
        last_notify_us = now;

        if (!ble_uart_is_connected() || !ble_uart_notify_enabled()) {
            continue;
        }

        const uint16_t *ch = pwm_out_last_channels();
        int pos = snprintf(line, sizeof(line), "STS fs=%d f=%u ",
                           pwm_out_is_failsafe() ? 1 : 0,
                           (unsigned)pwm_out_frame_count());
        pos += snprintf(line + pos, sizeof(line) - pos, "PWM");
        for (int i = 0; i < XRTC_PWM_COUNT; i++) {
            pos += snprintf(line + pos, sizeof(line) - pos, " %u",
                            (unsigned)pwm_out_channel_to_us(ch[i]));
        }
        pos += snprintf(line + pos, sizeof(line) - pos, "\n");

        if (pos > 0) {
            ble_uart_notify((const uint8_t *)line, (size_t)pos);
        }
    }
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_LOGI(TAG, "===== XRTC CRSF BLE (ESP32-S3) =====");
    ESP_LOGI(TAG, "device=\"%s\" pwm=%dHz", CONFIG_XRTC_BLE_DEVICE_NAME, CONFIG_XRTC_PWM_FREQ_HZ);

    /* 输出层：LEDC PWM + GPIO 使能 */
    ESP_ERROR_CHECK(pwm_out_init());

    /* 状态灯（收到信号闪灯，受最小间隔限频） */
    ESP_ERROR_CHECK(status_led_init());

#if CONFIG_XRTC_UART_CRSF_MIRROR
    /* 本地 UART CRSF：有效帧更新 last_frame，由同一个看门狗周期输出 */
    ESP_ERROR_CHECK(crsf_uart_init());
    crsf_parser_set_frame_callback(crsf_uart_on_frame, NULL);
    pwm_out_set_watchdog_tick_cb(crsf_uart_watchdog_tick, NULL);
#endif

    /* 失败保护看门狗，同时驱动 UART 固定频率输出 */
    pwm_out_start_monitor();

    /* BLE 串口服务 */
    ESP_ERROR_CHECK(ble_uart_init());

    /* CRSF 解析任务 */
    xTaskCreate(crsf_rx_task, "crsf_rx", (uint32_t)CONFIG_XRTC_CRSF_TASK_STACK,
                NULL, (UBaseType_t)CONFIG_XRTC_CRSF_TASK_PRIO, NULL);

#if CONFIG_XRTC_BLE_NOTIFY_INTERVAL_MS > 0
    xTaskCreate(ble_status_task, "ble_status", 4096, NULL, 3, NULL);
#endif

    /* USB 串口命令行（COM7 / UART0） */
    ESP_ERROR_CHECK(cli_console_init());

    ESP_LOGI(TAG, "init done");
}
