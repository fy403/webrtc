/*
 * USB 串口命令行（COM7 / UART0 控制台）
 * 提供 status / ch / pins / cfg / failsafe / statreset / ver 命令查看接口情况
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t cli_console_init(void);

#ifdef __cplusplus
}
#endif
