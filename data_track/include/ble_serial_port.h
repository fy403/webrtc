#ifndef BLE_SERIAL_PORT_H
#define BLE_SERIAL_PORT_H

#include "serial_link.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

/**
 * BleSerialPort - BLE GATT 串口（Nordic UART Service）
 *
 * 与 Android 端 BleSerialTransport 行为一致：本机作为 GATT Client，
 * 写 NUS RX 特征（Write Without Response），从 NUS TX 特征 notify 接收。
 *
 * 实现要点（Linux/BlueZ）：
 * - 通过系统 D-Bus 使用 org.bluez 的 Device1 / GattCharacteristic1 接口；
 * - 按 MTU 分片，默认 20 字节（MTU 23 - 3），同一帧分片连续发出；
 * - latest-wins：新帧覆盖未发出的旧帧，通道是状态量而非流数据；
 * - 每次写最小间隔 10ms，不依赖 WriteValue 的 D-Bus 回复；
 * - 断线/建链失败按 1s -> 15s 指数退避无限重试，单次建链 10s 超时。
 *
 * openPort() 是异步的：启动后台连接线程后立即返回，链路状态由 isConnected() 反映。
 * 头文件不暴露任何 GLib 类型，构建未启用 GLib 时 openPort() 会明确报错返回 false。
 */
class BleSerialPort : public SerialLink {
public:
    struct Options {
        /** 目标设备：MAC(AA:BB:CC:DD:EE:FF)、设备名子串，或空串=按授权码自动发现 */
        std::string target;
        /** 自动发现时的授权码：设备名须包含它（与 App 的 bleAuthCode 一致，默认 XRTC） */
        std::string auth_code = "XRTC";
        /** 可选：设备名还须包含该子串（如 XRTC-CRSF），用于同名环境进一步限定 */
        std::string device_name;
        /** 期望的 ATT MTU（默认 256，与 Android requestMtu(256) 一致，26 字节帧一包发完）；
         *  BlueZ 报告的 MTU 不足时自动回退到 20 字节分片 */
        int mtu = 256;
        /** 两次写之间的最小间隔（毫秒），对应 Android 端 MIN_WRITE_INTERVAL_MS */
        int write_interval_ms = 10;
    };

    explicit BleSerialPort(Options options);
    ~BleSerialPort() override;

    bool openPort() override;
    bool writeData(const uint8_t* data, size_t length) override;
    void closePort() override;
    bool isConnected() const override;

    /** NUS TX notify 数据回调（在内部 D-Bus 线程上调用，不要做耗时操作） */
    void setReceiveCallback(std::function<void(const std::vector<uint8_t>&)> callback);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

#endif // BLE_SERIAL_PORT_H
