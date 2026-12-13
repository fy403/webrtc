#include "system_monitor.h"

SystemMonitor::SystemMonitor()
    : cpu_monitor_(), network_monitor_(), memory_monitor_(),
      service_monitor_(), signal_monitor_(), gps_monitor_()
{
}

void SystemMonitor::startMonitoring()
{
    cpu_monitor_.start();
    network_monitor_.start();
    memory_monitor_.start();
    signal_monitor_.start();
}

void SystemMonitor::stopMonitoring()
{
    cpu_monitor_.stop();
    network_monitor_.stop();
    memory_monitor_.stop();
    signal_monitor_.stop();
}

// 初始化GPS模块（可选）
bool SystemMonitor::open_gps(const std::string &gps_port, int gps_baudrate)
{
    return gps_monitor_.open(gps_port, gps_baudrate);
}

bool SystemMonitor::getNetworkStats(double &rx_speed, double &tx_speed)
{
    return network_monitor_.getStats(rx_speed, tx_speed);
}

bool SystemMonitor::getCPUUsage(double &cpu_usage)
{
    return cpu_monitor_.getUsage(cpu_usage);
}

bool SystemMonitor::getCPUInfo(CPUMonitor::CPUInfo &info)
{
    return cpu_monitor_.getCPUInfo(info);
}

bool SystemMonitor::getMemoryInfo(double &total_mb, double &used_mb, double &free_mb, double &usage_percent)
{
    return memory_monitor_.getMemoryInfo(total_mb, used_mb, free_mb, usage_percent);
}

bool SystemMonitor::checkServiceStatus(const std::string &service_name)
{
    return service_monitor_.checkServiceStatus(service_name);
}

void SystemMonitor::getSignalInfo(std::string &type, int &dbm)
{
    SignalMonitor::Signal signal = signal_monitor_.getSignal();
    type = signal.type;
    dbm = signal.dbm;
}

bool SystemMonitor::getGpsGGAInfo(std::string &time, float &latitude, char &lat_dir,
                                  float &longitude, char &lon_dir, int &quality,
                                  int &satellites, float &altitude)
{
    return gps_monitor_.getGGAInfo(time, latitude, lat_dir, longitude, lon_dir,
                                    quality, satellites, altitude);
}

bool SystemMonitor::getGpsRMCInfo(std::string &time, std::string &date,
                                  float &latitude, char &lat_dir,
                                  float &longitude, char &lon_dir,
                                  float &speed_knots, float &course)
{
    return gps_monitor_.getRMCInfo(time, date, latitude, lat_dir, longitude, lon_dir,
                                    speed_knots, course);
}

bool SystemMonitor::getGpsVTGInfo(float &course_true, float &speed_knots, float &speed_kmh)
{
    return gps_monitor_.getVTGInfo(course_true, speed_knots, speed_kmh);
}