/*
 * BLE GATT 串口服务（Nordic UART Service 风格）
 *
 * 服务 UUID : 6E400001-B5A3-F393-E0A9-E50E24DCCA9E
 * RX 特征值 : 6E400002-...（手机写入 -> ESP32 接收，承载 CRSF 字节流）
 * TX 特征值 : 6E400003-...（ESP32 notify -> 手机接收，承载状态文本）
 *
 * 注意：ESP32-S3 只支持 BLE，没有经典蓝牙 SPP，因此使用 BLE GATT 串口。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 启动 BLE 串口服务（控制器 + NimBLE 主机 + 广播） */
esp_err_t ble_uart_init(void);

/** 读取手机写入的数据（阻塞等待 wait_ticks），返回实际读取字节数 */
size_t ble_uart_read(uint8_t *buf, size_t len, TickType_t wait_ticks);

/** 通过 TX 特征值 notify 数据给手机 */
esp_err_t ble_uart_notify(const uint8_t *data, size_t len);

bool ble_uart_is_connected(void);
bool ble_uart_notify_enabled(void);
uint16_t ble_uart_mtu(void);
const char *ble_uart_device_name(void);

#ifdef __cplusplus
}
#endif
