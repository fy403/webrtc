#ifndef CORE_AUDIO_OUTPUT_H
#define CORE_AUDIO_OUTPUT_H

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include "audio_output.h"

// macOS 音频后端：CoreAudio / AudioQueue（系统默认输出设备）
class CoreAudioOutput : public AudioOutput {
public:
    CoreAudioOutput();
    ~CoreAudioOutput() override;

    bool open(const std::string& sink, int sample_rate, int channels) override;
    void close() override;
    bool is_open() const override { return queue_ != nullptr; }

    bool write(const void* data, size_t bytes) override;
    bool drain() override;

    int get_sample_rate() const override { return sample_rate_; }
    int get_channels() const override { return channels_; }
    uint64_t get_bytes_written() const override { return bytes_written_.load(); }

    const char* backend_name() const override { return "coreaudio"; }

    // 由 AudioQueue 回调调用（内部使用）
    void fill_buffer(void* aq_buffer);

private:
    void* queue_{nullptr};            // AudioQueueRef
    std::vector<void*> buffers_;      // AudioQueueBufferRef 列表
    size_t buffer_bytes_{0};

    std::mutex mutex_;
    std::vector<uint8_t> ring_;       // 环形缓冲（PCM 待播放）
    size_t ring_capacity_{0};
    size_t ring_read_{0};
    size_t ring_write_{0};
    size_t ring_avail_{0};

    std::string sink_;
    int sample_rate_{48000};
    int channels_{2};
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> bytes_written_{0};
    std::atomic<uint64_t> bytes_dropped_{0};
};

#endif // CORE_AUDIO_OUTPUT_H
