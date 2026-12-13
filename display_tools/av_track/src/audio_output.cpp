#include "audio_output.h"

#include <atomic>
#include <cctype>
#include <iostream>
#include <string>

#include "platform.h"

#if defined(__APPLE__)
#include "core_audio_output.h"
#elif defined(_WIN32)
#include "winmm_audio_output.h"
#elif defined(__linux__)
#if defined(HAVE_PULSEAUDIO)
#include "pulse_audio_output.h"
#endif
#endif

namespace {

// 兜底后端：丢弃 PCM，仅统计（保证无音频设备的环境也能跑通主流程）
class NullAudioOutput : public AudioOutput {
public:
    bool open(const std::string& sink, int sample_rate, int channels) override {
        sink_ = sink.empty() ? "null" : sink;
        sample_rate_ = sample_rate;
        channels_ = channels;
        return true;
    }
    void close() override {}
    bool is_open() const override { return true; }
    bool write(const void*, size_t bytes) override {
        bytes_written_.fetch_add(bytes);
        return true;
    }
    bool drain() override { return true; }
    int get_sample_rate() const override { return sample_rate_; }
    int get_channels() const override { return channels_; }
    uint64_t get_bytes_written() const override { return bytes_written_.load(); }
    const char* backend_name() const override { return "null"; }

private:
    std::string sink_{"null"};
    int sample_rate_{48000};
    int channels_{2};
    std::atomic<uint64_t> bytes_written_{0};
};

bool is_disabled(const std::string& sink) {
    std::string lower;
    for (char c : sink) {
        lower.push_back(static_cast<char>(::tolower(static_cast<unsigned char>(c))));
    }
    return lower == "null" || lower == "none" || lower == "off" || lower == "disable";
}

}  // namespace

std::string AudioOutputFactory::default_sink() {
    return default_audio_sink();
}

std::unique_ptr<AudioOutput> AudioOutputFactory::create(const std::string& sink,
                                                        int sample_rate,
                                                        int channels) {
    if (is_disabled(sink)) {
        std::cout << "[AudioOutput] 音频输出已禁用(null 后端)" << std::endl;
        auto out = std::make_unique<NullAudioOutput>();
        out->open("null", sample_rate, channels);
        return out;
    }

#if defined(__APPLE__)
    auto core = std::make_unique<CoreAudioOutput>();
    if (core->open(sink, sample_rate, channels)) {
        return core;
    }
    std::cerr << "[AudioOutput] CoreAudio 初始化失败，音频将被丢弃" << std::endl;

#elif defined(_WIN32)
    auto winmm = std::make_unique<WinMMAudioOutput>();
    if (winmm->open(sink, sample_rate, channels)) {
        return winmm;
    }
    std::cerr << "[AudioOutput] WinMM 初始化失败，音频将被丢弃" << std::endl;

#elif defined(__linux__)
#if defined(HAVE_PULSEAUDIO)
    auto pulse = std::make_unique<PulseAudioOutput>();
    if (pulse->open(sink, sample_rate, channels)) {
        return pulse;
    }
    std::cerr << "[AudioOutput] PulseAudio 不可用，音频将被丢弃" << std::endl;
#else
    std::cerr << "[AudioOutput] 未编译 PulseAudio 支持(libpulse 缺失)，音频将被丢弃" << std::endl;
#endif
#endif

    auto null_out = std::make_unique<NullAudioOutput>();
    null_out->open(sink, sample_rate, channels);
    return null_out;
}
