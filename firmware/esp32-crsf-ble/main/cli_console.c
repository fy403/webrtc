#include "cli_console.h"

#include <stdio.h>
#include <string.h>

#include "ble_uart.h"
#include "crsf_parser.h"
#include "driver/gpio.h"
#include "esp_console.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "pwm_out.h"
#include "status_led.h"

#ifndef CONFIG_XRTC_UART_CRSF_INVERT_TX
#define CONFIG_XRTC_UART_CRSF_INVERT_TX 0
#endif

static const char *TAG = "cli";

static long long ms_since(int64_t last_us)
{
    if (last_us <= 0) {
        return -1;
    }
    return (long long)((esp_timer_get_time() - last_us) / 1000);
}

static int cmd_status(int argc, char **argv)
{
    crsf_stats_t stats;
    crsf_parser_get_stats(&stats);

    printf("\n===== XRTC CRSF BLE 状态 =====\n");
    printf("BLE    : %s | notify=%s | mtu=%u | name=\"%s\"\n",
           ble_uart_is_connected() ? "已连接" : "未连接",
           ble_uart_notify_enabled() ? "开" : "关",
           (unsigned)ble_uart_mtu(), ble_uart_device_name());
    printf("帧     : 有效=%u | 距上一帧=%lld ms\n",
           (unsigned)pwm_out_frame_count(), ms_since(pwm_out_last_frame_us()));
    printf("输出   : %s\n", pwm_out_is_failsafe() ? "失败保护(PWM中立/GPIO关闭)" : "正常跟踪");
    printf("解析   : ok=%u crc_err=%u other=%u bytes=%u dropped=%u\n",
           (unsigned)stats.frames_ok, (unsigned)stats.frames_crc_err,
           (unsigned)stats.frames_other, (unsigned)stats.bytes_in,
           (unsigned)stats.bytes_dropped);
    printf("================================\n\n");
    return 0;
}

static int cmd_ch(int argc, char **argv)
{
    const uint16_t *ch = pwm_out_last_channels();
    printf("\nCH   原始值   脉宽(us)  输出\n");
    for (int i = 0; i < CRSF_CHANNEL_COUNT; i++) {
        printf("CH%-2d  %5u   %6u   PWM\n", i + 1, (unsigned)ch[i],
               (unsigned)pwm_out_channel_to_us(ch[i]));
    }
    printf("\n");
    return 0;
}

static int cmd_pins(int argc, char **argv)
{
    const xrtc_pwm_state_t *pwm = pwm_out_pwm_states();

    printf("\n--- PWM 输出（CH1~CH%d, %dHz, CH1~CH8=LEDC / CH9~CH16=MCPWM）---\n",
           XRTC_PWM_COUNT, CONFIG_XRTC_PWM_FREQ_HZ);
    printf("通道  引脚   脉宽(us)  原始值\n");
    for (int i = 0; i < XRTC_PWM_COUNT; i++) {
        printf("CH%-2d  GPIO%-2d  %6u    %5u\n", i + 1, pwm[i].gpio,
               (unsigned)pwm[i].pulse_us, (unsigned)pwm[i].raw);
    }
#if CONFIG_XRTC_UART_CRSF_MIRROR
    printf("\n--- UART CRSF 输出 ---\nTX GPIO%d | RX GPIO%d | %d baud 8N1 | %dHz%s\n",
           CONFIG_XRTC_UART_CRSF_TX_GPIO, CONFIG_XRTC_UART_CRSF_RX_GPIO,
           CONFIG_XRTC_UART_CRSF_BAUD, 1000 / CONFIG_XRTC_WATCHDOG_CHECK_MS,
           CONFIG_XRTC_UART_CRSF_INVERT_TX ? " | TX反相" : "");
#endif
    printf("\n");
    return 0;
}

