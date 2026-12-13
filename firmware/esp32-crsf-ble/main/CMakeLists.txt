set(srcs
    "main.c"
    "crsf_parser.c"
    "pwm_out.c"
    "ble_uart.c"
    "cli_console.c"
    "status_led.c")

idf_component_register(SRCS "${srcs}"
                    INCLUDE_DIRS "."
                    REQUIRES bt console driver esp_driver_mcpwm nvs_flash)
