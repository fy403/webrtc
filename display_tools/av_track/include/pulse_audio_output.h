#ifndef PULSE_AUDIO_OUTPUT_H
#define PULSE_AUDIO_OUTPUT_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#include "audio_output.h"

// Opaque PulseAudio simple handle
typedef struct pa_simple pa_simple;

// Linux 音频后端：PulseAudio / PipeWire（通过 libpulse 兼容层）
class PulseAudioOutput : public AudioOutput {
public:
    PulseAudioOutput();
    ~PulseAudioOutput() override;

    // sink 为空时使用默认输出设备
    bool open(const std::string& sink_name, int sample_rate, int channels) override;

    void close() override;
    bool is_open() const override { return pa_handle_ != nullptr; }

    // 写 PCM 数据（16bit 有符号，交错）
    bool write(const void* data, size_t bytes) override;

    bool drain() override;

    int get_sample_rate() const override { return sample_rate_; }
    int get_channels() const override { return channels_; }
    uint64_t get_bytes_written() const override { return bytes_written_.load(); }

    const char* backend_name() const override { return "pulseaudio"; }

private:
    std::string sink_name_;
    pa_simple* pa_handle_{nullptr};

    int sample_rate_{48000};
    int channels_{2};

    std::atomic<uint64_t> bytes_written_{0};
};

#endif // PULSE_AUDIO_OUTPUT_H