static int cmd_cfg(int argc, char **argv)
{
    printf("\n===== 当前配置（menuconfig: XRTC CRSF BLE）=====\n");
    printf("[协议] 通道值 %d~%d | 帧超时 %dms\n",
           CONFIG_XRTC_CRSF_VALUE_MIN, CONFIG_XRTC_CRSF_VALUE_MAX,
           CONFIG_XRTC_CRSF_FRAME_TIMEOUT_MS);
    printf("[PWM ] %dHz | %d~%dus | 中立 %dus | 分辨率 %dbit | timer %d\n",
           CONFIG_XRTC_PWM_FREQ_HZ, CONFIG_XRTC_PWM_MIN_US, CONFIG_XRTC_PWM_MAX_US,
           CONFIG_XRTC_PWM_NEUTRAL_US, CONFIG_XRTC_PWM_DUTY_RES_BITS,
           CONFIG_XRTC_PWM_TIMER_INDEX);
    printf("[PWM ] 引脚: %d %d %d %d %d %d %d %d\n",
           CONFIG_XRTC_PWM_CH1_GPIO, CONFIG_XRTC_PWM_CH2_GPIO,
           CONFIG_XRTC_PWM_CH3_GPIO, CONFIG_XRTC_PWM_CH4_GPIO,
           CONFIG_XRTC_PWM_CH5_GPIO, CONFIG_XRTC_PWM_CH6_GPIO,
           CONFIG_XRTC_PWM_CH7_GPIO, CONFIG_XRTC_PWM_CH8_GPIO);
    printf("[PWM ] CH9~CH16 引脚(MCPWM): %d %d %d %d %d %d %d %d\n",
           CONFIG_XRTC_GPIO_OUT1_GPIO, CONFIG_XRTC_GPIO_OUT2_GPIO,
           CONFIG_XRTC_GPIO_OUT3_GPIO, CONFIG_XRTC_GPIO_OUT4_GPIO,
           CONFIG_XRTC_GPIO_OUT5_GPIO, CONFIG_XRTC_GPIO_OUT6_GPIO,
           CONFIG_XRTC_GPIO_OUT7_GPIO, CONFIG_XRTC_GPIO_OUT8_GPIO);
    printf("[BLE ] name=\"%s\" | adv %dms | mtu %d | 回传 %dms | rx buf %d\n",
           CONFIG_XRTC_BLE_DEVICE_NAME, CONFIG_XRTC_BLE_ADV_INTERVAL_MS,
           CONFIG_XRTC_BLE_PREFERRED_MTU, CONFIG_XRTC_BLE_NOTIFY_INTERVAL_MS,
           CONFIG_XRTC_BLE_RX_BUFFER_SIZE);
#if CONFIG_XRTC_UART_CRSF_MIRROR
    printf("[UART] CRSF 输出: TX=GPIO%d RX=GPIO%d | %d baud 8N1 | %dHz%s\n",
           CONFIG_XRTC_UART_CRSF_TX_GPIO, CONFIG_XRTC_UART_CRSF_RX_GPIO,
           CONFIG_XRTC_UART_CRSF_BAUD, 1000 / CONFIG_XRTC_WATCHDOG_CHECK_MS,
           CONFIG_XRTC_UART_CRSF_INVERT_TX ? " | TX反相" : "");
#else
    printf("[UART] CRSF 输出: 关闭\n");
#endif
    printf("[任务 ] crsf prio=%d stack=%d | 看门狗 %dms | 状态日志 %dms\n",
           CONFIG_XRTC_CRSF_TASK_PRIO, CONFIG_XRTC_CRSF_TASK_STACK,
           CONFIG_XRTC_WATCHDOG_CHECK_MS, CONFIG_XRTC_STATUS_LOG_INTERVAL_MS);
    printf("[LED ] gpio=%d | 脉冲 %dms | 最小间隔 %dms%s\n",
           CONFIG_XRTC_STATUS_LED_GPIO, CONFIG_XRTC_STATUS_LED_PULSE_MS,
           CONFIG_XRTC_STATUS_LED_MIN_INTERVAL_MS,
           CONFIG_XRTC_STATUS_LED_GPIO < 0 ? " (已禁用)" : "");
    printf("================================================\n\n");
    return 0;
}

static int cmd_failsafe(int argc, char **argv)
{
    pwm_out_failsafe("cli");
    printf("已强制进入失败保护\n");
    return 0;
}

static int cmd_statreset(int argc, char **argv)
{
    crsf_parser_reset_stats();
    printf("解析统计已清零\n");
    return 0;
}

