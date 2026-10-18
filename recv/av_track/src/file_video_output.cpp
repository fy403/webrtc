#include "file_video_output.h"

#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <iostream>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixfmt.h>
}

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

// 单帧写入的兜底保护（毫秒）。
// 重要：写必须由独立线程完成"整帧写入" —— 中途断开会把半帧留在管道里，
// 读端后续所有帧边界错位，表现为画面撕裂。由于写线程已与解码线程解耦，
// 这里可以给很长的预算；真正读端消失时 write 会立即返回 EPIPE，不会卡住。
constexpr int kWriteTimeoutMs = 10000;
// 单次 poll 等待可写的时长（毫秒）
constexpr int kPollSliceMs = 100;

// y4m 头里声明的帧率（消费端按此节奏播放）
constexpr int kY4mFps = 30;

bool ends_with(const std::string& s, const std::string& suffix) {
    if (suffix.size() > s.size()) return false;
    return s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

uint64_t now_ms() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

#if !defined(_WIN32)
// FIFO 全程保持非阻塞：
//   * 只写一部分会让读取端把上一帧尾部和下一帧头部拼在一起（画面错乱）
//   * 直接阻塞写又会在读取端不消费时把解码线程永久挂住
// 因此由 write_bytes 用 poll + 总时间预算写完整帧，超时则断开重连重新同步。
void make_blocking(int) {}
#endif

}  // namespace

FileVideoOutput::FileVideoOutput(VideoPixelFormat format, uint64_t max_file_bytes)
    : format_(format), max_file_bytes_(max_file_bytes) {
#if !defined(_WIN32)
    // 必须在构造期设置：读取端(ffplay/ffmpeg)退出时，写端会收到 SIGPIPE，
    // 若忽略它进程会被直接杀死（表现为统计突然停止、无优雅退出日志）。
    // 忽略后 write() 返回 EPIPE，由代码走重连逻辑。
    ::signal(SIGPIPE, SIG_IGN);
#endif
}

FileVideoOutput::~FileVideoOutput() {
    close();
}

const char* FileVideoOutput::backend_name() const {
    if (null_mode_) return "null";
    if (stdout_mode_) return "stdout";
    if (pipe_mode_) return "fifo";
    return "file";
}

bool FileVideoOutput::is_pipe_path(const std::string& path) const {
#if defined(_WIN32)
    return path.rfind("\\\\.\\pipe\\", 0) == 0;
#else
    // .y4m 是流式容器，通常配合 FIFO / 管道使用
    return ends_with(path, ".fifo") || ends_with(path, ".pipe") ||
           ends_with(path, ".y4m") || path.rfind("/dev/", 0) == 0;
#endif
}

// .y4m 结尾（或 Windows 命名管道、stdout）默认走 YUV4MPEG2 容器：
// 自带分辨率/帧率头，消费端无需指定 -video_size，数据量也只有 RGB24 的一半
bool FileVideoOutput::is_y4m_path(const std::string& path) const {
    std::string lower;
    lower.reserve(path.size());
    for (char c : path) {
        lower.push_back(static_cast<char>(::tolower(static_cast<unsigned char>(c))));
    }
    return ends_with(lower, ".y4m") || ends_with(lower, ".y4m.pipe");
}

bool FileVideoOutput::write_y4m_header() {
    char header[160];
    int n = std::snprintf(header, sizeof(header),
                          "YUV4MPEG2 W%d H%d F%d:1 Ip A1:1 C420mpeg2\n",
                          width_, height_, kY4mFps);
    if (n <= 0) return false;

    bool ok = write_bytes(reinterpret_cast<const uint8_t*>(header), static_cast<size_t>(n));
    if (ok) {
        y4m_header_written_ = true;
        std::cout << "[VideoFile] Y4M 头已写入: " << width_ << "x" << height_
                  << " @" << kY4mFps << "fps (ffplay -i " << device_ << " 可直接播放)" << std::endl;
    }
    return ok;
}

