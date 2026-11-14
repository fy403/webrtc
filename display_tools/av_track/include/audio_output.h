#ifndef AUDIO_OUTPUT_H
#define AUDIO_OUTPUT_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

// 音频输出统一接口（PCM S16LE，交错存放）
class AudioOutput {
public:
    virtual ~AudioOutput() = default;

    // sink 为空表示使用平台默认输出设备
    virtual bool open(const std::string& sink, int sample_rate, int channels) = 0;

    virtual void close() = 0;
    virtual bool is_open() const = 0;

    // 写 PCM 数据（16bit 有符号，交错）
    virtual bool write(const void* data, size_t bytes) = 0;

    // 等待缓冲播完
    virtual bool drain() = 0;

    virtual int get_sample_rate() const = 0;
    virtual int get_channels() const = 0;
    virtual uint64_t get_bytes_written() const = 0;

    // 后端名（日志用）：pulseaudio / coreaudio / winmm / null
    virtual const char* backend_name() const = 0;
};

// 工厂：按平台自动选择后端，失败时回退到 Null（保证主流程仍可运行）
class AudioOutputFactory {
public:
    static std::unique_ptr<AudioOutput> create(const std::string& sink,
                                               int sample_rate = 48000,
                                               int channels = 2);

    // 平台默认 sink（见 platform::default_audio_sink）
    static std::string default_sink();
};

#endif // AUDIO_OUTPUT_H
