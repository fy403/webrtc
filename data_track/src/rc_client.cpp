#include "rc_client.h"
#include <iostream>
#include <cstring>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <netdb.h>
#include <signal.h>
#include <iomanip>
#include <nlohmann/json.hpp>

using json = nlohmann::json;

// RCClient is now a local variable in main(), managed by unique_ptr

RCClient::RCClient(const RCClientConfig &config)
    : has_timeout_(false),
      // 使用配置类中的 MotorController 配置
      motor_controller_(new MotorController(config.motor_controller_config)),
      // SystemMonitor 不需要在构造函数中初始化4G模块
      system_monitor_(),
      health_check_running_(true) {
    last_status_time_ = std::chrono::steady_clock::now();

    // 启动系统资源监控线程
    system_monitor_.startMonitoring();

    // 网络信号强度由 SystemMonitor 内的 SignalMonitor 后台线程异步采集，
    // 不再打开任何 4G 模块串口 / 下发 AT 指令。

    // 如果配置中指定了GPS模块参数，则初始化GPS模块
    if (config.hasGpsConfig()) {
        if (!system_monitor_.open_gps(config.system_monitor_gps_port, config.system_monitor_gps_baudrate)) {
            std::cerr << "Warning: Failed to initialize GPS module, continuing without GPS support" << std::endl;
        }
    }

    // 启动DataChannel健康检查线程
    health_check_thread_ = std::thread(&RCClient::healthCheckLoop, this);
    std::cout << "DataChannel健康检查已启动，检查间隔: " << HEALTH_CHECK_INTERVAL_MS << "ms" << std::endl;
}

RCClient::~RCClient() {
    // 停止健康检查线程
    health_check_running_ = false;
    if (health_check_thread_.joinable()) {
        health_check_thread_.join();
    }

    // 停止系统资源监控线程
    system_monitor_.stopMonitoring();

    if (motor_controller_) {
        delete motor_controller_;
    }
}


void RCClient::addDataChannel(const std::string &peer_id, std::shared_ptr<rtc::DataChannel> dc) {
    if (!dc || peer_id.empty()) {
        return;
    }

    std::lock_guard<std::mutex> lock(data_channels_mutex_);
    data_channels_[peer_id] = dc;

    // 初始化健康检查状态
    {
        std::lock_guard<std::mutex> health_lock(channel_health_mutex_);
        channel_health_[peer_id].last_control_frame = std::chrono::steady_clock::now();
        channel_health_[peer_id].control_timeout_detected = false;
    }

    std::cout << "DataChannel added for peer: " << peer_id
            << ", total channels: " << data_channels_.size() << std::endl;
}

void RCClient::removeDataChannel(const std::string &peer_id) {
    std::lock_guard<std::mutex> lock(data_channels_mutex_);
    auto it = data_channels_.find(peer_id);
    if (it != data_channels_.end()) {
        data_channels_.erase(it);
        std::cout << "DataChannel removed for peer: " << peer_id
                << ", remaining channels: " << data_channels_.size() << std::endl;
    }

    // 移除健康检查状态
    {
        std::lock_guard<std::mutex> health_lock(channel_health_mutex_);
        channel_health_.erase(peer_id);
    }
}

size_t RCClient::getDataChannelCount() const {
    std::lock_guard<std::mutex> lock(data_channels_mutex_);
    return data_channels_.size();
}

void RCClient::sendStatusFrame(const std::map<std::string, std::string> &statusData) {
    // Convert to JSON
    json j;
    for (const auto &pair: statusData) {
        j[pair.first] = pair.second;
    }

    // Convert JSON to string and send directly
    std::string jsonStr = j.dump();

    // 收集失效的DataChannel peer_id
    // std::vector<std::string> failed_peers;

    // 线程安全地遍历所有DataChannel并发送数据
    {
        std::lock_guard<std::mutex> lock(data_channels_mutex_);
        for (const auto &peer_channel: data_channels_) {
            const std::string &peer_id = peer_channel.first;
            const auto &dc = peer_channel.second;

            if (dc && dc->isOpen()) {
                try {
                    dc->send(reinterpret_cast<const std::byte *>(jsonStr.data()), jsonStr.size());
                } catch (const std::exception &e) {
                    std::cerr << "Failed to send status to peer " << peer_id << ": " << e.what() << std::endl;
                    // failed_peers.push_back(peer_id);
                }
            } else {
                // failed_peers.push_back(peer_id);
            }
        }
    }

    // 移除失效的DataChannel
    // for (const auto &peer_id: failed_peers) {
    //     std::cerr << "Removing failed DataChannel: " << peer_id << std::endl;
    //     removeDataChannel(peer_id);
    // }
}

void RCClient::stopAll() {
    motor_controller_->stopAll();
}

