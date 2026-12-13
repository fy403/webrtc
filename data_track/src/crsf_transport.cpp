#include "crsf_transport.h"
#include "serial_port.h"
#include "ble_serial_port.h"
#include <iostream>
#include <cstring>
#include <chrono>
#include <algorithm>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <cmath>

CRSFTransport::CRSFTransport(const std::string &port, int bleMtu, int bleWriteIntervalMs,
                             const std::string &bleAuthCode, const std::string &bleDeviceName)
    : port_(port)
      , running_(false) {
    // usbDevice=ble（自动发现）/ ble:MAC / ble:设备名 时走 BLE NUS 串口，CRSF 协议层不变
    if (port_ == "ble" || port_.rfind("ble:", 0) == 0) {
        event_driven_ = true;   // 与 App 一致：BLE 下不按 20ms 周期发帧
        std::string target;
        if (port_ != "ble") {
            target = port_.substr(port_.find(':') + 1);
            if (target.rfind("//", 0) == 0) {
                target.erase(0, 2);
            }
        }
        BleSerialPort::Options options;
        options.target = target;
        options.auth_code = bleAuthCode;
        options.device_name = bleDeviceName;
        options.mtu = bleMtu;
        options.write_interval_ms = bleWriteIntervalMs;
        serial_ = std::make_unique<BleSerialPort>(std::move(options));
        std::cout << "CRSF 链路: BLE NUS -> "
                  << (target.empty() ? "自动发现(授权码 " + bleAuthCode + ")" : target)
                  << std::endl;
    } else {
        serial_ = std::make_unique<SerialPort>(port_);
        std::cout << "CRSF 链路: 有线串口 -> " << port_ << std::endl;
    }

    // 初始化16通道为中位值（992 = CRSF neutral）
    channels_.resize(16, 992);
}

CRSFTransport::~CRSFTransport() {
    disconnect();
}

bool CRSFTransport::connect() {
    if (!serial_->openPort()) {
        return false;
    }

    running_ = true;
    send_thread_ = std::thread(&CRSFTransport::sendThreadFunc, this);

    std::cout << "CRSF Transport 启动成功" << std::endl;
    return true;
}

void CRSFTransport::disconnect() {
    if (running_) {
        running_ = false;
        wake_cv_.notify_all();   // 唤醒等待心跳的发送线程，避免 join 卡 200ms
        if (send_thread_.joinable()) {
            send_thread_.join();
        }
    }
    // 显式关闭：BLE 链路需要停止后台 D-Bus 线程并重连状态机
    if (serial_) {
        serial_->closePort();
    }
}

void CRSFTransport::setChannel(uint8_t ch_index, uint16_t value) {
    if (ch_index < channels_.size()) {
        std::lock_guard<std::mutex> lock(channels_mutex_);
        channels_[ch_index] = value;
    }
}

void CRSFTransport::setChannelPWM(uint8_t ch_index, uint16_t pwm_us) {
    // 钳位到 1000~2000 范围
    constexpr uint16_t PWM_MIN = 1000;
    constexpr uint16_t PWM_MAX = 2000;
    pwm_us = std::max(PWM_MIN, std::min(PWM_MAX, pwm_us));

    // PWM → CRSF 通道原始值（线性映射）
    float ratio = static_cast<float>(pwm_us - PWM_MIN) / static_cast<float>(PWM_MAX - PWM_MIN);
    uint16_t channel_value = static_cast<uint16_t>(CRSF_CH_MIN +
        ratio * (CRSF_CH_MAX - CRSF_CH_MIN));

    setChannel(ch_index, channel_value);
}

bool CRSFTransport::isRunning() const {
    return running_;
}

uint8_t CRSFTransport::calculateCRC8(const uint8_t *data, size_t length) {
    uint8_t crc = 0;
    for (size_t i = 0; i < length; i++) {
        crc ^= data[i];
        for (int j = 0; j < 8; j++) {
            if (crc & 0x80) {
                crc = (crc << 1) ^ 0xD5;
            } else {
                crc = crc << 1;
            }
        }
    }
    return crc;
}

