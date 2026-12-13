#ifndef SYSTEM_MONITOR_H
#define SYSTEM_MONITOR_H

#include <string>
#include <chrono>
#include <memory>
#include <array>
#include <vector>
#include <map>
#include "cpu_monitor.h"
#include "network_monitor.h"
#include "memory_monitor.h"
#include "service_monitor.h"
#include "signal_monitor.h"
#include "gps_nmea_monitor.h"

class SystemMonitor
{
public:
    SystemMonitor();

    // 启动所有监控线程
    void startMonitoring();

    // 停止所有监控线程
    void stopMonitoring();

    // 初始化GPS模块（可选）
    bool open_gps(const std::string &gps_port = "/dev/ttyUSB1", int gps_baudrate = 115200);

    // Network statistics
    bool getNetworkStats(double &rx_speed, double &tx_speed);

    // CPU usage
    bool getCPUUsage(double &cpu_usage);

    // CPU detailed info
    bool getCPUInfo(CPUMonitor::CPUInfo &info);

    // Memory info
    bool getMemoryInfo(double &total_mb, double &used_mb, double &free_mb, double &usage_percent);

    // Service status
    bool checkServiceStatus(const std::string &service_name);

    // 车端网络信号强度（后台线程异步采集，这里只读缓存，不阻塞状态帧发送）
    // type: "wifi" / "cellular" / "none"；dbm 无效时为 SignalMonitor::INVALID_DBM
    void getSignalInfo(std::string &type, int &dbm);

    // GPS NMEA信息获取函数
    bool getGpsGGAInfo(std::string &time, float &latitude, char &lat_dir,
                       float &longitude, char &lon_dir, int &quality,
                       int &satellites, float &altitude);
    bool getGpsRMCInfo(std::string &time, std::string &date,
                       float &latitude, char &lat_dir,
                       float &longitude, char &lon_dir,
                       float &speed_knots, float &course);
    bool getGpsVTGInfo(float &course_true, float &speed_knots, float &speed_kmh);

    // 检查GPS模块是否已初始化
    bool isGpsInitialized() const { return gps_monitor_.isInitialized(); }

private:
    // 子Monitor类实例
    CPUMonitor cpu_monitor_;
    NetworkMonitor network_monitor_;
    MemoryMonitor memory_monitor_;
    ServiceMonitor service_monitor_;
    SignalMonitor signal_monitor_;
    GPSNMEAMonitor gps_monitor_;
};

#endif // SYSTEM_MONITOR_H