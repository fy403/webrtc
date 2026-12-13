#ifndef WINMM_AUDIO_OUTPUT_H
#define WINMM_AUDIO_OUTPUT_H

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "audio_output.h"

// Windows 音频后端：WinMM waveOut（系统默认输出设备）
class WinMMAudioOutput : public AudioOutput {
public:
    WinMMAudioOutput();
    ~WinMMAudioOutput() override;

    bool open(const std::string& sink, int sample_rate, int channels) override;
    void close() override;
    bool is_open() const override { return wave_out_ != nullptr; }

    bool write(const void* data, size_t bytes) override;
    bool drain() override;

    int get_sample_rate() const override { return sample_rate_; }
    int get_channels() const override { return channels_; }
    uint64_t get_bytes_written() const override { return bytes_written_.load(); }

    const char* backend_name() const override { return "winmm"; }

    // 由 waveOut 回调调用（内部使用）
    void on_buffer_done(void* wave_hdr);

private:
    void* wave_out_{nullptr};          // HWAVEOUT
    std::vector<void*> headers_;                        // WAVEHDR*
    std::vector<std::vector<uint8_t>> chunk_data_;      // 每块的实际 PCM 内存
    std::vector<std::unique_ptr<std::atomic<bool>>> busy_;  // 每块是否在播放中
    size_t buffer_bytes_{0};
    size_t next_free_{0};

    std::string sink_;
    int sample_rate_{48000};
    int channels_{2};
    std::atomic<uint64_t> bytes_written_{0};
    std::atomic<uint64_t> bytes_dropped_{0};
};

#endif // WINMM_AUDIO_OUTPUT_H
