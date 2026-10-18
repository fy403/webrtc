#ifndef VIDEO_PIPELINE_H
#define VIDEO_PIPELINE_H

#include <memory>
#include <thread>
#include <atomic>
#include <queue>
#include <mutex>
#include <condition_variable>
#include <functional>
#include <vector>
#include <cstdint>

#include "rtc/rtc.hpp"
#include "video_output.h"
#include "frame_buffer.h"
#include "latency_tracker.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
}

// RTP packet container for decoded processing
struct VideoRTPPacket {
    std::vector<uint8_t> data;
    int64_t timestamp_us;  // microseconds since epoch or relative
};

class VideoPipeline {
public:
    VideoPipeline(LatencyTracker* tracker = nullptr);
    ~VideoPipeline();
    
    // Initialize decoder and video output (v4l2 / file / null，按平台自动选择)
    bool init(VideoOutput* output,
              const std::string& codec_hint = "h264",
              VideoPixelFormat out_format = VideoPixelFormat::RGB24);

    // 固定输出分辨率（0 = 跟随输入）。弱网下对端会动态改变分辨率，
    // 固定尺寸可让消费端(OBS/ffplay/V4L2)始终收到稳定画面。
    void set_output_size(int width, int height) {
        out_width_ = width;
        out_height_ = height;
    }

    // 解码停滞时的回调（用于请求对端关键帧 / 触发重连）
    void set_stall_callback(std::function<void()> cb) {
        on_stall_ = std::move(cb);
    }
    
    // Cleanup resources
    void cleanup();
    
    // Push raw RTP payload data (called from WebRTC onTrack callback)
    void push_rtp_data(const std::byte* data, size_t size);
    
    // Start the decoding thread
    bool start();
    
    // Stop decoding thread
    void stop();
    
    // Check if running
    bool is_running() const { return running_.load(); }
    
    // Get statistics
    int get_width() const;
    int get_height() const;
    double get_fps() const;
    uint64_t get_frames_decoded() const;
    uint64_t get_frames_dropped() const;
    // 被丢弃的损坏帧数（解码报错、会造成撕裂的帧）
    uint64_t get_frames_corrupt() const;

private:
    VideoOutput* video_out_;
    LatencyTracker* tracker_;

    // 输出像素格式（由 config.video_format 决定）
    VideoPixelFormat output_format_{VideoPixelFormat::RGB24};

    // 固定输出尺寸（0 = 跟随输入分辨率）
    int out_width_{0};
    int out_height_{0};

    // 当前 sws 上下文对应的输入参数（输入分辨率变化时只需重建 scaler）
    int sws_src_width_{0};
    int sws_src_height_{0};
    int sws_src_format_{0};
    
    // Codec context
    AVCodecContext* codec_ctx_{nullptr};
    AVCodecParserContext* parser_ctx_{nullptr};
    SwsContext* sws_ctx_{nullptr};
    
    // Codec type (AV_CODEC_ID_H264 or H265)
    enum AVCodecID codec_id_;
    
    // Thread control
    std::atomic<bool> running_{false};
    std::unique_ptr<std::thread> decode_thread_;
    
    // Input queue (RTP packets from WebRTC)
    SafeQueue<VideoRTPPacket> input_queue_;
    
    // 已转换待写的帧（由独立写线程消费）。
    // 关键：把输出 I/O 从解码线程解耦 —— 否则写 FIFO 的背压会拖慢解码，
    // 输入队列堆满后丢弃旧帧会破坏 GOP，导致 PPS/码流错误与画面卡顿。
    // 容量很小(4)：满时丢弃最旧帧，保证实时性优先。
    SafeQueue<std::vector<uint8_t>> out_frames_{4};
    std::unique_ptr<std::thread> write_thread_;
    std::mutex out_mutex_;   // 保护 video_out_（解码线程重配、写线程写）
    
    // Statistics
    std::atomic<uint64_t> frames_decoded_{0};
    std::atomic<uint64_t> frames_dropped_{0};
    std::atomic<uint64_t> frames_corrupt_{0};
    int corrupt_streak_{0};   // 连续损坏帧计数（用于尽早申请关键帧）
    std::atomic<int64_t> last_timestamp_{0};
    
    // Decode loop (runs in separate thread)
    void decode_loop();
    
    // Feed data to FFmpeg parser/decoder
    int feed_decoder(const uint8_t* data, size_t size);
    
    // Receive decoded frame from decoder
    bool receive_frame(AVFrame* frame);
    
    // 输出写线程主循环（消费 out_frames_）
    void write_loop();

    // Convert and queue frame for output
    bool output_frame(AVFrame* frame);
    
    // Detect codec from SDP or first packet
    bool detect_codec(const std::string& hint);

    // 解码自愈：弱网/重连后码流缺少新的关键帧(SPS/PPS+IDR)时，解码器会一直
    // 返回 EAGAIN 而永久不出帧。检测到"有输入但长时间无输出"就重建解码器。
    void reset_decoder();

    // 缓存码流里的 SPS/PPS（弱网下带内参数集常丢失）。
    // 重建解码器时注入，避免 "non-existing PPS 0 referenced" 导致长时间黑屏。
    void cache_parameter_sets(const uint8_t* data, size_t size);
    std::vector<uint8_t> sps_pps_;

    static int64_t now_ms();

    // 解码停滞回调
    std::function<void()> on_stall_;

    // 重建解码器所需的原始 codec hint
    std::string codec_hint_{"h264"};
    std::atomic<int64_t> last_input_ms_{0};
    std::atomic<int64_t> last_decode_ms_{0};
};

#endif // VIDEO_PIPELINE_H
