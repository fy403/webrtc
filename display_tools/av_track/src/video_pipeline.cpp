#include "video_pipeline.h"
#include <iostream>
#include <chrono>
#include <cstring>

extern "C" {
#include <libavutil/opt.h>
#include <libavutil/imgutils.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
}

namespace {
// 有 RTP 输入但持续这么久没有解码输出，就认为解码器卡死（等待不存在的关键帧）
constexpr int64_t kStallResetMs = 3000;
}  // namespace

VideoPipeline::VideoPipeline(LatencyTracker* tracker)
    : video_out_(nullptr), tracker_(tracker),
      codec_ctx_(nullptr), parser_ctx_(nullptr), sws_ctx_(nullptr),
      codec_id_(AV_CODEC_ID_H264) {}

VideoPipeline::~VideoPipeline() {
    cleanup();
}

bool VideoPipeline::init(VideoOutput* output, const std::string& codec_hint,
                         VideoPixelFormat out_format) {
    video_out_ = output;
    output_format_ = out_format;
    codec_hint_ = codec_hint;
    
    // Detect codec from hint or default to H.264
    if (!detect_codec(codec_hint)) {
        std::cerr << "[VideoPipeline] Failed to detect/initialize codec" << std::endl;
        return false;
    }
    
    return true;
}

