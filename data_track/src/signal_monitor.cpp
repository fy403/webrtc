#include "../include/signal_monitor.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>

namespace {

std::string trim(const std::string &s)
{
    size_t begin = s.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(begin, end - begin + 1);
}

bool startsWith(const std::string &s, const char *prefix)
{
    return s.rfind(prefix, 0) == 0;
}

/** 只接受 -140..-20 的 dBm，过滤掉 rsrq/snr/哨兵值等非法读数 */
bool parseDbm(const std::string &text, int &dbm)
{
    std::string clean;
    for (char c : text) {
        if (c == '\'' || c == '"') continue;
        clean += c;
    }
    clean = trim(clean);
    if (clean.empty()) return false;
    char *end = nullptr;
    double v = std::strtod(clean.c_str(), &end);
    if (end == clean.c_str()) return false;
    int d = static_cast<int>(v);
    if (d <= -140 || d >= -20) return false;
    dbm = d;
    return true;
}

} // namespace

SignalMonitor::SignalMonitor() : AsyncMonitor(), cached_()
{
    setInterval(1000); // 1s，与 sendSystemStatus 的节奏一致
}

SignalMonitor::~SignalMonitor()
{
    // 必须在派生类析构前停掉采集线程，否则 collectData() 虚函数会在半销毁对象上执行
    stop();
}

SignalMonitor::Signal SignalMonitor::getSignal()
{
    std::lock_guard<std::mutex> lock(stats_mutex_);
    return cached_;
}

void SignalMonitor::collectData()
{
    Signal result;
    const std::string iface = defaultInterface();
    if (!iface.empty()) {
        int dbm = INVALID_DBM;
        if (readWirelessDbm(iface, dbm)) {
            result.type = "wifi";
            result.dbm = dbm;
        } else if (looksCellular(iface) || !looksWired(iface)) {
            // 非 WiFi 且非典型有线网卡：按蜂窝处理，只向通用调制解调器抽象层查询
            result.type = "cellular";
            result.dbm = readCellularDbm();
        }
    }
    std::lock_guard<std::mutex> lock(stats_mutex_);
    cached_ = result;
}

std::string SignalMonitor::defaultInterface()
{
    std::ifstream file("/proc/net/route");
    if (!file.is_open()) return "";
    std::string line;
    while (std::getline(file, line)) {
        std::istringstream iss(line);
        std::string iface, destination, gateway, flags;
        if (!(iss >> iface >> destination >> gateway >> flags)) continue;
        // 表头行的 destination 是 "Destination"，不会命中
        // 不校验 gateway：点对点蜂窝链路的默认路由 gateway 常为 00000000
        if (destination == "00000000") return iface;
    }
    return "";
}

bool SignalMonitor::readWirelessDbm(const std::string &iface, int &dbm)
{
    std::ifstream file("/proc/net/wireless");
    if (!file.is_open()) return false;
    std::string line;
    while (std::getline(file, line)) {
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        if (trim(line.substr(0, colon)) != iface) continue;
        // wlan0: 0000   70.  -39.  -256 ...
        //        status link  level  noise
        std::istringstream iss(line.substr(colon + 1));
        std::string status, link, level, noise;
        if (!(iss >> status >> link >> level >> noise)) return false;
        return parseDbm(level, dbm);
    }
    return false;
}

int SignalMonitor::readCellularDbm()
{
    // mmcli 是 ModemManager 的通用 CLI，屏蔽 QMI / MBIM / AT 等具体模组差异。
    // timeout 防止服务无响应时卡住采集线程；命令不存在时 shell 会立即返回空。
    const std::string out = execCommand("timeout 1 mmcli -m 0 --signal-get -K 2>/dev/null");
    if (out.empty()) return INVALID_DBM;

    int rsrp = INVALID_DBM;
    int rssi = INVALID_DBM;
    std::istringstream iss(out);
    std::string line;
    while (std::getline(iss, line)) {
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string key = trim(line.substr(0, colon));
        int dbm = INVALID_DBM;
        if (!parseDbm(line.substr(colon + 1), dbm)) continue;
        if (key.find("rsrp") != std::string::npos || key.find("rscp") != std::string::npos) {
            rsrp = dbm;
        } else if (key.find("rssi") != std::string::npos || key.find("ecio") != std::string::npos) {
            rssi = dbm;
        }
    }
    // 与 Android 端 CellSignalStrength.getDbm() 一致：LTE 优先用 RSRP
    return rsrp != INVALID_DBM ? rsrp : rssi;
}

bool SignalMonitor::looksWired(const std::string &iface)
{
    static const char *wiredPrefixes[] = {
        "eth", "enp", "ens", "eno", "lo", "bond", "br", "docker",
        "veth", "virbr", "tun", "tap", "wg", "sit", "dummy", "vmnet"
    };
    for (const char *p : wiredPrefixes) {
        if (startsWith(iface, p)) return true;
    }
    return false;
}

bool SignalMonitor::looksCellular(const std::string &iface)
{
    static const char *cellularPrefixes[] = {
        "wwan", "wwp", "rmnet", "qmi", "mbim", "cdc", "ppp",
        "lte", "usb", "rndis", "sierra"
    };
    for (const char *p : cellularPrefixes) {
        if (startsWith(iface, p)) return true;
    }
    return false;
}

std::string SignalMonitor::execCommand(const std::string &command)
{
    std::array<char, 256> buffer{};
    std::string result;
    std::unique_ptr<FILE, decltype(&pclose)> pipe(popen(command.c_str(), "r"), pclose);
    if (!pipe) return "";
    while (fgets(buffer.data(), static_cast<int>(buffer.size()), pipe.get()) != nullptr) {
        result += buffer.data();
    }
    return result;
}
