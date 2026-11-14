#ifndef MOTOR_CONTROLLER_CONFIG_H
#define MOTOR_CONTROLLER_CONFIG_H

#include <string>
#include <cstdint>

class MotorControllerConfig {
public:
    // ========== 通用 ==========
    std::string motor_driver_port = "/dev/ttyUSB0";
    std::string motor_driver_type = "crsf";
    int motor_driver_baudrate = 115200;

    // ========== BLE 串口（motor_driver_port 形如 ble:AA:BB:CC:DD:EE:FF 时有效）==========
    int ble_mtu = 256;                // 期望 ATT MTU，默认 256（26 字节帧一包发完）
    int ble_write_interval_ms = 10;   // 两次 GATT 写之间的最小间隔（毫秒）
    std::string ble_auth_code = "XRTC"; // 授权码：设备名须包含它（与 App 的 bleAuthCode 一致）
    std::string ble_device_name;      // 可选：设备名额外限定（如 XRTC-CRSF）

    // ========== CRSF 驱动 ==========
    // CRSF 16通道各自的中位值 (us)，索引0对应CH1
    uint16_t crsf_neutral_pwm[16] = {1500, 1500, 1500, 1500, 1500, 1500, 1500, 1500,
                                      1500, 1500, 1500, 1500, 1500, 1500, 1500, 1500};

    // ========== PWM 驱动 ==========
    uint16_t pwm_front_back_neutral_pwm = 1500;   // 前后通道中位值 (us)
    uint16_t pwm_left_right_neutral_pwm = 1500;   // 左右通道中位值 (us)

    // ========== PWM 驱动 ==========
    int pwm_front_back_chip = 0;
    int pwm_left_right_chip = 1;
    int pwm_front_back_channel = 0;
    int pwm_left_right_channel = 0;
    uint64_t pwm_period_ns = 20000000;

    // 协议通道索引：指定 frame.channels[] 中哪个索引对应前后/左右
    int pwm_proto_forward_idx = 0;   // 前后控制对应的协议通道索引（默认0）
    int pwm_proto_turn_idx = 1;      // 左右转向对应的协议通道索引（默认1）

    MotorControllerConfig() = default;

    MotorControllerConfig(const std::string &port,
                          const std::string &driver_type,
                          int baudrate)
        : motor_driver_port(port),
          motor_driver_type(driver_type),
          motor_driver_baudrate(baudrate) {
    }
};

#endif // MOTOR_CONTROLLER_CONFIG_H
