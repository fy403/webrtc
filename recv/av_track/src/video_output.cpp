#include "video_output.h"

#include <atomic>
#include <cctype>
#include <iostream>

#include "file_video_output.h"
#include "platform.h"

#if defined(__linux__)
#include "v4l2_output.h"
#endif

extern "C" {
#include <libavutil/pixfmt.h>
}

// ---------------------------------------------------------------------------
// 格式工具
// ---------------------------------------------------------------------------

const char* video_pixel_format_name(VideoPixelFormat format) {
    switch (format) {
        case VideoPixelFormat::RGB24: return "RGB24";
        case VideoPixelFormat::BGR24: return "BGR24";
        case VideoPixelFormat::YUYV:  return "YUYV";
        case VideoPixelFormat::NV12:  return "NV12";
        case VideoPixelFormat::Y4M:   return "Y4M";
    }
    return "RGB24";
}

VideoPixelFormat video_pixel_format_from_name(const std::string& name,
                                              VideoPixelFormat fallback) {
    std::string upper;
    upper.reserve(name.size());
    for (char c : name) {
        upper.push_back(static_cast<char>(::toupper(static_cast<unsigned char>(c))));
    }

    if (upper == "RGB24" || upper == "RGB" || upper == "RAW") return VideoPixelFormat::RGB24;
    if (upper == "BGR24" || upper == "BGR")                   return VideoPixelFormat::BGR24;
    if (upper == "YUYV" || upper == "YUY2")                   return VideoPixelFormat::YUYV;
    if (upper == "NV12")                                      return VideoPixelFormat::NV12;
    if (upper == "Y4M" || upper == "YUV4MPEG" ||
        upper == "YUV4MPEG2" || upper == "YUV4MPEGPIPE")      return VideoPixelFormat::Y4M;

    return fallback;
}

AVPixelFormat to_av_pixel_format(VideoPixelFormat format) {
    switch (format) {
        case VideoPixelFormat::RGB24: return AV_PIX_FMT_RGB24;
        case VideoPixelFormat::BGR24: return AV_PIX_FMT_BGR24;
        case VideoPixelFormat::YUYV:  return AV_PIX_FMT_YUYV422;
        case VideoPixelFormat::NV12:  return AV_PIX_FMT_NV12;
        case VideoPixelFormat::Y4M:   return AV_PIX_FMT_YUV420P;
    }
    return AV_PIX_FMT_RGB24;
}

double video_pixel_format_bpp(VideoPixelFormat format) {
    switch (format) {
        case VideoPixelFormat::RGB24:
        case VideoPixelFormat::BGR24:
            return 3.0;
        case VideoPixelFormat::YUYV:
            return 2.0;
        case VideoPixelFormat::NV12:
        case VideoPixelFormat::Y4M:
            return 1.5;
    }
    return 3.0;
}

// ---------------------------------------------------------------------------
// Null 后端：丢弃帧，仅统计（用于 --video-device null 或全部后端不可用时兜底）
// ---------------------------------------------------------------------------

namespace {

class NullVideoOutput : public VideoOutput {
public:
    explicit NullVideoOutput(VideoPixelFormat format) : format_(format) {}

    bool open(const std::string& device) override {
        device_ = device.empty() ? "null" : device;
        return true;
    }
    void close() override {}
    bool is_open() const override { return true; }

    bool configure(int width, int height, VideoPixelFormat format) override {
        width_ = width;
        height_ = height;
        format_ = format;
        return true;
    }

    bool write_frame(AVFrame*) override {
        frames_written_.fetch_add(1);
        return true;
    }

    bool write_raw_frame(const uint8_t*, size_t) override {
        frames_written_.fetch_add(1);
        return true;
    }

    int get_width() const override { return width_; }
    int get_height() const override { return height_; }
    VideoPixelFormat get_pixel_format() const override { return format_; }
    const std::string& get_device_path() const override { return device_; }

    uint64_t get_frames_written() const override { return frames_written_.load(); }
    uint64_t get_frames_dropped() const override { return 0; }

    const char* backend_name() const override { return "null"; }

private:
    std::string device_{"null"};
    int width_{0};
    int height_{0};
    VideoPixelFormat format_{VideoPixelFormat::RGB24};
    std::atomic<uint64_t> frames_written_{0};
};

std::string trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool is_null_device(const std::string& device) {
    std::string lower;
    for (char c : device) {
        lower.push_back(static_cast<char>(::tolower(static_cast<unsigned char>(c))));
    }
    return lower == "null" || lower == "none" || lower == "off" || lower == "disable";
}

bool looks_like_v4l2_device(const std::string& device) {
    return device.rfind("/dev/video", 0) == 0;
}

}  // namespace

// ---------------------------------------------------------------------------
// 工厂
// ---------------------------------------------------------------------------

std::string VideoOutputFactory::default_device() {
    return default_video_device();
}

std::unique_ptr<VideoOutput> VideoOutputFactory::create(const std::string& device_in,
                                                        VideoPixelFormat format,
                                                        int max_file_mb) {
    std::string device = trim(device_in);

    // 空 / auto -> 平台默认设备
    if (device.empty() || device == "auto") {
        device = default_video_device();
    }

    // 非 Linux 平台收到 /dev/video*，自动切换到该平台默认方案
    if (current_platform() != PlatformKind::Linux && looks_like_v4l2_device(device)) {
        std::cerr << "[VideoOutput] '" << device << "' 仅适用于 Linux，"
                  << "当前平台(" << platform_name() << ")自动切换为默认输出" << std::endl;
        device = default_video_device();
    }

    // 显式关闭视频输出
    if (is_null_device(device)) {
        std::cout << "[VideoOutput] 视频输出已禁用(null 后端)" << std::endl;
        auto out = std::make_unique<NullVideoOutput>(format);
        out->open("null");
        return out;
    }

#if defined(__linux__)
    // Linux：优先 v4l2loopback 虚拟摄像头
    if (looks_like_v4l2_device(device) || device.empty()) {
        auto v4l2 = std::make_unique<V4LOutput>();
        if (v4l2->open(device)) {
            return v4l2;
        }
        std::cerr << "[VideoOutput] 无法打开 V4L2 设备 '" << device
                  << "'，回退到文件/FIFO 输出" << std::endl;
        device = "/tmp/webrtc_camera.fifo";
    }
#endif

    // 通用后端：FIFO / 命名管道 / 文件 / stdout
    uint64_t max_bytes = max_file_mb > 0
        ? static_cast<uint64_t>(max_file_mb) * 1024ULL * 1024ULL
        : 0ULL;
    auto file_out = std::make_unique<FileVideoOutput>(format, max_bytes);
    if (file_out->open(device)) {
        std::cout << "[VideoOutput] 使用文件/管道后端: " << device << std::endl;
        return file_out;
    }

    std::cerr << "[VideoOutput] 所有视频后端均不可用，帧将被丢弃" << std::endl;
    auto null_out = std::make_unique<NullVideoOutput>(format);
    null_out->open("null");
    return null_out;
}