void CRSFTransport::packChannels11bit(uint8_t *buffer, const std::vector<uint16_t> &ch_values, int num_channels) {
    memset(buffer, 0, 22);

    int bit_index = 0;
    for (int i = 0; i < num_channels && i < 16; i++) {
        uint16_t value = (i < static_cast<int>(ch_values.size())) ? ch_values[i] : 992;
        value &= 0x07FF; // 确保值在11位范围内 (0-2047)

        for (int bit = 0; bit < 11; bit++) {
            int byte_idx = bit_index >> 3;
            int bit_in_byte = bit_index & 0x07;

            if (value & (1 << bit)) {
                buffer[byte_idx] |= (1 << bit_in_byte);
            }
            bit_index++;
        }
    }
}

void CRSFTransport::createChannelsFrame(uint8_t *buffer, size_t &length) {
    buffer[0] = 0xC8; // CRSF sync byte
    buffer[1] = 24; // 数据长度: 22字节payload + 1字节type + 1字节CRC = 24
    buffer[2] = CRSF_FRAMETYPE_RC_CHANNELS_PACKED;

    packChannels11bit(&buffer[3], channels_, 16);

    uint8_t crc = calculateCRC8(&buffer[2], 23); // type + 22字节payload
    buffer[25] = crc;

    length = 26; // 整个帧长度: sync(1) + len(1) + type(1) + payload(22) + crc(1) = 26
}

void CRSFTransport::frameReady() {
    if (!event_driven_ || !running_) return;
    {
        std::lock_guard<std::mutex> lock(wake_mutex_);
        frame_ready_ = true;
    }
    wake_cv_.notify_one();
}

void CRSFTransport::sendThreadEventDriven() {
    uint8_t frame[CRSF_FRAME_SIZE_MAX];
    uint8_t lastFrame[CRSF_FRAME_SIZE_MAX] = {};
    size_t length = 0;
    size_t lastLength = 0;

    while (running_) {
        bool dueToNewFrame = false;
        {
            std::unique_lock<std::mutex> lock(wake_mutex_);
            dueToNewFrame = wake_cv_.wait_for(
                lock, std::chrono::milliseconds(CRSF_HEARTBEAT_MS),
                [this] { return frame_ready_ || !running_; });
            frame_ready_ = false;
        }
        if (!running_) break;

        {
            std::lock_guard<std::mutex> lock(channels_mutex_);
            createChannelsFrame(frame, length);
        }
        // 与 App 一致：内容相同的新帧跳过；心跳到期仍发送，固件 failsafe 为 1000ms
        if (dueToNewFrame && lastLength == length && memcmp(frame, lastFrame, length) == 0) {
            continue;
        }
        serial_->writeData(frame, length);
        memcpy(lastFrame, frame, length);
        lastLength = length;
    }
}

void CRSFTransport::sendThreadFunc() {
    if (event_driven_) {
        sendThreadEventDriven();
        return;
    }

    uint8_t frame[CRSF_FRAME_SIZE_MAX];
    size_t length;

    const long period_nsec = 20000000; // 20ms = 20000000 纳秒

    struct timespec next_time;
    clock_gettime(CLOCK_MONOTONIC, &next_time);

    while (running_) {
        {
            std::lock_guard<std::mutex> lock(channels_mutex_);
            createChannelsFrame(frame, length);
        }

        serial_->writeData(frame, length);

        // 每 50 帧（约 1 秒）打印一次实际发送的通道值
        // if (++frame_count % 50 == 0) {
        //     std::cout << "[CRSF TX] ";
        //     for (int i = 0; i < 8; i++) {
        //         std::cout << "CH" << (i + 1) << "=" << channels_[i];
        //         if (i < 7) std::cout << " ";
        //     }
        //     std::cout << std::endl;
        // }

        // 计算下一次发送时间（绝对时间）
        next_time.tv_nsec += period_nsec;
        if (next_time.tv_nsec >= 1000000000) {
            next_time.tv_sec += next_time.tv_nsec / 1000000000;
            next_time.tv_nsec = next_time.tv_nsec % 1000000000;
        }

        // 使用clock_nanosleep精确等待到下一个周期
        struct timespec remaining;
        int ret = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next_time, &remaining);

        while (ret == EINTR && running_) {
            ret = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next_time, &remaining);
        }

        if (ret != 0 && ret != EINTR) {
            std::cerr << "clock_nanosleep error: " << strerror(ret) << std::endl;
            break;
        }
    }
}
