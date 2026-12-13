#ifndef SIGNAL_MONITOR_H
#define SIGNAL_MONITOR_H

#include <string>
#include "async_monitor.h"

/**
 * 网络信号强度异步采集器（与底层硬件型号无关）。
 *
 * 只使用 Linux 通用接口，不打开 /dev/tty*、不下发 AT+CSQ、不依赖任何具体 4G 模组：
 *   - /proc/net/route     找默认出口网卡；
 *   - /proc/net/wireless  Wireless Extensions 暴露的 level(dBm)，WiFi 通用；
 *   - ModemManager(mmcli) Linux 通用调制解调器抽象层，屏蔽 QMI/MBIM/AT 模组差异。
 *
 * 采集在 AsyncMonitor 的后台线程完成，结果写入带锁缓存；getSignal() 只做一次加锁拷贝，
 * 可被 1s 状态帧发送路径无阻塞调用（与 Android 端 SystemStatusCollector 的设计一致）。
 *
 * 输出字段与 Android 发送端 signal_type / signal_dbm 完全一致。
 */
class SignalMonitor : public AsyncMonitor
{
public:
    /** 与 Android 端 NetworkSignalCollector.INVALID_DBM 保持一致 */
    static constexpr int INVALID_DBM = -999;

    struct Signal
    {
        std::string type = "none"; // "wifi" / "cellular" / "none"
        int dbm = INVALID_DBM;
    };

    SignalMonitor();
    ~SignalMonitor() override;

    /** 零 I/O 读取最近一次采集结果 */
    Signal getSignal();

protected:
    void collectData() override;

private:
    // 默认路由网卡（/proc/net/route）
    static std::string defaultInterface();

    // WiFi: /proc/net/wireless 的 level 字段（dBm）
    static bool readWirelessDbm(const std::string &iface, int &dbm);

    // 蜂窝: ModemManager 通用抽象层（不接触具体模组）
    static int readCellularDbm();

    static bool looksWired(const std::string &iface);
    static bool looksCellular(const std::string &iface);
    static std::string execCommand(const std::string &command);

    Signal cached_;
};

#endif // SIGNAL_MONITOR_H
