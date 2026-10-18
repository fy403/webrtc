#include "core_audio_output.h"

#if defined(__APPLE__)

#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

#include <AudioToolbox/AudioQueue.h>

namespace {

// 单个 AudioQueue 缓冲的时长（毫秒）
constexpr int kBufferMs = 40;
constexpr int kBufferCount = 3;

}  // namespace

CoreAudioOutput::CoreAudioOutput() = default;

CoreAudioOutput::~CoreAudioOutput() {
    close();
}

bool CoreAudioOutput::open(const std::string& sink, int sample_rate, int channels) {
    close();

    sink_ = sink;
    sample_rate_ = sample_rate > 0 ? sample_rate : 48000;
    channels_ = channels > 0 ? channels : 2;

    AudioStreamBasicDescription fmt{};
    fmt.mSampleRate = static_cast<Float64>(sample_rate_);
    fmt.mFormatID = kAudioFormatLinearPCM;
    fmt.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    fmt.mChannelsPerFrame = static_cast<UInt32>(channels_);
    fmt.mBitsPerChannel = 16;
    fmt.mFramesPerPacket = 1;
    fmt.mBytesPerFrame = sizeof(int16_t) * static_cast<UInt32>(channels_);
    fmt.mBytesPerPacket = fmt.mBytesPerFrame;

    AudioQueueRef queue = nullptr;
    OSStatus status = AudioQueueNewOutput(&fmt,
                                          [](void* user, AudioQueueRef, AudioQueueBufferRef buf) {
                                              auto* self = static_cast<CoreAudioOutput*>(user);
                                              self->fill_buffer(buf);
                                          },
                                          this, nullptr, nullptr, 0, &queue);
    if (status != noErr || !queue) {
        std::cerr << "[CoreAudio] AudioQueueNewOutput 失败: " << status << std::endl;
        return false;
    }
    queue_ = queue;

    // 缓冲大小按 40ms 计算，取整到帧边界
    size_t frame_bytes = sizeof(int16_t) * static_cast<size_t>(channels_);
    buffer_bytes_ = (static_cast<size_t>(sample_rate_) * kBufferMs / 1000) * frame_bytes;

    // 环形缓冲：约 300ms，超出部分丢弃以控制延迟
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ring_capacity_ = buffer_bytes_ * 8;
        ring_.assign(ring_capacity_, 0);
        ring_read_ = 0;
        ring_write_ = 0;
        ring_avail_ = 0;
    }

    running_.store(true);

    for (int i = 0; i < kBufferCount; i++) {
        AudioQueueBufferRef buf = nullptr;
        if (AudioQueueAllocateBuffer(queue, static_cast<UInt32>(buffer_bytes_), &buf) != noErr || !buf) {
            std::cerr << "[CoreAudio] AudioQueueAllocateBuffer 失败" << std::endl;
            close();
            return false;
        }
        fill_buffer(buf);
        buffers_.push_back(buf);
        AudioQueueEnqueueBuffer(queue, buf, 0, nullptr);
    }

    if (AudioQueueStart(queue, nullptr) != noErr) {
        std::cerr << "[CoreAudio] AudioQueueStart 失败" << std::endl;
        close();
        return false;
    }

    std::cout << "[CoreAudio] 已启动: " << sample_rate_ << "Hz, " << channels_
              << "ch" << (sink_.empty() ? " (默认输出设备)" : (" sink=" + sink_)) << std::endl;
    return true;
}

void CoreAudioOutput::close() {
    AudioQueueRef queue = static_cast<AudioQueueRef>(queue_);
    if (!queue) return;

    running_.store(false);
    AudioQueueStop(queue, true);

    // 等待回调停止后再释放缓冲，避免野指针
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    for (void* raw : buffers_) {
        AudioQueueBufferRef buf = static_cast<AudioQueueBufferRef>(raw);
        AudioQueueFreeBuffer(queue, buf);
    }
    buffers_.clear();

    AudioQueueDispose(queue, true);
    queue_ = nullptr;

    std::cout << "[CoreAudio] 已停止" << std::endl;
}

void CoreAudioOutput::fill_buffer(void* aq_buffer) {
    AudioQueueBufferRef buf = static_cast<AudioQueueBufferRef>(aq_buffer);
    if (!buf) return;

    size_t capacity = static_cast<size_t>(buf->mAudioDataBytesCapacity);
    if (capacity == 0) return;

    std::lock_guard<std::mutex> lock(mutex_);

    size_t n = capacity < ring_avail_ ? capacity : ring_avail_;
    uint8_t* dst = static_cast<uint8_t*>(buf->mAudioData);

    for (size_t i = 0; i < n; i++) {
        dst[i] = ring_[ring_read_];
        ring_read_ = (ring_read_ + 1) % ring_capacity_;
    }
    ring_avail_ -= n;

    // 数据不足时补静音，保持输出流畅
    if (n < capacity) {
        std::memset(dst + n, 0, capacity - n);
    }

    buf->mAudioDataByteSize = static_cast<UInt32>(capacity);

    if (running_.load() && queue_) {
        AudioQueueEnqueueBuffer(static_cast<AudioQueueRef>(queue_), buf, 0, nullptr);
    }
}

bool CoreAudioOutput::write(const void* data, size_t bytes) {
    if (!data || bytes == 0) return false;
    if (!queue_) return false;

    const uint8_t* src = static_cast<const uint8_t*>(data);

    std::lock_guard<std::mutex> lock(mutex_);
    if (ring_capacity_ == 0) return false;

    // 环形缓冲已满 -> 丢弃最旧的数据，保证低延迟
    if (bytes > ring_capacity_) {
        size_t skip = bytes - ring_capacity_;
        src += skip;
        bytes = ring_capacity_;
        bytes_dropped_.fetch_add(skip);
    }
    if (ring_avail_ + bytes > ring_capacity_) {
        size_t overflow = ring_avail_ + bytes - ring_capacity_;
        ring_read_ = (ring_read_ + overflow) % ring_capacity_;
        ring_avail_ -= overflow;
        bytes_dropped_.fetch_add(overflow);
    }

    for (size_t i = 0; i < bytes; i++) {
        ring_[ring_write_] = src[i];
        ring_write_ = (ring_write_ + 1) % ring_capacity_;
    }
    ring_avail_ += bytes;
    bytes_written_.fetch_add(bytes);

    return true;
}

bool CoreAudioOutput::drain() {
    if (!queue_) return false;

    // 等待环形缓冲播完（最多 2 秒）
    for (int i = 0; i < 200; i++) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (ring_avail_ == 0) return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

#else  // 非 macOS 平台不编译本文件（CMake 也不会把它加入工程）

#include "core_audio_output.h"

CoreAudioOutput::CoreAudioOutput() = default;
CoreAudioOutput::~CoreAudioOutput() = default;
bool CoreAudioOutput::open(const std::string&, int, int) { return false; }
void CoreAudioOutput::close() {}
bool CoreAudioOutput::write(const void*, size_t) { return false; }
bool CoreAudioOutput::drain() { return false; }
void CoreAudioOutput::fill_buffer(void*) {}

#endif // __APPLE__
