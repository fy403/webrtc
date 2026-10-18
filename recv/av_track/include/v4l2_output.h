#ifndef V4L2_OUTPUT_H
#define V4L2_OUTPUT_H

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "video_output.h"

// Linux 虚拟摄像头后端：v4l2loopback (/dev/videoN)
class V4LOutput : public VideoOutput {
public:
    V4LOutput();
    ~V4LOutput() override;

    // 打开设备；device 为空时自动扫描可用的 V4L2 输出设备
    bool open(const std::string& device_path) override;

    void close() override;
    bool is_open() const override { return fd_ >= 0; }

    bool configure(int width, int height, VideoPixelFormat format) override;

    bool write_frame(AVFrame* frame) override;
    bool write_raw_frame(const uint8_t* data, size_t size) override;

    int get_width() const override { return width_; }
    int get_height() const override { return height_; }
    VideoPixelFormat get_pixel_format() const override { return pixel_format_; }
    const std::string& get_device_path() const override { return device_path_; }

    uint64_t get_frames_written() const override { return frames_written_.load(); }
    uint64_t get_frames_dropped() const override { return frames_dropped_.load(); }

    const char* backend_name() const override { return "v4l2"; }

    // 扫描 /dev/videoN，返回第一个支持 VIDEO_OUTPUT 的设备（优先 v4l2loopback）
    static std::string find_output_device();

    // 像素格式 -> V4L2 fourcc
    static uint32_t to_v4l2_format(VideoPixelFormat format);

private:
    bool setup_buffers();
    void unsetup_buffers();
    bool queue_buffer(int index);

    std::string device_path_;
    int fd_{-1};  // V4L2 文件描述符

    int width_{0};
    int height_{0};
    VideoPixelFormat pixel_format_{VideoPixelFormat::RGB24};

    // 缓冲管理（mmap）
    static constexpr int NUM_BUFFERS = 4;
    struct BufferInfo {
        void* start;
        size_t length;
    };
    BufferInfo buffers_[NUM_BUFFERS]{};
    int current_buffer_{0};

    std::vector<uint8_t> scratch_;  // 打包后的帧缓存

    std::atomic<uint64_t> frames_written_{0};
    std::atomic<uint64_t> frames_dropped_{0};
};

#endif // V4L2_OUTPUT_H
