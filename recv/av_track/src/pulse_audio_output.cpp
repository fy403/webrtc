#include "pulse_audio_output.h"

#if defined(HAVE_PULSEAUDIO)

#include <iostream>

#include <pulse/error.h>
#include <pulse/simple.h>

PulseAudioOutput::PulseAudioOutput() {}

PulseAudioOutput::~PulseAudioOutput() {
    close();
}

bool PulseAudioOutput::open(const std::string& sink_name, int sample_rate, int channels) {
    if (pa_handle_) {
        close();
    }

    sink_name_ = sink_name;
    sample_rate_ = sample_rate > 0 ? sample_rate : 48000;
    channels_ = channels > 0 ? channels : 2;

    pa_sample_spec ss {};
    ss.format = PA_SAMPLE_S16LE;  // 16bit 有符号小端
    ss.rate = static_cast<uint32_t>(sample_rate_);
    ss.channels = static_cast<uint8_t>(channels_);

    if (!pa_sample_spec_valid(&ss)) {
        std::cerr << "[PulseAudio] Invalid sample specification" << std::endl;
        return false;
    }

    pa_channel_map cmap {};
    if (channels_ == 1) {
        pa_channel_map_init_mono(&cmap);
    } else if (channels_ == 2) {
        pa_channel_map_init_stereo(&cmap);
    } else {
        pa_channel_map_init_auto(&cmap, static_cast<uint32_t>(channels_), PA_CHANNEL_MAP_DEFAULT);
    }

    int error = 0;

    // 优先使用指定 sink，失败则回退到默认设备
    if (!sink_name_.empty()) {
        pa_handle_ = pa_simple_new(nullptr, "WebRTC Receiver",
                                   PA_STREAM_PLAYBACK, sink_name_.c_str(),
                                   "WebRTC Audio Stream",
                                   &ss, &cmap, nullptr, &error);
        if (!pa_handle_) {
            std::cout << "[PulseAudio] Sink '" << sink_name_
                      << "' not available (" << pa_strerror(error)
                      << "), trying default device..." << std::endl;
        }
    }

    if (!pa_handle_) {
        pa_handle_ = pa_simple_new(nullptr, "WebRTC Receiver",
                                   PA_STREAM_PLAYBACK, nullptr,
                                   "WebRTC Audio Stream",
                                   &ss, &cmap, nullptr, &error);
    }

    if (!pa_handle_) {
        std::cerr << "[PulseAudio] Failed to connect: " << pa_strerror(error) << std::endl;
        return false;
    }

    bytes_written_.store(0);

    std::cout << "[PulseAudio] Connected: "
              << (sink_name_.empty() ? std::string("<default>") : sink_name_)
              << ", " << sample_rate_ << "Hz, " << channels_ << "ch" << std::endl;

    return true;
}

void PulseAudioOutput::close() {
    if (pa_handle_) {
        drain();
        pa_simple_free(pa_handle_);
        pa_handle_ = nullptr;

        std::cout << "[PulseAudio] Disconnected from: "
                  << (sink_name_.empty() ? std::string("<default>") : sink_name_) << std::endl;
    }
}

bool PulseAudioOutput::write(const void* data, size_t bytes) {
    if (!pa_handle_ || !data || bytes == 0) return false;

    int error = 0;
    if (pa_simple_write(pa_handle_, data, bytes, &error) < 0) {
        std::cerr << "[PulseAudio] Write failed: " << pa_strerror(error) << std::endl;
        return false;
    }

    bytes_written_.fetch_add(bytes);
    return true;
}

bool PulseAudioOutput::drain() {
    if (!pa_handle_) return false;

    int error = 0;
    if (pa_simple_drain(pa_handle_, &error) < 0) {
        std::cerr << "[PulseAudio] Drain failed: " << pa_strerror(error) << std::endl;
        return false;
    }

    return true;
}

#endif // HAVE_PULSEAUDIO