/* 注入一帧标准 RC_CHANNELS 测试帧，走完整解析+执行链路，验证 CRSF 协议是否可用 */
static int cmd_testcrsf(int argc, char **argv)
{
    uint16_t channels[CRSF_CHANNEL_COUNT];
    for (int i = 0; i < CRSF_CHANNEL_COUNT; i++) {
        channels[i] = 992;          /* 中立 */
    }
    channels[0] = 1500;             /* CH1 */
    channels[2] = 1700;             /* CH3 */
    channels[3] = 1500;             /* CH4 */

    uint8_t frame[CRSF_CHANNELS_FRAME_SIZE];
    crsf_build_channels_frame(channels, frame);

    uint16_t out[CRSF_CHANNEL_COUNT] = {0};
    crsf_parser_reset_stats();
    size_t n = crsf_parser_feed(frame, sizeof(frame), out);
    if (n > 0) {
        pwm_out_apply(out);            /* 走完整执行链路 */
        status_led_pulse();
    }

    crsf_stats_t s;
    crsf_parser_get_stats(&s);
    printf("\n注入 1 帧 RC_CHANNELS（%u 字节），解析出 %u 帧\n", (unsigned)sizeof(frame), (unsigned)n);
    printf("stats: ok=%u crc_err=%u other=%u bytes=%u dropped=%u\n",
           (unsigned)s.frames_ok, (unsigned)s.frames_crc_err,
           (unsigned)s.frames_other, (unsigned)s.bytes_in, (unsigned)s.bytes_dropped);
    printf("解析通道: CH1=%u CH3=%u CH4=%u（期望 1500/1700/1500）\n",
           (unsigned)out[0], (unsigned)out[2], (unsigned)out[3]);
    printf("PWM 帧计数=%u | 失败保护=%s\n",
           (unsigned)pwm_out_frame_count(), pwm_out_is_failsafe() ? "是" : "否");
    printf("\n");
    return 0;
}

static int cmd_ver(int argc, char **argv)
{
    printf("\nXRTC CRSF BLE 固件\n");
    printf("构建: %s %s\n", __DATE__, __TIME__);
    printf("IDF : %s\n\n", esp_get_idf_version());
    return 0;
}

static int cmd_led(int argc, char **argv)
{
    status_led_pulse();
    printf("已请求闪灯一次（受最小间隔限频，连续调用不会常亮）\n");
    return 0;
}

static void register_cmd(const char *name, const char *help, esp_console_cmd_func_t func)
{
    const esp_console_cmd_t cmd = {
        .command = name,
        .help = help,
        .hint = NULL,
        .func = func,
        .argtable = NULL,
    };
    esp_err_t err = esp_console_cmd_register(&cmd);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "register cmd '%s' failed: %s", name, esp_err_to_name(err));
    }
}

esp_err_t cli_console_init(void)
{
    esp_console_repl_t *repl = NULL;

    esp_console_repl_config_t repl_cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_cfg.prompt = "xrtc> ";
    repl_cfg.max_cmdline_length = 256;

    esp_err_t err;
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    /* 板子接的是 ESP32-S3 原生 USB（USB-Serial-JTAG），日志与命令行走这里 */
    esp_console_dev_usb_serial_jtag_config_t dev_cfg = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    err = esp_console_new_repl_usb_serial_jtag(&dev_cfg, &repl_cfg, &repl);
#else
    /* 板子接的是 USB-UART 桥（CH343/CH340 -> UART0） */
    esp_console_dev_uart_config_t dev_cfg = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    err = esp_console_new_repl_uart(&dev_cfg, &repl_cfg, &repl);
#endif
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "console repl init failed: %s", esp_err_to_name(err));
        return err;
    }

    register_cmd("status", "查看连接/帧/解析统计", &cmd_status);
    register_cmd("ch", "查看 16 通道原始值与脉宽", &cmd_ch);
    register_cmd("pins", "查看引脚映射与当前输出", &cmd_pins);
    register_cmd("cfg", "查看当前 menuconfig 配置", &cmd_cfg);
    register_cmd("failsafe", "强制进入失败保护", &cmd_failsafe);
    register_cmd("statreset", "清零解析统计", &cmd_statreset);
    register_cmd("testcrsf", "注入一帧测试 CRSF，验证解析与 PWM 执行", &cmd_testcrsf);
    register_cmd("led", "手动触发一次闪灯（测试状态灯）", &cmd_led);
    register_cmd("ver", "固件版本信息", &cmd_ver);

    err = esp_console_start_repl(repl);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "console start failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "CLI 控制台已启动（串口命令行可用：status/ch/pins/cfg）");
    return ESP_OK;
}
