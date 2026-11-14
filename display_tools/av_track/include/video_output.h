#ifndef VIDEO_OUTPUT_H
#define VIDEO_OUTPUT_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "platform.h"

extern "C" {
#include <libavutil/pixfmt.h>
}

struct AVFrame;

// 平台无关的像素格式，各后端自行映射为原生格式
// （Linux/V4L2 -> V4L2_PIX_FMT_*，文件/FIFO -> 原始帧排列）
enum class VideoPixelFormat {
    RGB24,   // 3 bytes/pixel
    BGR24,   // 3 bytes/pixel
    YUYV,    // 2 bytes/pixel (packed 4:2:2)
    NV12,    // 1.5 bytes/pixel (semi-planar 4:2:0)
    Y4M      // 1.5 bytes/pixel，YUV4MPEG2 容器（YUV420P），
             // 带分辨率/帧率头，ffplay/ffmpeg 可自动识别，无需 -video_size
};

// 视频输出统一接口：上层 pipeline 只依赖该接口，不关心具体平台
class VideoOutput {
public:
    virtual ~VideoOutput() = default;

    // 打开输出目标（设备节点 / FIFO / 管道 / 文件 / "null"）
    virtual bool open(const std::string& device) = 0;

    // 关闭输出
    virtual void close() = 0;

    // 是否已就绪
    virtual bool is_open() const = 0;

    // 配置分辨率与像素格式
    virtual bool configure(int width, int height, VideoPixelFormat format) = 0;

    // 写一帧（内部按 format 打包后落盘/推送）
    virtual bool write_frame(AVFrame* frame) = 0;

    // 写已打包好的原始数据
    virtual bool write_raw_frame(const uint8_t* data, size_t size) = 0;

    virtual int get_width() const = 0;
    virtual int get_height() const = 0;
    virtual VideoPixelFormat get_pixel_format() const = 0;
    virtual const std::string& get_device_path() const = 0;

    // 统计
    virtual uint64_t get_frames_written() const = 0;
    virtual uint64_t get_frames_dropped() const = 0;

    // 后端名（日志用）：v4l2 / file / null
    virtual const char* backend_name() const = 0;

    // 后端实际希望收到的像素格式（例如 y4m 容器固定要 YUV420P）。
    // 默认直接采用上层请求的格式。
    virtual VideoPixelFormat preferred_format(VideoPixelFormat requested) const {
        return requested;
    }
};

// 格式工具
const char* video_pixel_format_name(VideoPixelFormat format);
VideoPixelFormat video_pixel_format_from_name(const std::string& name,
                                              VideoPixelFormat fallback = VideoPixelFormat::RGB24);
AVPixelFormat to_av_pixel_format(VideoPixelFormat format);
// 单个像素占用字节数（YUV 子采样返回平均值，用于容量估算）
double video_pixel_format_bpp(VideoPixelFormat format);

// 工厂：按平台 + 设备字符串自动选择并回退后端
class VideoOutputFactory {
public:
    // device 为空 / "auto" 时使用平台默认；不可用时自动回退到文件/Null 后端
    // max_file_mb: 仅对普通文件目标生效的写入上限（0 = 不限）
    static std::unique_ptr<VideoOutput> create(const std::string& device,
                                               VideoPixelFormat format = VideoPixelFormat::RGB24,
                                               int max_file_mb = 0);

    // 平台默认设备（见 platform::default_video_device）
    static std::string default_device();
};

#endif // VIDEO_OUTPUT_H
