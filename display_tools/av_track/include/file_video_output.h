#ifndef FILE_VIDEO_OUTPUT_H
#define FILE_VIDEO_OUTPUT_H

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "video_output.h"

// 跨平台兜底视频输出：
//   - macOS / Linux：FIFO（mkfifo）或普通文件，可用 ffplay/ffmpeg 读取
//   - Windows：命名管道（\\.\pipe\xxx）或普通文件
//   - "-" / "stdout"：写标准输出，便于管道到 ffplay
//   - "null" / "none"：丢弃（仍统计帧数）
// 该后端保证在没有虚拟摄像头 API 的平台上也能跑通全链路。
class FileVideoOutput : public VideoOutput {
public:
    // max_file_bytes: 仅对"普通文件"目标生效的大小上限（0 = 不限制）。
    // FIFO / 命名管道不落盘，不受此限制（推荐用于实时场景）。
    explicit FileVideoOutput(VideoPixelFormat format = VideoPixelFormat::RGB24,
                             uint64_t max_file_bytes = 0);
    ~FileVideoOutput() override;

    bool open(const std::string& device) override;
    void close() override;
    bool is_open() const override { return opened_; }

    bool configure(int width, int height, VideoPixelFormat format) override;

    // y4m 容器固定输出 YUV420P（带分辨率头，ffplay 可自动识别）
    VideoPixelFormat preferred_format(VideoPixelFormat requested) const override {
        return y4m_mode_ ? VideoPixelFormat::Y4M : requested;
    }

    bool write_frame(AVFrame* frame) override;
    bool write_raw_frame(const uint8_t* data, size_t size) override;

    int get_width() const override { return width_; }
    int get_height() const override { return height_; }
    VideoPixelFormat get_pixel_format() const override { return format_; }
    const std::string& get_device_path() const override { return device_; }

    uint64_t get_frames_written() const override { return frames_written_.load(); }
    uint64_t get_frames_dropped() const override { return frames_dropped_.load(); }

    const char* backend_name() const override;

    // 消费端示例命令（提示用户如何查看画面）
    std::string consumer_hint() const;

private:
    bool ensure_open();
    void release_handle();
    bool write_bytes(const uint8_t* data, size_t size);
    bool is_pipe_path(const std::string& path) const;
    bool is_y4m_path(const std::string& path) const;
    bool write_y4m_header();

    std::string device_;
    bool opened_{false};
    bool null_mode_{false};
    bool pipe_mode_{false};
    bool stdout_mode_{false};
    bool y4m_mode_{false};
    bool y4m_header_written_{false};

#if defined(_WIN32)
    void* handle_{nullptr};   // Windows: HANDLE（文件 / 命名管道 / stdout）
#else
    int fd_{-1};              // POSIX: 文件 / FIFO / stdout
#endif

    int width_{0};
    int height_{0};
    VideoPixelFormat format_{VideoPixelFormat::RGB24};

    std::vector<uint8_t> scratch_;    // write_frame 打包缓存
    std::vector<uint8_t> y4m_buffer_; // y4m: "FRAME\n" + 帧数据 合并写，避免错位

    // 普通文件模式的大小保护（防止长时间运行把磁盘写满）
    uint64_t max_file_bytes_{0};
    uint64_t bytes_to_file_{0};
    bool limit_warned_{false};
    std::atomic<uint64_t> frames_written_{0};
    std::atomic<uint64_t> frames_dropped_{0};
    uint64_t open_retry_ts_{0};
};

#endif // FILE_VIDEO_OUTPUT_H
