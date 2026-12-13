#include "crsf_driver.h"
#include "crsf_transport.h"
#include <iostream>
#include <sstream>

CRSFDriver::CRSFDriver(const MotorControllerConfig& config) {
    // 从配置加载每个通道的中位值
    for (int i = 0; i < 16; i++) {
        neutral_pwm_[i] = config.crsf_neutral_pwm[i];
    }

    transport_ = std::make_shared<CRSFTransport>(config.motor_driver_port,
                                                  config.ble_mtu,
                                                  config.ble_write_interval_ms,
                                                  config.ble_auth_code,
                                                  config.ble_device_name);
    if (!transport_->connect()) {
        throw std::runtime_error("Failed to connect CRSF transport");
    }
    std::cout << "CRSF Transport 初始化成功" << std::endl;

    for (int i = 0; i < 16; i++) {
        transport_->setChannelPWM(static_cast<uint8_t>(i), neutral_pwm_[i]);
        last_pwm_[i] = neutral_pwm_[i];
    }
    transport_->frameReady();   // BLE 下立即下发中位帧，不必等心跳
    std::cout << "CRSF 驱动初始化完成（16通道直通）" << std::endl;
}

CRSFDriver::~CRSFDriver() {}

void CRSFDriver::applyControl(const RCProtocolV2::ControlFrame& control_frame) {
    for (int i = 0; i < 16; i++) {
        last_pwm_[i] = static_cast<uint16_t>(control_frame.channels[i]);
        transport_->setChannelPWM(static_cast<uint8_t>(i), last_pwm_[i]);
    }
    transport_->frameReady();   // 16 通道写完后整帧立即下发
}

void CRSFDriver::stopAll() {
    for (int i = 0; i < 16; i++) {
        transport_->setChannelPWM(static_cast<uint8_t>(i), neutral_pwm_[i]);
        last_pwm_[i] = neutral_pwm_[i];
    }
    transport_->frameReady();   // 失控保护：中位帧要立刻送达
}

void CRSFDriver::printStatus() {
    // applyControl 是 20~50Hz 高频路径，调试输出按 1s 节流，避免刷屏
    const auto now = std::chrono::steady_clock::now();
    if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_print_time_).count() < 1000) {
        return;
    }
    last_print_time_ = now;

    // 只输出偏离中位的通道；全部回中位（待机）时保持静默，
    // 不再打印 "CRSF: " 这样的空行
    std::ostringstream line;
    line << "CRSF: ";
    bool has_active = false;
    for (int i = 0; i < 16; i++) {
        if (last_pwm_[i] != neutral_pwm_[i]) {
            if (has_active) line << " ";
            line << "CH" << (i + 1) << "=" << last_pwm_[i] << "us";
            has_active = true;
        }
    }
    if (!has_active) {
        return;
    }
    std::cout << line.str() << std::endl;
}