bool VideoPipeline::detect_codec(const std::string& hint) {
    std::string lower_hint = hint;
    std::transform(lower_hint.begin(), lower_hint.end(),
                  lower_hint.begin(), ::tolower);
    
    if (lower_hint.find("h265") != std::string::npos || 
        lower_hint.find("hevc") != std::string::npos)
    {
        codec_id_ = AV_CODEC_ID_H265;
    } else {
        codec_id_ = AV_CODEC_ID_H264;  // Default
    }
    
    // Find decoder
    const AVCodec* codec = avcodec_find_decoder(codec_id_);
    if (!codec) {
        std::cerr << "[VideoPipeline] Codec not found: " << hint << std::endl;
        return false;
    }
    
    // Allocate codec context
    codec_ctx_ = avcodec_alloc_context3(codec);
    if (!codec_ctx_) {
        std::cerr << "[VideoPipeline] Failed to allocate codec context" << std::endl;
        return false;
    }
    
    // Enable low-latency options (for H.264/H.265)
    if (codec_id_ == AV_CODEC_ID_H264) {
        av_opt_set_int(codec_ctx_->priv_data, "tune", 0 /* zerolatency */, 0);
    }
    
    // Enable low-latency options
    codec_ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
    codec_ctx_->thread_type = FF_THREAD_SLICE;
    codec_ctx_->thread_count = 0;  // auto

    // 弱网：开启错误隐藏。个别宏块损坏时用运动矢量猜测填充，
    // 而不是整帧丢弃（避免大面积花屏/卡顿）
    codec_ctx_->error_concealment = FF_EC_GUESS_MVS | FF_EC_DEBLOCK;

    // 注入已缓存的 SPS/PPS：重建解码器后若没有参数集，
    // 每个 P 帧都会报 "non-existing PPS 0 referenced" 直到下一个 IDR
    if (!sps_pps_.empty()) {
        codec_ctx_->extradata = static_cast<uint8_t*>(
            av_malloc(sps_pps_.size() + AV_INPUT_BUFFER_PADDING_SIZE));
        if (codec_ctx_->extradata) {
            memcpy(codec_ctx_->extradata, sps_pps_.data(), sps_pps_.size());
            memset(codec_ctx_->extradata + sps_pps_.size(), 0, AV_INPUT_BUFFER_PADDING_SIZE);
            codec_ctx_->extradata_size = static_cast<int>(sps_pps_.size());
        }
    }

    // Open codec
    int ret = avcodec_open2(codec_ctx_, codec, nullptr);
    if (ret < 0) {
        char errbuf[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(ret, errbuf, sizeof(errbuf));
        std::cerr << "[VideoPipeline] Failed to open codec: " << errbuf << std::endl;
        avcodec_free_context(&codec_ctx_);
        return false;
    }
    
    // Create parser for extracting NALUs from byte stream
    parser_ctx_ = av_parser_init(codec_id_);
    if (!parser_ctx_) {
        std::cerr << "[VideoPipeline] Failed to create parser" << std::endl;
        // Parser is optional, can work without it for Annex B input
    }
    
    std::cout << "[VideoPipeline] Initialized with codec: " 
              << (codec_id_ == AV_CODEC_ID_H264 ? "H.264" : "H.265") << std::endl;
    
    return true;
}

void VideoPipeline::cleanup() {
    stop();
    
    if (sws_ctx_) {
        sws_freeContext(sws_ctx_);
        sws_ctx_ = nullptr;
    }
    
    if (parser_ctx_) {
        av_parser_close(parser_ctx_);
        parser_ctx_ = nullptr;
    }
    
    if (codec_ctx_) {
        avcodec_free_context(&codec_ctx_);
    }
    
    input_queue_.close();
    out_frames_.clear();
}

int64_t VideoPipeline::now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void VideoPipeline::push_rtp_data(const std::byte* data, size_t size) {
    VideoRTPPacket packet;
    packet.data.resize(size);
    memcpy(packet.data.data(), data, size);
    packet.timestamp_us = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();

    last_input_ms_.store(now_ms());
    
    input_queue_.push(std::move(packet));
    
    if (tracker_) tracker_->record_point(LatencyPoint::WEBRTC_RECEIVED);
}

void VideoPipeline::cache_parameter_sets(const uint8_t* data, size_t size) {
    if (!data || size < 5) return;

    std::vector<uint8_t> collected;
    size_t pos = 0;

    // 扫描 Annex B 起始码（00 00 01 / 00 00 00 01），收集 SPS(7) / PPS(8)
    while (pos + 3 < size) {
        if (data[pos] != 0 || data[pos + 1] != 0 || data[pos + 2] != 1) {
            pos++;
            continue;
        }

        size_t nal_begin = pos + 3;
        size_t search = nal_begin;
        size_t nal_end = size;

        while (search + 2 < size) {
            if (data[search] == 0 && data[search + 1] == 0 && data[search + 2] == 1) {
                nal_end = search;
                break;
            }
            search++;
        }

        if (nal_begin < nal_end) {
            uint8_t nal_type = data[nal_begin] & 0x1F;
            if (nal_type == 7 || nal_type == 8) {   // SPS / PPS
                collected.insert(collected.end(), data + pos, data + nal_end);
            }
        }

        pos = (nal_end < size) ? nal_end : size;
    }

    if (!collected.empty()) {
        sps_pps_ = std::move(collected);
    }
}

void VideoPipeline::reset_decoder() {
    std::cerr << "[VideoPipeline] 解码停滞，重建解码器并请求关键帧(IDR)" << std::endl;

    // 主动向对端索取关键帧（RTCP PLI）
    if (on_stall_) {
        on_stall_();
    }

    if (codec_ctx_) {
        // 冲刷解码器中残留的包
        avcodec_send_packet(codec_ctx_, nullptr);
        AVFrame* flush_frame = av_frame_alloc();
        if (flush_frame) {
            while (avcodec_receive_frame(codec_ctx_, flush_frame) == 0) {}
            av_frame_free(&flush_frame);
        }
        avcodec_free_context(&codec_ctx_);
        codec_ctx_ = nullptr;
    }

    // scaler 依赖旧的输入尺寸，一并重置，下次按新帧重建
    if (sws_ctx_) {
        sws_freeContext(sws_ctx_);
        sws_ctx_ = nullptr;
    }
    sws_src_width_ = 0;
    sws_src_height_ = 0;
    sws_src_format_ = 0;

    // 丢掉重建前积压的旧数据，让新的关键帧尽快进入
    input_queue_.clear();

    if (!detect_codec(codec_hint_)) {
        std::cerr << "[VideoPipeline] 解码器重建失败" << std::endl;
    }
}

bool VideoPipeline::start() {
    if (running_.load()) return true;
    
    running_.store(true);
    decode_thread_ = std::make_unique<std::thread>(&VideoPipeline::decode_loop, this);
    write_thread_ = std::make_unique<std::thread>(&VideoPipeline::write_loop, this);
    
    std::cout << "[VideoPipeline] Started decoding thread + output thread" << std::endl;
    return true;
}

void VideoPipeline::stop() {
    if (!running_.load()) return;
    
    running_.store(false);
    input_queue_.close();
    out_frames_.close();
    
    if (decode_thread_ && decode_thread_->joinable() &&
        decode_thread_->get_id() != std::this_thread::get_id()) {
        decode_thread_->join();
    }
    decode_thread_.reset();

    if (write_thread_ && write_thread_->joinable() &&
        write_thread_->get_id() != std::this_thread::get_id()) {
        write_thread_->join();
    }
    write_thread_.reset();
    
    std::cout << "[VideoPipeline] Stopped" << std::endl;
}

void VideoPipeline::write_loop() {
    while (running_.load()) {
        std::vector<uint8_t> frame;
        if (!out_frames_.pop(frame)) {
            break;  // 队列关闭
        }

        std::lock_guard<std::mutex> lock(out_mutex_);
        if (video_out_ && video_out_->is_open()) {
            video_out_->write_raw_frame(frame.data(), frame.size());
        }
    }
}

void VideoPipeline::decode_loop() {
    AVPacket* pkt = av_packet_alloc();
    AVFrame* decoded_frame = av_frame_alloc();
    
    if (!pkt || !decoded_frame) {
        std::cerr << "[VideoPipeline] Failed to allocate packet/frame" << std::endl;
        if (pkt) av_packet_free(&pkt);
        if (decoded_frame) av_frame_free(&decoded_frame);
        return;
    }
    
    while (running_.load()) {
        VideoRTPPacket rtp_packet;
        
        if (!input_queue_.pop(rtp_packet)) {
            break;  // Queue closed
        }

        // 解码自愈：持续有输入但从未/久无输出 -> 重建解码器并请求关键帧
        // （last_decode_ms_ == 0 表示一次都没解出来，例如弱网丢了 SPS/PPS+IDR）
        {
            int64_t now = now_ms();
            int64_t last_in = last_input_ms_.load();
            int64_t last_dec = last_decode_ms_.load();

            bool fed_recently = (last_in > 0) && ((now - last_in) < kStallResetMs);
            bool no_output = (last_dec == 0) || ((now - last_dec) > kStallResetMs);

            if (fed_recently && no_output) {
                reset_decoder();
                last_decode_ms_.store(now);  // 重置计时，避免每帧都重建
                continue;
            }
        }
        
        if (tracker_) tracker_->record_point(LatencyPoint::DECODE_STARTED);
        
        // Feed data to FFmpeg parser/decoder
        int ret = feed_decoder(rtp_packet.data.data(), rtp_packet.data.size());
        
        if (ret < 0) {
            frames_dropped_.fetch_add(1);
            continue;
        }
        
        // Try to receive decoded frames
        while (running_.load() && receive_frame(decoded_frame)) {
            last_decode_ms_.store(now_ms());

            // 解码器报告的损坏帧（丢分片/码流不完整）：直接丢弃，不送给输出。
            // 显示半解码的帧会造成大面积撕裂，保留上一帧反而更平滑。
            if (decoded_frame->flags & AV_FRAME_FLAG_CORRUPT) {
                corrupt_streak_++;
                frames_dropped_.fetch_add(1);
                frames_corrupt_.fetch_add(1);

                // 连续损坏说明参考链已断，立即申请关键帧，不要等 3 秒停滞
                if (corrupt_streak_ >= 3 && on_stall_) {
                    on_stall_();
                    corrupt_streak_ = 0;
                }

                av_frame_unref(decoded_frame);
                continue;
            }
            corrupt_streak_ = 0;

            if (tracker_) tracker_->record_point(LatencyPoint::DECODE_COMPLETED);
            
            // Output to V4L2
            if (!output_frame(decoded_frame)) {
                frames_dropped_.fetch_add(1);
            } else {
                frames_decoded_.fetch_add(1);
                if (tracker_) tracker_->record_point(LatencyPoint::V4L2_WRITTEN);
            }

            av_frame_unref(decoded_frame);
        }
    }
    
    av_packet_free(&pkt);
    av_frame_free(&decoded_frame);
    
    std::cout <<("[VideoPipeline] Decode thread exited. Stats: decoded=" + 
              std::to_string(frames_decoded_.load()) +
              ", dropped=" + std::to_string(frames_dropped_.load())) << std::endl;
}

int VideoPipeline::feed_decoder(const uint8_t* data, size_t size) {
    // 顺手缓存 SPS/PPS，供重建解码器时注入（弱网易丢参数集）
    cache_parameter_sets(data, size);

    // The RTP depacketizer (H264RtpDepacketizer) already outputs complete
    // Annex B access units with 00 00 00 01 start codes.
    // Feed directly to decoder — no av_parser_parse2 needed.
    // (The parser was splitting/reassembling NALs across calls which caused
    //  SPS/PPS to be lost, producing "non-existing PPS" decode errors.)
    
    AVPacket* pkt = av_packet_alloc();
    if (!pkt) return -1;
    
    pkt->data = const_cast<uint8_t*>(data);
    pkt->size = static_cast<int>(size);
    
    int ret = avcodec_send_packet(codec_ctx_, pkt);
    av_packet_free(&pkt);
    
    if (ret < 0 && ret != AVERROR(EAGAIN) && ret != AVERROR_EOF) {
        char errbuf[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(ret, errbuf, sizeof(errbuf));
        std::cerr << "[VideoPipeline] send_packet error: " << errbuf 
                  << " (ret=" << ret << ")" << std::endl;
        return ret;
    }
    
    return 0;
}

bool VideoPipeline::receive_frame(AVFrame* frame) {
    int ret = avcodec_receive_frame(codec_ctx_, frame);
    
    if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
        return false;  // No frame available yet
    }
    
    if (ret < 0) {
        return false;
    }
    
    last_timestamp_.store(frame->pts);
    return true;
}

bool VideoPipeline::output_frame(AVFrame* frame) {
    if (!video_out_ || !video_out_->is_open()) {
        return false;
    }

    // 目标输出尺寸：配置了固定分辨率就缩放过去（弱网下对端会动态改分辨率），
    // 否则跟随输入尺寸
    int dst_w = out_width_ > 0 ? out_width_ : frame->width;
    int dst_h = out_height_ > 0 ? out_height_ : frame->height;

    // 输出设备需要重配（目标尺寸变化）—— 与写线程互斥
    std::lock_guard<std::mutex> lock(out_mutex_);

    if (dst_w != video_out_->get_width() || dst_h != video_out_->get_height())
    {
        std::cout << "[VideoPipeline] Output size: " << dst_w << "x" << dst_h
                  << " (source: " << frame->width << "x" << frame->height << ")" << std::endl;
        
        // Reconfigure output (v4l2 device / FIFO / file ...)
        std::string dev = video_out_->get_device_path();
        video_out_->close();
        if (!video_out_->open(dev)) {
            std::cerr << "[VideoPipeline] Failed to reopen video output after resolution change" << std::endl;
            return false;
        }
        
        // 后端可能要求特定格式（如 y4m 容器固定 YUV420P）
        VideoPixelFormat out_fmt = video_out_->preferred_format(output_format_);
        
        // Configure new format (platform-independent pixel format)
        if (!video_out_->configure(dst_w, dst_h, out_fmt)) {
            std::cerr << "[VideoPipeline] Failed to configure output: "
                      << dst_w << "x" << dst_h << std::endl;
            return false;
        }
    }

    // scaler 需要重建：输入分辨率/格式变化，或上面刚建过还没建
    // （输入可变、输出固定时，这里只重建 scaler，不重配输出设备）
    if (!sws_ctx_ ||
        sws_src_width_ != frame->width ||
        sws_src_height_ != frame->height ||
        sws_src_format_ != frame->format)
    {
        if (sws_ctx_) {
            sws_freeContext(sws_ctx_);
            sws_ctx_ = nullptr;
        }

        AVPixelFormat target = to_av_pixel_format(video_out_->preferred_format(output_format_));
        sws_ctx_ = sws_getContext(
            frame->width, frame->height,
            static_cast<AVPixelFormat>(frame->format),
            dst_w, dst_h,
            target,
            SWS_BILINEAR, nullptr, nullptr, nullptr
        );
        if (!sws_ctx_) {
            std::cerr << "[VideoPipeline] Failed to create sws context for "
                      << frame->width << "x" << frame->height
                      << " fmt=" << frame->format << std::endl;
            return false;
        }

        sws_src_width_ = frame->width;
        sws_src_height_ = frame->height;
        sws_src_format_ = frame->format;

        std::cout << "[VideoPipeline] SWS scaler ready: "
                  << av_get_pix_fmt_name(static_cast<AVPixelFormat>(frame->format))
                  << " " << frame->width << "x" << frame->height
                  << " -> " << av_get_pix_fmt_name(target)
                  << " " << dst_w << "x" << dst_h << std::endl;
    }
    
    // Safety: don't proceed if sws context is not ready
    if (!sws_ctx_) {
        return false;
    }
    
    // Convert YUV to BGR24 for V4L2 output
    AVFrame* rgb_frame = av_frame_alloc();
    if (!rgb_frame) return false;
    
    rgb_frame->format = to_av_pixel_format(video_out_->preferred_format(output_format_));
    rgb_frame->width = dst_w;
    rgb_frame->height = dst_h;
    
    int ret = av_frame_get_buffer(rgb_frame, 32);
    if (ret < 0) {
        av_frame_free(&rgb_frame);
        return false;
    }
    
    ret = av_frame_make_writable(rgb_frame);
    if (ret < 0) {
        av_frame_free(&rgb_frame);
        return false;
    }
    
    // Perform color space conversion
    sws_scale(sws_ctx_,
              frame->data, frame->linesize, 0, frame->height,
              rgb_frame->data, rgb_frame->linesize);

    // 打包成连续缓冲，交给写线程（解码线程不再直接做 I/O）
    AVPixelFormat target = to_av_pixel_format(video_out_->preferred_format(output_format_));
    int need = av_image_get_buffer_size(target, dst_w, dst_h, 1);
    if (need <= 0) {
        av_frame_free(&rgb_frame);
        return false;
    }

    std::vector<uint8_t> packed(static_cast<size_t>(need));
    int used = av_image_copy_to_buffer(packed.data(), need,
                                       rgb_frame->data, rgb_frame->linesize,
                                       target, dst_w, dst_h, 1);
    av_frame_free(&rgb_frame);

    if (used <= 0) return false;
    packed.resize(static_cast<size_t>(used));

    // 队列满会自动丢弃最旧帧，保证实时性（延迟最多 ~4 帧）
    out_frames_.push(std::move(packed));
    return true;
}

uint64_t VideoPipeline::get_frames_decoded() const {
    return frames_decoded_.load();
}

uint64_t VideoPipeline::get_frames_dropped() const {
    return frames_dropped_.load();
}

uint64_t VideoPipeline::get_frames_corrupt() const {
    return frames_corrupt_.load();
}
