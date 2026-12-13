#include "v4l2_output.h"

#if defined(__linux__)

#include <cerrno>
#include <cstring>
#include <iostream>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <linux/videodev2.h>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixfmt.h>
}

V4LOutput::V4LOutput() {}

V4LOutput::~V4LOutput() {
    close();
}

uint32_t V4LOutput::to_v4l2_format(VideoPixelFormat format) {
    switch (format) {
        case VideoPixelFormat::BGR24: return V4L2_PIX_FMT_BGR24;
        case VideoPixelFormat::YUYV:  return V4L2_PIX_FMT_YUYV;
        case VideoPixelFormat::NV12:  return V4L2_PIX_FMT_NV12;
        case VideoPixelFormat::RGB24:
        default:                      return V4L2_PIX_FMT_RGB24;
    }
}

std::string V4LOutput::find_output_device() {
    std::string fallback;

    for (int i = 0; i < 64; i++) {
        std::string path = "/dev/video" + std::to_string(i);

        int fd = ::open(path.c_str(), O_RDWR | O_NONBLOCK);
        if (fd < 0) continue;

        struct v4l2_capability cap {};
        bool queried = (ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0);

        bool is_output = queried && (cap.device_caps & V4L2_CAP_VIDEO_OUTPUT);
        if (!is_output && queried && !(cap.device_caps & V4L2_CAP_VIDEO_CAPTURE)) {
            is_output = (cap.capabilities & V4L2_CAP_VIDEO_OUTPUT) != 0;
        }

        std::string driver = queried ? std::string(reinterpret_cast<char*>(cap.driver)) : "";
        bool is_loopback = driver.find("loopback") != std::string::npos;

        ::close(fd);

        if (is_output && is_loopback) {
            return path;  // 优先 v4l2loopback
        }
        if (is_output && fallback.empty()) {
            fallback = path;
        }
    }

    return fallback.empty() ? std::string("/dev/video10") : fallback;
}

bool V4LOutput::open(const std::string& device_path) {
    if (fd_ >= 0) {
        close();
    }

    std::string path = device_path;
    if (path.empty()) {
        path = find_output_device();
    }

    device_path_ = path;

    fd_ = ::open(path.c_str(), O_RDWR | O_NONBLOCK);
    if (fd_ < 0) {
        std::cerr << "[V4L2] Failed to open device: " << path
                  << " (" << strerror(errno) << ")" << std::endl;
        return false;
    }

    struct v4l2_capability cap {};
    if (ioctl(fd_, VIDIOC_QUERYCAP, &cap) < 0) {
        std::cerr << "[V4L2] VIDIOC_QUERYCAP failed" << std::endl;
        ::close(fd_);
        fd_ = -1;
        return false;
    }

    uint32_t caps = cap.device_caps ? cap.device_caps : cap.capabilities;
    if (!(caps & V4L2_CAP_VIDEO_OUTPUT)) {
        std::cerr << "[V4L2] Device is not a video output device" << std::endl;
        ::close(fd_);
        fd_ = -1;
        return false;
    }

    std::cout << "[V4L2] Opened device: " << path
              << " (driver: " << reinterpret_cast<char*>(cap.driver)
              << ", card: " << reinterpret_cast<char*>(cap.card) << ")" << std::endl;

    return true;
}

void V4LOutput::close() {
    unsetup_buffers();

    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;

        std::cout << "[V4L2] Closed device: " << device_path_ << std::endl;
    }
}

bool V4LOutput::configure(int width, int height, VideoPixelFormat format) {
    if (fd_ < 0) {
        std::cerr << "[V4L2] Device not open, cannot configure" << std::endl;
        return false;
    }

    uint32_t fourcc = to_v4l2_format(format);

    if (width_ != width || height_ != height || pixel_format_ != format) {
        unsetup_buffers();
    }

    width_ = width;
    height_ = height;
    pixel_format_ = format;

    struct v4l2_format fmt {};
    fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    fmt.fmt.pix.width = static_cast<__u32>(width);
    fmt.fmt.pix.height = static_cast<__u32>(height);
    fmt.fmt.pix.pixelformat = fourcc;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;

    if (ioctl(fd_, VIDIOC_S_FMT, &fmt) < 0) {
        std::cerr << "[V4L2] VIDIOC_S_FMT failed: " << strerror(errno) << std::endl;
        return false;
    }

    if (fmt.fmt.pix.width != static_cast<__u32>(width) ||
        fmt.fmt.pix.height != static_cast<__u32>(height)) {
        std::cout << "[V4L2] Format adjusted: requested " << width << "x" << height
                  << ", got " << fmt.fmt.pix.width << "x" << fmt.fmt.pix.height << std::endl;
        width_ = static_cast<int>(fmt.fmt.pix.width);
        height_ = static_cast<int>(fmt.fmt.pix.height);
    }

    if (!setup_buffers()) {
        return false;
    }

    std::cout << "[V4L2] Configured: " << width_ << "x" << height_
              << ", format=" << video_pixel_format_name(pixel_format_)
              << " (fourcc=0x" << std::hex << fourcc << std::dec << ")" << std::endl;

    return true;
}

