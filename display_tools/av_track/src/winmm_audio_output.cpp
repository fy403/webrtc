#include "winmm_audio_output.h"

#if defined(_WIN32)

#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

#include <mmsystem.h>
#include <windows.h>

namespace {

constexpr int kBufferMs = 40;
constexpr int kBufferCount = 8;

void CALLBACK waveOutProc(HWAVEOUT, UINT msg, DWORD_PTR instance,
                          DWORD_PTR param1, DWORD_PTR) {
    if (msg != WOM_DONE) return;
    auto* self = reinterpret_cast<WinMMAudioOutput*>(instance);
    if (self) {
        self->on_buffer_done(reinterpret_cast<void*>(param1));
    }
}

}  // namespace

WinMMAudioOutput::WinMMAudioOutput() = default;

WinMMAudioOutput::~WinMMAudioOutput() {
    close();
}

bool WinMMAudioOutput::open(const std::string& sink, int sample_rate, int channels) {
    close();

    sink_ = sink;
    sample_rate_ = sample_rate > 0 ? sample_rate : 48000;
    channels_ = channels > 0 ? channels : 2;

    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = static_cast<WORD>(channels_);
    wfx.nSamplesPerSec = static_cast<DWORD>(sample_rate_);
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = static_cast<WORD>(channels_ * 2);
    wfx.nAvgBytesPerSec = static_cast<DWORD>(sample_rate_ * channels_ * 2);
    wfx.cbSize = 0;

    HWAVEOUT hwo = nullptr;
    MMRESULT res = waveOutOpen(&hwo, WAVE_MAPPER, &wfx,
                               reinterpret_cast<DWORD_PTR>(waveOutProc),
                               reinterpret_cast<DWORD_PTR>(this),
                               CALLBACK_FUNCTION);
    if (res != MMSYSERR_NOERROR || !hwo) {
        std::cerr << "[WinMM] waveOutOpen 失败: " << res << std::endl;
        return false;
    }
    wave_out_ = hwo;

    size_t frame_bytes = sizeof(int16_t) * static_cast<size_t>(channels_);
    buffer_bytes_ = (static_cast<size_t>(sample_rate_) * kBufferMs / 1000) * frame_bytes;

    for (int i = 0; i < kBufferCount; i++) {
        auto* hdr = new WAVEHDR{};
        std::vector<uint8_t> chunk(buffer_bytes_, 0);
        hdr->lpData = reinterpret_cast<LPSTR>(chunk.data());
        hdr->dwBufferLength = static_cast<DWORD>(buffer_bytes_);
        hdr->dwFlags = 0;

        if (waveOutPrepareHeader(hwo, hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            std::cerr << "[WinMM] waveOutPrepareHeader 失败" << std::endl;
            delete hdr;
            close();
            return false;
        }

        headers_.push_back(hdr);
        chunk_data_.push_back(std::move(chunk));
        busy_.push_back(std::make_unique<std::atomic<bool>>(false));
    }

    std::cout << "[WinMM] 已启动: " << sample_rate_ << "Hz, " << channels_
              << "ch" << (sink_.empty() ? " (默认输出设备)" : (" sink=" + sink_)) << std::endl;
    return true;
}

void WinMMAudioOutput::close() {
    HWAVEOUT hwo = static_cast<HWAVEOUT>(wave_out_);
    if (!hwo) return;

    waveOutReset(hwo);

    for (void* raw : headers_) {
        auto* hdr = static_cast<WAVEHDR*>(raw);
        waveOutUnprepareHeader(hwo, hdr, sizeof(WAVEHDR));
        delete hdr;
    }
    headers_.clear();
    chunk_data_.clear();
    busy_.clear();

    waveOutClose(hwo);
    wave_out_ = nullptr;

    std::cout << "[WinMM] 已停止" << std::endl;
}

void WinMMAudioOutput::on_buffer_done(void* wave_hdr) {
    for (size_t i = 0; i < headers_.size(); i++) {
        if (headers_[i] == wave_hdr) {
            busy_[i]->store(false);
            return;
        }
    }
}

bool WinMMAudioOutput::write(const void* data, size_t bytes) {
    HWAVEOUT hwo = static_cast<HWAVEOUT>(wave_out_);
    if (!hwo || !data || bytes == 0) return false;

    // 找一个空闲缓冲；全部忙则丢弃该段（避免阻塞解码线程）
    size_t index = headers_.size();
    for (size_t k = 0; k < headers_.size(); k++) {
        size_t i = (next_free_ + k) % headers_.size();
        if (!busy_[i]->load()) {
            index = i;
            break;
        }
    }
    if (index == headers_.size()) {
        bytes_dropped_.fetch_add(bytes);
        return false;
    }
    next_free_ = (index + 1) % headers_.size();

    size_t n = bytes < buffer_bytes_ ? bytes : buffer_bytes_;
    std::memcpy(chunk_data_[index].data(), data, n);

    auto* hdr = static_cast<WAVEHDR*>(headers_[index]);
    hdr->lpData = reinterpret_cast<LPSTR>(chunk_data_[index].data());
    hdr->dwBufferLength = static_cast<DWORD>(n);

    busy_[index]->store(true);
    if (waveOutWrite(hwo, hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
        busy_[index]->store(false);
        bytes_dropped_.fetch_add(bytes);
        return false;
    }

    bytes_written_.fetch_add(n);
    return true;
}

bool WinMMAudioOutput::drain() {
    for (int i = 0; i < 200; i++) {
        bool busy = false;
        for (auto& flag : busy_) {
            if (flag->load()) { busy = true; break; }
        }
        if (!busy) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

#else  // 非 Windows 平台不启用本实现（CMake 也不会把该文件加入工程）

WinMMAudioOutput::WinMMAudioOutput() = default;
WinMMAudioOutput::~WinMMAudioOutput() = default;
bool WinMMAudioOutput::open(const std::string&, int, int) { return false; }
void WinMMAudioOutput::close() {}
bool WinMMAudioOutput::write(const void*, size_t) { return false; }
bool WinMMAudioOutput::drain() { return false; }
void WinMMAudioOutput::on_buffer_done(void*) {}

#endif // _WIN32