void RCClient::sendSystemStatus() {
    // 获取网络和CPU资源信息
    double rx_speed = 0.0, tx_speed = 0.0;
    double mem_total_mb = 0.0, mem_used_mb = 0.0, mem_free_mb = 0.0, mem_usage = 0.0;
    system_monitor_.getNetworkStats(rx_speed, tx_speed);
    system_monitor_.getMemoryInfo(mem_total_mb, mem_used_mb, mem_free_mb, mem_usage);
    std::cout << "[SystemStatus] 网络监控: RX=" << (rx_speed / 1000000.0)
              << " Mbps, TX=" << (tx_speed / 1000000.0) << " Mbps" << std::endl;
    std::cout << "[SystemStatus] 内存监控: 总量=" << mem_total_mb << " MB, 使用=" << mem_used_mb << " MB, 利用率=" << 
        mem_usage << "%" << std::endl;

    // 获取详细CPU信息
    CPUMonitor::CPUInfo cpu_info;
    system_monitor_.getCPUInfo(cpu_info);
    std::cout << "[SystemStatus] CPU监控: 总利用率=" << cpu_info.total_usage << "%, 核心数=" << cpu_info.core_count <<
            std::endl;

    // 获取网络信号强度：SignalMonitor 后台线程已异步采集完成，这里只读缓存，不访问任何硬件
    std::string signal_type = "none";
    int signal_dbm = SignalMonitor::INVALID_DBM;
    system_monitor_.getSignalInfo(signal_type, signal_dbm);
    std::cout << "[SystemStatus] 网络信号: type=" << signal_type << ", dbm=" << signal_dbm << std::endl;

    // 获取GPS NMEA数据
    std::string gps_time;
    float gps_latitude = 0.0f, gps_longitude = 0.0f, gps_altitude = 0.0f;
    char gps_lat_dir = 'N', gps_lon_dir = 'E';
    int gps_quality = 0, gps_satellites = 0;
    float gps_speed_knots = 0.0f, gps_course_true = 0.0f, gps_speed_kmh = 0.0f;

    if (system_monitor_.isGpsInitialized()) {
        system_monitor_.getGpsGGAInfo(gps_time, gps_latitude, gps_lat_dir,
                                      gps_longitude, gps_lon_dir, gps_quality,
                                      gps_satellites, gps_altitude);
        system_monitor_.getGpsVTGInfo(gps_course_true, gps_speed_knots, gps_speed_kmh);
        std::cout << "[SystemStatus] GPS模块: 经度=" << gps_longitude << gps_lon_dir
                << ", 纬度=" << gps_latitude << gps_lat_dir
                << ", 卫星=" << gps_satellites
                << ", 速度=" << gps_speed_kmh << " km/h" << std::endl;
    } else {
        std::cout << "[SystemStatus] GPS模块: 未初始化" << std::endl;
    }

    // 构建状态数据
    std::map<std::string, std::string> statusData;

    // ⚠️ 必须带 type="system_status"：接收端 ReceiverControlManager.handleTelemetryMessage()
    // 会以 type 过滤，缺少该字段的消息会被整体丢弃（表现就是顶部状态栏永远是 "--"）。
    // 与 Android 发送端 SignalControlManager.sendSystemStatus() 的协议保持一致。
    statusData["type"] = "system_status";

    // 连接信息
    statusData["connection_count"] = std::to_string(getDataChannelCount());

    // 网络信息：单位 bit/s，与 Android 发送端 rx_speed/tx_speed 一致（网页按 /1000 显示 Kbps）。
    // 旧实现用 uint16_t(rx_speed * 100)，KB/s 单位错误且超过 65535 会回绕成很小的数。
    statusData["rx_speed"] = std::to_string(static_cast<uint64_t>(rx_speed > 0 ? rx_speed : 0));
    statusData["tx_speed"] = std::to_string(static_cast<uint64_t>(tx_speed > 0 ? tx_speed : 0));

    // CPU信息
    statusData["cpu_usage"] = std::to_string(static_cast<uint16_t>(cpu_info.total_usage * 100));
    statusData["cpu_core_count"] = std::to_string(cpu_info.core_count);
    statusData["cpu_load_1min"] = std::to_string(static_cast<uint16_t>(cpu_info.load_1min * 100));
    statusData["cpu_load_5min"] = std::to_string(static_cast<uint16_t>(cpu_info.load_5min * 100));
    statusData["cpu_load_15min"] = std::to_string(static_cast<uint16_t>(cpu_info.load_15min * 100));
    statusData["cpu_total_tasks"] = std::to_string(cpu_info.total_tasks);
    statusData["cpu_running_tasks"] = std::to_string(cpu_info.running_tasks);
    statusData["cpu_sleeping_tasks"] = std::to_string(cpu_info.sleeping_tasks);

    // 各核心使用率（使用逗号分隔）
    std::string core_usage_str;
    for (size_t i = 0; i < cpu_info.core_usage.size(); ++i) {
        if (i > 0) core_usage_str += ",";
        core_usage_str += std::to_string(static_cast<uint16_t>(cpu_info.core_usage[i] * 100));
    }
    statusData["cpu_core_usage"] = core_usage_str;

    // 内存信息
    statusData["mem_usage"] = std::to_string(static_cast<uint16_t>(mem_usage));
    statusData["mem_total_mb"] = std::to_string(static_cast<uint32_t>(mem_total_mb));
    statusData["mem_used_mb"] = std::to_string(static_cast<uint32_t>(mem_used_mb));
    statusData["mem_free_mb"] = std::to_string(static_cast<uint32_t>(mem_free_mb));

    // 网络信号强度：字段与 Android 发送端 SignalControlManager.sendSystemStatus() 完全一致
    statusData["signal_type"] = signal_type;
    statusData["signal_dbm"] = std::to_string(signal_dbm);

    // 旧 4G 串口元数据已停用（不再读取 AT+CSQ），保留字段以兼容既有消费者
    statusData["4g_signal"] = "N/A";
    statusData["sim_status"] = "N/A";
    statusData["network"] = "N/A";
    statusData["module_info"] = "N/A";

    // GPS信息
    statusData["gps_time"] = gps_time;
    statusData["gps_latitude"] = std::to_string(gps_latitude);
    // statusData["gps_lat_dir"] = std::string(1, gps_lat_dir);
    statusData["gps_longitude"] = std::to_string(gps_longitude);
    // statusData["gps_lon_dir"] = std::string(1, gps_lon_dir);
    statusData["gps_altitude"] = std::to_string(gps_altitude);
    statusData["gps_quality"] = std::to_string(gps_quality);
    statusData["gps_satellites"] = std::to_string(gps_satellites);
    // statusData["gps_course"] = std::to_string(gps_course_true);
    statusData["gps_speed_kmh"] = std::to_string(gps_speed_kmh);

    // 时间戳
    statusData["timestamp"] = std::to_string(std::time(nullptr));

    // 发送状态数据
    sendStatusFrame(statusData);
}

