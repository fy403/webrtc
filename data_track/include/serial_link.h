#ifndef SERIAL_LINK_H
#define SERIAL_LINK_H

#include <cstddef>
#include <cstdint>

/**
 * SerialLink - CRSF 底层链路抽象
 *
 * 具体实现：
 * - SerialPort: termios 有线串口（/dev/tty*）
 * - BleSerialPort: BLE Nordic UART Service（BlueZ GATT Client）
 *
 * writeData() 由 50Hz 发送线程调用，实现必须非阻塞（或自行异步化）。
 */
class SerialLink {
public:
    virtual ~SerialLink() = default;

    virtual bool openPort() = 0;
    virtual bool writeData(const uint8_t* data, size_t length) = 0;
    virtual void closePort() = 0;

    /** 链路是否可用。BLE 建链是异步的，未连上时上层可据此判断。 */
    virtual bool isConnected() const { return true; }
};

#endif // SERIAL_LINK_H