bool V4LOutput::setup_buffers() {
    struct v4l2_requestbuffers req {};
    req.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    req.memory = V4L2_MEMORY_MMAP;
    req.count = NUM_BUFFERS;

    if (ioctl(fd_, VIDIOC_REQBUFS, &req) < 0) {
        std::cerr << "[V4L2] VIDIOC_REQBUFS failed: " << strerror(errno) << std::endl;
        return false;
    }

    for (int i = 0; i < static_cast<int>(req.count) && i < NUM_BUFFERS; i++) {
        struct v4l2_buffer buf {};
        buf.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = static_cast<__u32>(i);

        if (ioctl(fd_, VIDIOC_QUERYBUF, &buf) < 0) {
            std::cerr << "[V4L2] VIDIOC_QUERYBUF failed for buffer " << i
                      << ": " << strerror(errno) << std::endl;
            return false;
        }

        buffers_[i].start = mmap(nullptr, buf.length,
                                 PROT_READ | PROT_WRITE,
                                 MAP_SHARED, fd_, buf.m.offset);

        if (buffers_[i].start == MAP_FAILED) {
            std::cerr << "[V4L2] mmap failed for buffer " << i
                      << ": " << strerror(errno) << std::endl;
            return false;
        }

        buffers_[i].length = buf.length;
    }

    current_buffer_ = 0;

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    if (ioctl(fd_, VIDIOC_STREAMON, &type) < 0) {
        std::cerr << "[V4L2] VIDIOC_STREAMON failed: " << strerror(errno) << std::endl;
        return false;
    }

    return true;
}

void V4LOutput::unsetup_buffers() {
    if (fd_ < 0) return;

    try {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        ioctl(fd_, VIDIOC_STREAMOFF, &type);

        for (int i = 0; i < NUM_BUFFERS; i++) {
            if (buffers_[i].start && buffers_[i].start != MAP_FAILED) {
                munmap(buffers_[i].start, buffers_[i].length);
                buffers_[i].start = nullptr;
                buffers_[i].length = 0;
            }
        }

        struct v4l2_requestbuffers req {};
        req.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        req.memory = V4L2_MEMORY_MMAP;
        req.count = 0;
        ioctl(fd_, VIDIOC_REQBUFS, &req);
    } catch (...) {}
}

bool V4LOutput::write_frame(AVFrame* frame) {
    if (!frame || fd_ < 0) return false;

    int w = width_ > 0 ? width_ : frame->width;
    int h = height_ > 0 ? height_ : frame->height;

    int need = av_image_get_buffer_size(to_av_pixel_format(pixel_format_), w, h, 1);
    if (need <= 0) return false;

    if (scratch_.size() < static_cast<size_t>(need)) {
        scratch_.resize(static_cast<size_t>(need));
    }

    int used = av_image_copy_to_buffer(scratch_.data(), static_cast<int>(scratch_.size()),
                                       frame->data, frame->linesize,
                                       to_av_pixel_format(pixel_format_), w, h, 1);
    if (used <= 0) return false;

    return write_raw_frame(scratch_.data(), static_cast<size_t>(used));
}

bool V4LOutput::write_raw_frame(const uint8_t* data, size_t size) {
    if (!data || size == 0 || fd_ < 0) return false;

    // 标准 V4L2 输出流程：DQBUF -> 填充 -> QBUF
    // 不做 DQBUF 的话缓冲会堆积，QBUF 最终失败
    struct v4l2_buffer buf {};
    buf.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    buf.memory = V4L2_MEMORY_MMAP;

    if (ioctl(fd_, VIDIOC_DQBUF, &buf) < 0) {
        if (errno != EAGAIN && errno != EIO) {
            std::cerr << "[V4L2] VIDIOC_DQBUF failed: " << strerror(errno) << std::endl;
        }
        return false;
    }

    if (static_cast<size_t>(buf.length) < size) {
        std::cerr << "[V4L2] Buffer too small: " << buf.length << " < " << size << std::endl;
        return false;
    }

    memcpy(buffers_[buf.index].start, data, size);

    buf.bytesused = static_cast<__u32>(size);
    buf.field = V4L2_FIELD_NONE;
    buf.timestamp.tv_sec = 0;
    buf.timestamp.tv_usec = 0;

    if (ioctl(fd_, VIDIOC_QBUF, &buf) < 0) {
        std::cerr << "[V4L2] VIDIOC_QBUF failed: " << strerror(errno) << std::endl;
        return false;
    }

    frames_written_.fetch_add(1);
    return true;
}

bool V4LOutput::queue_buffer(int index) {
    if (index < 0 || index >= NUM_BUFFERS) return false;

    struct v4l2_buffer buf {};
    buf.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    buf.memory = V4L2_MEMORY_MMAP;
    buf.index = static_cast<__u32>(index);
    buf.bytesused = static_cast<__u32>(buffers_[index].length);
    buf.field = V4L2_FIELD_NONE;
    buf.timestamp.tv_sec = 0;
    buf.timestamp.tv_usec = 0;

    if (ioctl(fd_, VIDIOC_QBUF, &buf) < 0) {
        std::cerr << "[V4L2] VIDIOC_QBUF failed: " << strerror(errno) << std::endl;
        return false;
    }

    return true;
}

#endif // __linux__