void RCClient::parseFrame(const std::string &peer_id, const uint8_t *frame, size_t length) {
    // 解析 RC Protocol v2，获取消息类型
    RCProtocolV2::ControlFrame control_frame;
    uint8_t msg_type;

    if (!RCProtocolV2::parseFrameWithType(frame, length, control_frame, msg_type)) {
        std::cerr << "Invalid RC v2 frame received from peer " << peer_id << std::endl;
        return;
    }

    // 控制包：调用电机控制（SCTP ordered 模式已保证有序可靠传输）
    if (msg_type == RCProtocolV2::CONTROL_MSG) {
        // 更新最后发送控制命令的peer_id并应用控制
        {
            std::lock_guard<std::mutex> peer_id_lock(last_control_peer_id_mutex_);
            last_control_peer_id_ = peer_id;
        }
        {
            // 多端场景下：使用互斥锁保护parseFrame，防止并发调用导致电机控制冲突
            std::lock_guard<std::mutex> lock(parse_frame_mutex_);
            // 直接传递控制帧给电机控制器
            motor_controller_->applyControl(control_frame);
        }
    }
    
    // 控制包和心跳包都更新 last_control_frame（用于超时检测）
    {
        std::lock_guard<std::mutex> health_lock(channel_health_mutex_);
        DataChannelHealth &health = channel_health_[peer_id];
        health.last_control_frame = std::chrono::steady_clock::now();
        health.control_timeout_detected = false;
    }
}

void RCClient::healthCheckLoop() {
    while (health_check_running_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(HEALTH_CHECK_INTERVAL_MS));

        if (!health_check_running_) {
            break;
        }

        auto now = std::chrono::steady_clock::now();
        std::string last_control_peer_to_check;

        // 获取最后发送控制命令的peer_id
        {
            std::lock_guard<std::mutex> peer_id_lock(last_control_peer_id_mutex_);
            last_control_peer_to_check = last_control_peer_id_;
        }

        // 检查所有DataChannel的控制帧超时
        {
            std::lock_guard<std::mutex> lock(channel_health_mutex_);
            for (auto &peer_health: channel_health_) {
                const std::string &peer_id = peer_health.first;
                DataChannelHealth &health = peer_health.second;

                // 控制帧超时检测（每个用户独立检测）
                if (!health.control_timeout_detected) {
                    auto control_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now - health.last_control_frame).count();
                    
                    if (control_elapsed > CONTROL_FRAME_TIMEOUT_MS) {
                        health.control_timeout_detected = true;
                        std::cout << "控制帧超时: peer=" << peer_id 
                                << ", 距离最后数据包: " << control_elapsed << "ms" << std::endl;
                        
                        // 只有当超时的用户是最后控制者时，才停止电机
                        if (peer_id == last_control_peer_to_check) {
                            std::cout << "超时用户是最后控制者，自动停止电机（控制帧超时保护）" << std::endl;
                            motor_controller_->stopAll();
                        } else {
                            std::cout << "超时用户不是最后控制者，不停止电机" << std::endl;
                        }
                    }
                }
            }
        }
    }
}

