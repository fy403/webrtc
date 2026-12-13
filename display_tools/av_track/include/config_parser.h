#ifndef CONFIG_PARSER_H
#define CONFIG_PARSER_H

#include <string>
#include <vector>
#include <optional>

// Configuration structure for WebRTC receiver
struct Config {
    // Signaling server settings
    std::string signaling_url = "ws://tx.fy403.cn:8000";
    
    // ICE/STUN/TURN servers
    struct {
        std::string stun_server = "stun.l.google.com:19302";
        std::string turn_server = "turn:tx.fy403.cn:3478?transport=udp";
        std::string turn_username = "fy403";
        std::string turn_password = "qwertyuiop";
    } ice;
    
    // Connection settings
    std::string remote_id;
    bool auto_reconnect = true;
    int reconnect_interval_min = 500;      // ms
    int reconnect_interval_max = 3000;     // ms
    int max_reconnect_attempts = 120;
    
    // Video output settings
    // video_device 留空时按平台自动选择：
    //   Linux -> v4l2loopback (/dev/videoN)；macOS -> FIFO；Windows -> 命名管道
    std::string video_device;
    // 可选：按平台指定（优先级高于 video_device）
    std::string video_device_linux;
    std::string video_device_macos;
    std::string video_device_windows;
    std::string video_format = "RGB24";

    // 固定输出分辨率（0 = 跟随输入）。
    // 弱网下对端会动态降分辨率，固定输出尺寸可避免消费端(OBS/ffplay)画面错乱。
    int video_width = 0;
    int video_height = 0;

    // 普通文件输出目标的大小上限(MB)，0 = 不限。
    // FIFO/命名管道不落盘，不受此限制。
    int video_file_max_mb = 1024;
    
    // Audio output settings
    struct {
        std::string sink_name = "webrtc_receiver_sink";
        int sample_rate = 48000;
        int channels = 2;
    } audio;
    
    // Latency tracking
    bool enable_latency_tracking = true;
    double stats_interval = 1.0;  // seconds
};

class ConfigParser {
public:
    // Load config from file (returns default if file doesn't exist)
    static Config load(const std::string& filepath);
    
    // Parse command line arguments, override config values
    static void parse_args(int argc, char* argv[], Config& config);
    
    // Validate configuration, return error message or empty string on success
    static std::string validate(const Config& config);

private:
    static std::vector<std::string> tokenize(const std::string& line, char delimiter = '=');
};

#endif // CONFIG_PARSER_H
