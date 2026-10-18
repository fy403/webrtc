#ifndef PLATFORM_H
#define PLATFORM_H

#include <string>

// 当前运行环境（编译期决定，运行期只做提示）
enum class PlatformKind {
    Linux,
    MacOS,
    Windows,
    Unknown
};

// 当前平台枚举
PlatformKind current_platform();

// 平台展示名："Linux" / "macOS" / "Windows"
const char* platform_name();

// 平台标识："linux" / "macos" / "windows"
const char* platform_id();

// 平台默认的虚拟视频设备：
//   Linux   -> ""（运行时自动扫描 v4l2loopback 设备节点 /dev/videoN）
//   macOS   -> FIFO（可被 ffplay / ffmpeg 直接读取）
//   Windows -> 命名管道 \\.\pipe\webrtc_camera
std::string default_video_device();

// 平台默认的音频输出：
//   Linux   -> PulseAudio 虚拟 sink（webrtc_receiver_sink）
//   其它    -> ""（使用系统默认输出设备）
std::string default_audio_sink();

// 平台输出方案说明（日志/脚本提示用）
const char* video_backend_hint();
const char* audio_backend_hint();

// 是否为类 Unix 终端（支持 ANSI/UTF-8 输出）
bool is_unix_like();

#endif // PLATFORM_H