bool FileVideoOutput::open(const std::string& device) {
    close();

    device_ = device;
    null_mode_ = false;
    stdout_mode_ = false;
    pipe_mode_ = false;
    y4m_mode_ = false;
    y4m_header_written_ = false;

    std::string lower;
    for (char c : device_) lower.push_back(static_cast<char>(::tolower(static_cast<unsigned char>(c))));
    if (lower == "null" || lower == "none" || lower == "off" || lower == "disable") {
        null_mode_ = true;
        opened_ = true;
        std::cout << "[VideoFile] 输出已禁用(null)" << std::endl;
        return true;
    }

    if (device_ == "-" || lower == "stdout") {
        stdout_mode_ = true;
#if defined(_WIN32)
        handle_ = GetStdHandle(STD_OUTPUT_HANDLE);
        opened_ = (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE);
#else
        fd_ = STDOUT_FILENO;
        opened_ = true;
#endif
        std::cout << "[VideoFile] 原始帧将写入标准输出(stdout)" << std::endl;
        return opened_;
    }

    pipe_mode_ = is_pipe_path(device_);
    y4m_mode_ = is_y4m_path(device_);

#if defined(_WIN32)
    DWORD access = GENERIC_WRITE;
    DWORD creation = pipe_mode_ ? OPEN_EXISTING : CREATE_ALWAYS;
    HANDLE h = CreateFileA(device_.c_str(), access, FILE_SHARE_READ, nullptr,
                           creation, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (pipe_mode_) {
            // 命名管道还没有读取端：允许延迟重连
            std::cout << "[VideoFile] 等待读取端连接命名管道: " << device_ << std::endl;
            opened_ = true;
            handle_ = nullptr;
            return true;
        }
        std::cerr << "[VideoFile] 打开失败: " << device_
                  << " (错误码: " << GetLastError() << ")" << std::endl;
        return false;
    }
    handle_ = h;
    opened_ = true;
#else
    if (pipe_mode_) {
        struct stat st{};
        if (::stat(device_.c_str(), &st) != 0) {
            if (::mkfifo(device_.c_str(), 0666) != 0 && errno != EEXIST) {
                std::cerr << "[VideoFile] 创建 FIFO 失败: " << device_
                          << " (" << std::strerror(errno) << ")" << std::endl;
                return false;
            }
        } else if (!S_ISFIFO(st.st_mode) && !S_ISCHR(st.st_mode)) {
            // 路径上残留了普通文件：若沿用会把磁盘写满，这里替换为 FIFO
            std::cerr << "[VideoFile] 路径已存在普通文件，重建为 FIFO: " << device_ << std::endl;
            ::unlink(device_.c_str());
            if (::mkfifo(device_.c_str(), 0666) != 0) {
                std::cerr << "[VideoFile] 创建 FIFO 失败: " << std::strerror(errno) << std::endl;
                return false;
            }
        }
    }

    int flags = O_WRONLY | (pipe_mode_ ? O_NONBLOCK : (O_CREAT | O_TRUNC));
    fd_ = ::open(device_.c_str(), flags, 0644);

    if (fd_ < 0) {
        if (pipe_mode_ && (errno == ENXIO || errno == ENOENT)) {
            // FIFO 尚无读取端，后续写入时自动重试
            std::cout << "[VideoFile] 等待读取端连接 FIFO: " << device_ << std::endl;
            opened_ = true;
            return true;
        }
        std::cerr << "[VideoFile] 打开失败: " << device_
                  << " (" << std::strerror(errno) << ")" << std::endl;
        return false;
    }

    if (pipe_mode_) {
        ::signal(SIGPIPE, SIG_IGN);  // 保险：多次重连后仍然保持忽略
    }
    opened_ = true;
#endif

    std::cout << "[VideoFile] 已打开: " << device_
              << (pipe_mode_ ? " (FIFO/管道)" : " (文件)") << std::endl;
    return true;
}

