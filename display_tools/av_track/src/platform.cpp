#include "platform.h"

#include <cstdlib>

#if defined(_WIN32) || defined(_WIN64)
#define RECV_PLATFORM_WINDOWS 1
#elif defined(__APPLE__)
#define RECV_PLATFORM_MACOS 1
#elif defined(__linux__) || defined(__unix__)
#define RECV_PLATFORM_LINUX 1
#else
#define RECV_PLATFORM_UNKNOWN 1
#endif

PlatformKind current_platform() {
#if defined(RECV_PLATFORM_WINDOWS)
    return PlatformKind::Windows;
#elif defined(RECV_PLATFORM_MACOS)
    return PlatformKind::MacOS;
#elif defined(RECV_PLATFORM_LINUX)
    return PlatformKind::Linux;
#else
    return PlatformKind::Unknown;
#endif
}

const char* platform_name() {
    switch (current_platform()) {
        case PlatformKind::Linux:   return "Linux";
        case PlatformKind::MacOS:   return "macOS";
        case PlatformKind::Windows: return "Windows";
        default:                    return "Unknown";
    }
}

const char* platform_id() {
    switch (current_platform()) {
        case PlatformKind::Linux:   return "linux";
        case PlatformKind::MacOS:   return "macos";
        case PlatformKind::Windows: return "windows";
        default:                    return "unknown";
    }
}

namespace {

// 临时目录（macOS/Windows 与脚本保持一致的 FIFO / 管道位置）
std::string temp_dir() {
#if defined(RECV_PLATFORM_WINDOWS)
    const char* vars[] = {"TEMP", "TMP"};
#else
    const char* vars[] = {"TMPDIR", "TMP", "TEMP"};
#endif
    for (const char* v : vars) {
        if (const char* value = std::getenv(v)) {
            std::string dir(value);
            if (!dir.empty()) {
                if (dir.back() != '/' && dir.back() != '\\') {
#if defined(RECV_PLATFORM_WINDOWS)
                    dir.push_back('\\');
#else
                    dir.push_back('/');
#endif
                }
                return dir;
            }
        }
    }
#if defined(RECV_PLATFORM_WINDOWS)
    return "C:\\Windows\\Temp\\";
#else
    return "/tmp/";
#endif
}

}  // namespace

std::string default_video_device() {
#if defined(RECV_PLATFORM_LINUX)
    // 空字符串：运行时扫描 /dev/videoN 寻找支持 VIDEO_OUTPUT 的节点
    return "";
#elif defined(RECV_PLATFORM_MACOS)
    // .y4m：自带分辨率头的 YUV4MPEG2 流，ffplay -i 即可播放（无需指定分辨率）
    return temp_dir() + "webrtc_camera.y4m";
#elif defined(RECV_PLATFORM_WINDOWS)
    return "\\\\.\\pipe\\webrtc_camera.y4m";
#else
    return "";
#endif
}

std::string default_audio_sink() {
#if defined(RECV_PLATFORM_LINUX)
    return "webrtc_receiver_sink";
#else
    // macOS -> CoreAudio 默认输出设备；Windows -> WinMM 默认输出设备
    return "";
#endif
}

const char* video_backend_hint() {
#if defined(RECV_PLATFORM_LINUX)
    return "v4l2loopback (/dev/videoN)，系统级虚拟摄像头，OBS/Zoom 可直接选用";
#elif defined(RECV_PLATFORM_MACOS)
    return "无系统级虚拟摄像头 API，默认输出 Y4M(YUV4MPEG2) 流到 FIFO；"
           "ffplay -i <fifo> 即可播放，或配合 OBS Virtual Camera / CamTwist 等插件";
#elif defined(RECV_PLATFORM_WINDOWS)
    return "无系统级虚拟摄像头 API，默认输出 Y4M(YUV4MPEG2) 流到命名管道；"
           "ffplay -i <pipe> 即可播放，或配合 OBS Virtual Camera(DirectShow) 使用";
#else
    return "未知平台，视频输出将退化为文件/丢弃模式";
#endif
}

const char* audio_backend_hint() {
#if defined(RECV_PLATFORM_LINUX)
    return "PulseAudio / PipeWire 虚拟 sink（可当作虚拟麦克风使用）";
#elif defined(RECV_PLATFORM_MACOS)
    return "CoreAudio(AudioQueue) 默认输出设备；如需虚拟麦克风请安装 BlackHole / Loopback";
#elif defined(RECV_PLATFORM_WINDOWS)
    return "WinMM(waveOut) 默认输出设备；如需虚拟麦克风请安装 VB-CABLE";
#else
    return "未知平台，音频将被丢弃";
#endif
}

bool is_unix_like() {
    return current_platform() != PlatformKind::Windows;
}
