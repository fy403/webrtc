#ifndef CRSF_TRANSPORT_H
#define CRSF_TRANSPORT_H

#include "serial_link.h"
#include <string>
#include <memory>
#include <thread>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <cstdint>
#include <vector>
#include <algorithm>

/**
 * CRSFTransport - CRSF 协议底层通信层
 *
 * 职责：
 * - 独占物理串口（通过 SerialPort）
 * - 维护16通道共享缓冲区（channels_）
 * - 独立发送线程，每20ms从channels_打包完整CRSF frames并发送
 * - 提供线程安全的 setChannel() 接口供上层多driver共用
 * - 提供基于默认PWM范围的通道设置方法（setChannelPWM / setChannelByPercent）
 *
 * 生命周期：由 MotorController 创建并管理（shared_ptr），注入给各上层driver
 */
class CRSFTransport {
public:
    /**
     * 构造函数
     * @param port 串口路径（如 /dev/ttyUSB0），或 ble / ble:MAC / ble:设备名
     * @param bleMtu BLE 模式下期望的 ATT MTU（默认 256，26 字节 CRSF 帧一包发完）
     * @param bleWriteIntervalMs BLE 模式下两次 GATT 写的最小间隔（毫秒）
     * @param bleAuthCode BLE 自动发现时的授权码（设备名须包含，默认 XRTC）
     * @param bleDeviceName BLE 自动发现时额外的设备名限定（可空）
     */
    explicit CRSFTransport(const std::string& port, int bleMtu = 256, int bleWriteIntervalMs = 10,
                           const std::string& bleAuthCode = "XRTC",
                           const std::string& bleDeviceName = "");

    ~CRSFTransport();

    /**
     * 打开串口并启动发送线程
     * @return true=成功, false=失败
     */
    bool connect();

    /**
     * 停止发送线程并关闭串口
     */
    void disconnect();

    /**
     * 设置某个 CRSF 通道的原始值（线程安全）
     * @param ch_index 通道索引（0-based，对应 CRSF channel 1-16）
     * @param value 通道值（CRSF原始范围，如 172-1811）
     */
    void setChannel(uint8_t ch_index, uint16_t value);

    // ========== PWM 映射接口 ==========
    //
    // channels 层直接传输 raw PWM (1000~2000, 中位 1500)，
    // 默认通道直接使用该值映射到 CRSF 原始通道值。

    /**
     * 通过 PWM 脉宽设置通道值（映射到 CRSF 原始值）
     * @param ch_index 通道索引（0-based）
     * @param pwm_us   PWM 脉宽（微秒），自动钳位到 [1000, 2000]
     */
    void setChannelPWM(uint8_t ch_index, uint16_t pwm_us);

    /**
     * 获取发送线程运行状态
     */
    bool isRunning() const;

    /**
     * 一帧控制数据已写入完毕，通知发送线程立即下发（仅 BLE 事件驱动模式生效）。
     * 对齐 Android 端 BLE 关闭 20ms 周期发帧后的行为。
     */
    void frameReady();

private:
    std::string port_;
    std::unique_ptr<SerialLink> serial_;    // 有线串口或 BLE NUS 串口
    std::vector<uint16_t> channels_;    // 16 通道缓冲区，全部初始化为中位值
    std::mutex channels_mutex_;         // 保护 channels_ 的读写
    std::thread send_thread_;           // 发送线程
    std::atomic<bool> running_;         // 发送线程运行标志

    // BLE 链路：控制帧到达即发送 + 200ms 心跳（对齐 App，固件 failsafe 为 1000ms）；
    // 有线串口仍保持 20ms 周期发帧。
    bool event_driven_ = false;
    std::mutex wake_mutex_;
    std::condition_variable wake_cv_;
    bool frame_ready_ = false;
    static constexpr int CRSF_HEARTBEAT_MS = 200;

    // ---------- 默认 PWM 映射参数 ----------
    // 已简化：协议层直接传输 1000~2000 raw PWM，使用硬编码常量替代可配参数

    // CRSF 通道范围常量（协议标准）
    static constexpr uint16_t CRSF_CH_MIN = 172;
    static constexpr uint16_t CRSF_CH_MAX = 1811;

    // CRSF 协议帧大小常量
    static constexpr size_t CRSF_FRAME_SIZE_MAX = 64;
    static constexpr uint8_t CRSF_FRAMETYPE_RC_CHANNELS_PACKED = 0x16;

    // CRSF 协议工厂方法
    uint8_t calculateCRC8(const uint8_t* data, size_t length);
    void packChannels11bit(uint8_t* buffer, const std::vector<uint16_t>& ch_values, int num_channels);
    void createChannelsFrame(uint8_t* buffer, size_t& length);

    // 发送线程主循环
    void sendThreadFunc();
    void sendThreadEventDriven();
};

#endif // CRSF_TRANSPORT_H