void FileVideoOutput::release_handle() {
#if defined(_WIN32)
    if (handle_ && handle_ != INVALID_HANDLE_VALUE && !stdout_mode_) {
        CloseHandle(handle_);
    }
    handle_ = nullptr;
#else
    if (fd_ >= 0 && !stdout_mode_) {
        ::close(fd_);
    }
    fd_ = -1;
#endif
}

void FileVideoOutput::close() {
    release_handle();
    opened_ = false;
    null_mode_ = false;
    stdout_mode_ = false;
}

bool FileVideoOutput::configure(int width, int height, VideoPixelFormat format) {
    width_ = width;
    height_ = height;
    format_ = format;

    if (format == VideoPixelFormat::Y4M) {
        y4m_mode_ = true;  // 也可由 config: video_format = Y4M 触发
    }
    y4m_header_written_ = false;  // 分辨率/格式变化后需要重写头

    int need = av_image_get_buffer_size(to_av_pixel_format(format_), width_, height_, 1);
    if (need > 0) {
        scratch_.resize(static_cast<size_t>(need));
    }

    std::cout << "[VideoFile] 配置: " << width_ << "x" << height_
              << ", " << video_pixel_format_name(format_) << std::endl;
    return true;
}

bool FileVideoOutput::ensure_open() {
    if (null_mode_) return true;

#if defined(_WIN32)
    if (handle_ && handle_ != INVALID_HANDLE_VALUE) return true;
    if (stdout_mode_) {
        handle_ = GetStdHandle(STD_OUTPUT_HANDLE);
        return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
    }
#else
    if (fd_ >= 0) return true;
    if (stdout_mode_) {
        fd_ = STDOUT_FILENO;
        return true;
    }
#endif

    // 限制重连频率（每秒最多一次），避免刷屏
    uint64_t now = now_ms();
    if (now - open_retry_ts_ < 1000) return false;
    open_retry_ts_ = now;

#if defined(_WIN32)
    HANDLE h = CreateFileA(device_.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    handle_ = h;
    std::cout << "[VideoFile] 读取端已连接: " << device_ << std::endl;
    return true;
#else
    fd_ = ::open(device_.c_str(), O_WRONLY | O_NONBLOCK);
    if (fd_ < 0) return false;

    // 新读取端是"后连上"的（如之后才启动的 ffplay），它没看到之前的 Y4M 头，
    // 会从流中间开始读导致解析失败(Header too large) -> 这里重新写一次头。
    y4m_header_written_ = false;

    std::cout << "[VideoFile] 读取端已连接: " << device_ << std::endl;
    return true;
#endif
}

bool FileVideoOutput::write_bytes(const uint8_t* data, size_t size) {
    if (!data || size == 0) return false;

    // 普通文件目标：达到上限后停止写入，避免长时间运行把磁盘写满
    if (max_file_bytes_ > 0 && bytes_to_file_ >= max_file_bytes_) {
        if (!limit_warned_) {
            std::cerr << "[VideoFile] 已达文件大小上限("
                      << max_file_bytes_ / (1024 * 1024)
                      << " MB)，停止写入（实时场景请使用 FIFO 目标）" << std::endl;
            limit_warned_ = true;
        }
        return false;
    }

#if defined(_WIN32)
    if (!handle_ || handle_ == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    if (!WriteFile(handle_, data, static_cast<DWORD>(size), &written, nullptr)) {
        if (pipe_mode_) {
            release_handle();  // 读取端断开，稍后重连
        }
        return false;
    }
    bytes_to_file_ += written;
    return written == static_cast<DWORD>(size);
#else
    if (fd_ < 0) return false;

    // 整帧写入：非阻塞 fd + poll 等待可写，在时间预算内循环写完整帧。
    // 预算耗尽说明读取端不消费 -> 断开重连（下次重写 y4m 头）重新同步，
    // 既不永久阻塞解码线程，也不会留下半帧造成错位。
    size_t total = 0;
    uint64_t deadline = now_ms() + kWriteTimeoutMs;

    while (total < size) {
        uint64_t now = now_ms();
        if (now >= deadline) {
            std::cerr << "[VideoFile] 读取端长时间无响应，断开重连" << std::endl;
            release_handle();
            return false;
        }

        int wait_ms = static_cast<int>(deadline - now);
        if (wait_ms > kPollSliceMs) wait_ms = kPollSliceMs;

        struct pollfd pfd {};
        pfd.fd = fd_;
        pfd.events = POLLOUT;

        int ready = ::poll(&pfd, 1, wait_ms);
        if (ready == 0) continue;          // 继续等到预算耗尽
        if (ready < 0) {
            if (errno == EINTR) continue;
            return false;
        }

        // 读取端关闭/消失时立即释放，不必耗光预算
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            release_handle();
            return false;
        }

        ssize_t n = ::write(fd_, data + total, size - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;  // 再等一次
            if (errno == EPIPE) {
                release_handle();  // 读取端断开，稍后重连
                return false;
            }
            std::cerr << "[VideoFile] 写入失败: " << std::strerror(errno) << std::endl;
            return false;
        }
        total += static_cast<size_t>(n);
    }
    bytes_to_file_ += total;
    return true;
#endif
}

bool FileVideoOutput::write_raw_frame(const uint8_t* data, size_t size) {
    if (null_mode_) {
        frames_written_.fetch_add(1);
        return true;
    }

    if (!opened_) return false;

    if (!ensure_open()) {
        frames_dropped_.fetch_add(1);
        if (now_ms() - open_retry_ts_ >= 1000) {
            std::cout << "[VideoFile] 尚无读取端，帧被丢弃（累计 "
                      << frames_dropped_.load() << "）" << std::endl;
        }
        return false;
    }

    // y4m：首帧前写文件头（含分辨率），每帧前写 "FRAME\n"
    if (y4m_mode_ && !y4m_header_written_) {
        if (!write_y4m_header()) {
            frames_dropped_.fetch_add(1);
            return false;
        }
    }

    const uint8_t* payload = data;
    size_t payload_size = size;
    if (y4m_mode_) {
        static const char kFrameTag[] = "FRAME\n";
        y4m_buffer_.assign(kFrameTag, kFrameTag + 6);
        y4m_buffer_.insert(y4m_buffer_.end(), data, data + size);
        payload = y4m_buffer_.data();
        payload_size = y4m_buffer_.size();
    }

    if (!write_bytes(payload, payload_size)) {
        frames_dropped_.fetch_add(1);
        return false;
    }

    frames_written_.fetch_add(1);
    return true;
}

bool FileVideoOutput::write_frame(AVFrame* frame) {
    if (!frame) return false;
    if (null_mode_) {
        frames_written_.fetch_add(1);
        return true;
    }

    AVPixelFormat avfmt = to_av_pixel_format(format_);
    int w = width_ > 0 ? width_ : frame->width;
    int h = height_ > 0 ? height_ : frame->height;

    int need = av_image_get_buffer_size(avfmt, w, h, 1);
    if (need <= 0) return false;
    if (scratch_.size() < static_cast<size_t>(need)) {
        scratch_.resize(static_cast<size_t>(need));
    }

    int used = av_image_copy_to_buffer(scratch_.data(), static_cast<int>(scratch_.size()),
                                       frame->data, frame->linesize, avfmt, w, h, 1);
    if (used <= 0) return false;

    return write_raw_frame(scratch_.data(), static_cast<size_t>(used));
}

std::string FileVideoOutput::consumer_hint() const {
    if (null_mode_) return std::string("(无输出)");

    std::string fmt = video_pixel_format_name(format_);
    std::string lower;
    for (char c : fmt) lower.push_back(static_cast<char>(::tolower(static_cast<unsigned char>(c))));

    std::string target = stdout_mode_ ? "-" : device_;
    return "ffplay -f rawvideo -pixel_format " + lower +
           " -video_size " + std::to_string(width_) + "x" + std::to_string(height_) +
           " -i " + target;
}
