/**
 * WebRTC Virtual Camera Receiver
 * ==============================
 * Receives H.264/H.265+Opus streams via WebRTC P2P and outputs to a
 * platform-selected sink (auto detected at runtime):
 *   - Linux  : v4l2loopback virtual camera (/dev/videoN) + PulseAudio sink
 *   - macOS  : FIFO raw frames + CoreAudio output device
 *   - Windows: named pipe raw frames + WinMM output device
 *
 * Usage:
 *   ./webrtc_receiver --remote-id <device_id> [--signaling-url <url>]
 *
 * Author: Generated for webrtc project
 */

#include <iostream>
#include <cstdlib>
#include <csignal>
#include <atomic>
#include <chrono>
#include <thread>
#include <memory>
#include <random>
#include <string>

#include "config_parser.h"
#include "webrtc_receiver.h"
#include "signaling_client.h"
#include "video_pipeline.h"
#include "audio_pipeline.h"
#include "video_output.h"
#include "audio_output.h"
#include "platform.h"
#include "latency_tracker.h"

// Global flag for graceful shutdown
std::atomic<bool> g_running{true};
std::atomic<int> g_signal_count{0};

// Signal handler for Ctrl+C (double press = force exit)
void signal_handler(int signal) {
    int count = ++g_signal_count;
    if (count >= 2) {
        std::cout << "\n[Main] Second signal received — force exit!" << std::endl;
        _Exit(0);  // Force exit immediately without cleanup (no atexit handlers)
    }
    std::cout << "\n[Main] Received signal " << signal 
              << ", shutting down (press Ctrl+C again to force)..." << std::endl;
    g_running.store(false);
}

// Print usage/help information
void print_usage(const char* program_name) {
    std::cout << "Usage: " << program_name << " [OPTIONS]" << std::endl;
    std::cout << std::endl;
    std::cout << "Platform: " << platform_name() << std::endl;
    std::cout << "  video: " << video_backend_hint() << std::endl;
    std::cout << "  audio: " << audio_backend_hint() << std::endl;
    std::cout << std::endl;
    std::cout << "Options:" << std::endl;
    std::cout << "  -r, --remote-id ID       Remote peer ID (device) to connect to" << std::endl;
    std::cout << "  -s, --signaling-url URL  Signaling server WebSocket URL" << std::endl;
    std::cout << "  -v, --video-device DEV   Video output target "
              << "(default: " << default_video_device() << ")" << std::endl;
    std::cout << "  -a, --audio-sink NAME    Audio output sink "
              << "(default: " << default_audio_sink() << ")" << std::endl;
    std::cout << "  -c, --config FILE        Config file path (default: config.txt)" << std::endl;
    std::cout << "  -h, --help               Show this help message" << std::endl;
    std::cout << std::endl;
    std::cout << "Video device examples:" << std::endl;
    std::cout << "  Linux   : /dev/video10 | auto | null" << std::endl;
    std::cout << "  macOS   : /tmp/webrtc_camera.fifo | - (stdout) | null" << std::endl;
    std::cout << "  Windows : \\\\.\\pipe\\webrtc_camera | frames.raw | null" << std::endl;
    std::cout << std::endl;
    std::cout << "Examples:" << std::endl;
    std::cout << "  " << program_name << " --remote-id ABC123" << std::endl;
    std::cout << "  " << program_name << " -r DEVICE_ID -s ws://localhost:8000" << std::endl;
    std::cout << std::endl;
    std::cout << "Config file format: see config.txt for details" << std::endl;
}

// 按当前平台选择视频输出目标（支持 config 中的 *_linux / *_macos / *_windows 覆盖）
std::string resolve_video_device(const Config& config) {
    std::string device = config.video_device;

    switch (current_platform()) {
        case PlatformKind::Linux:
            if (!config.video_device_linux.empty()) device = config.video_device_linux;
            break;
        case PlatformKind::MacOS:
            if (!config.video_device_macos.empty()) device = config.video_device_macos;
            break;
        case PlatformKind::Windows:
            if (!config.video_device_windows.empty()) device = config.video_device_windows;
            break;
        default:
            break;
    }

    if (device.empty()) {
        device = default_video_device();
    }

    return device;
}

// Generate a random local ID for signaling
std::string generate_local_id(size_t length = 8) {
    static const char chars[] = 
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    
    static std::random_device rd;
    static std::mt19937 gen(rd());
    static std::uniform_int_distribution<> dist(0, sizeof(chars) - 2);
    
    std::string id(length, '0');
    std::generate_n(id.begin(), length, [&]() { return chars[dist(gen)]; });
    
    return id;
}

int main(int argc, char* argv[]) {
    std::cout << "╔════════════════════════════════════════════╗" << std::endl;
    std::cout << "║  WebRTC Virtual Camera Receiver v1.1      ║" << std::endl;
    std::cout << "║  Platform: " << platform_name() << std::endl;
    std::cout << "╚════════════════════════════════════════════╝" << std::endl;
    std::cout << std::endl;

    // Setup signal handlers
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    // Parse command line arguments
    Config config;
    std::string config_path = "config.txt";
    
    // First check for --help
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        } else if ((arg == "--config" || arg == "-c") && i + 1 < argc) {
            config_path = argv[++i];
        }
    }

    // Load configuration from file
    config = ConfigParser::load(config_path);
    std::cout << "[Main] Loaded config from: " << config_path << std::endl;

    // Override with command line arguments
    ConfigParser::parse_args(argc, argv, config);

    // Validate configuration
    std::string validation_error = ConfigParser::validate(config);
    if (!validation_error.empty()) {
        std::cerr << "[Main] Configuration error: " << validation_error << std::endl;
        return 1;
    }

    // Print configuration summary
    std::cout << std::endl;
    std::cout << "┌─────────────────────────────────────────────┐" << std::endl;
    std::cout << "│ Configuration Summary                       │" << std::endl;
    std::cout << "├─────────────────────────────────────────────┤" << std::endl;
    std::cout << "│ Signaling URL: " << config.signaling_url << std::endl;
    std::cout << "│ Remote ID:     " << (config.remote_id.empty() ? "<not set>" : config.remote_id) << std::endl;
    std::cout << "│ Video Device:  " << resolve_video_device(config) << std::endl;
    std::cout << "│ Audio Sink:    " << (config.audio.sink_name.empty() ? std::string("<default>") : config.audio.sink_name) << std::endl;
    std::cout << "│ Auto Reconnect:" << (config.auto_reconnect ? "ON" : "OFF") << std::endl;
    std::cout << "└─────────────────────────────────────────────┘" << std::endl;
    std::cout << std::endl;

    // Check if remote ID is specified
    if (config.remote_id.empty()) {
        std::cerr << "[Main] Error: Remote ID is required (--remote-id or remote_id in config)" << std::endl;
        std::cerr << "[Main] Use -h for help" << std::endl;
        return 1;
    }

    try {
        // Initialize components
        std::cout << "[Main] Initializing components..." << std::endl;

        // 1. Latency tracker
        LatencyTracker tracker;
        tracker.set_enabled(config.enable_latency_tracking);

        // 2. Video output (按平台自动选择后端：v4l2 / fifo / pipe / file / null)
        VideoPixelFormat video_format =
            video_pixel_format_from_name(config.video_format, VideoPixelFormat::RGB24);

        std::unique_ptr<VideoOutput> video_out =
            VideoOutputFactory::create(resolve_video_device(config), video_format,
                                       config.video_file_max_mb);

        if (!video_out->is_open()) {
            std::cerr << "[Main] Warning: Video output unavailable (backend="
                      << video_out->backend_name() << ")" << std::endl;
            std::cerr << "[Main]   " << video_backend_hint() << std::endl;
            std::cerr << "[Main] Video output will be disabled." << std::endl;
        } else {
            std::cout << "[Main] Video output ready: " << video_out->get_device_path()
                      << " (backend=" << video_out->backend_name()
                      << ", format=" << video_pixel_format_name(video_format) << ")" << std::endl;
        }

        // 3. Audio output (pulseaudio / coreaudio / winmm / null)
        std::unique_ptr<AudioOutput> audio_out = AudioOutputFactory::create(
            config.audio.sink_name, config.audio.sample_rate, config.audio.channels);

        if (!audio_out->is_open()) {
            std::cerr << "[Main] Warning: Audio output unavailable" << std::endl;
            std::cerr << "[Main]   " << audio_backend_hint() << std::endl;
            std::cerr << "[Main] Audio output will be disabled." << std::endl;
        } else {
            std::cout << "[Main] Audio output ready (backend=" << audio_out->backend_name()
                      << ", " << audio_out->get_sample_rate() << "Hz, "
                      << audio_out->get_channels() << "ch)" << std::endl;
        }

        // 4. Signaling client
        auto signaling = std::make_shared<SignalingClient>();
        
        // 5. Video pipeline
        VideoPipeline video_pipe(&tracker);
        if (video_out->is_open()) {
            // 弱网下对端分辨率会变动：可配置固定输出尺寸（0 = 跟随输入）
            video_pipe.set_output_size(config.video_width, config.video_height);
            if (!video_pipe.init(video_out.get(), "h264", video_format)) {
                std::cerr << "[Main] Failed to initialize video pipeline" << std::endl;
            } else {
                video_pipe.start();
                std::cout << "[Main] Video pipeline started" << std::endl;
            }
        }

        // 6. Audio pipeline
        AudioPipeline audio_pipe(&tracker);
        if (audio_out->is_open()) {
            if (!audio_pipe.init(audio_out.get())) {
                std::cerr << "[Main] Failed to initialize audio pipeline" << std::endl;
            } else {
                audio_pipe.start();
                std::cout << "[Main] Audio pipeline started" << std::endl;
            }
        }

        // 7. WebRTC receiver (connects everything together)
        WebRTCReceiver receiver(&config);

        // 解码停滞 -> 通过 RTCP(PLI) 请求对端关键帧
        // （弱网/重连后常缺少 IDR，会导致解码器永久不出画面）
        video_pipe.set_stall_callback([&receiver]() { receiver.request_keyframe(); });
        
        // Set up track callbacks to feed pipelines
        // CRITICAL: Use onFrame (not onMessage) because:
        //   - RTP depacketizer outputs complete NAL frames → delivered via onFrame
        //   - onMessage would still receive raw RTP packets (with 12-byte headers)
        std::atomic<size_t> vid_msg_count{0};
        std::atomic<size_t> aud_msg_count{0};
        receiver.set_on_video_track([&video_pipe, &vid_msg_count](rtc::Track& track, rtc::Description::Direction dir) {
            (void)dir;
            track.onFrame([&video_pipe, &vid_msg_count](rtc::binary data, rtc::FrameInfo info) {
                (void)info;
                size_t n = ++vid_msg_count;
                if (n <= 3 || n % 100 == 0)
                    std::cout << "[Main] Video frame #" << n << " (" << data.size() << " bytes)" << std::endl;
                video_pipe.push_rtp_data(data.data(), data.size());
            });
        });

        receiver.set_on_audio_track([&audio_pipe, &aud_msg_count](rtc::Track& track, rtc::Description::Direction dir) {
            (void)dir;
            track.onFrame([&audio_pipe, &aud_msg_count](rtc::binary data, rtc::FrameInfo info) {
                (void)info;
                size_t n = ++aud_msg_count;
                if (n <= 5 || n % 100 == 0)
                    std::cout << "[Main] Audio frame #" << n << " (" << data.size() << " bytes)" << std::endl;
                audio_pipe.push_rtp_data(data.data(), data.size());
            });
        });

        // Connect to signaling server
        std::string local_id = generate_local_id();
        std::cout << "[Main] Local ID: " << local_id << std::endl;

        if (!signaling->connect(config.signaling_url, local_id)) {
            std::cerr << "[Main] Failed to connect to signaling server" << std::endl;
            return 1;
        }

        // Wait for WebSocket connection to establish
        std::this_thread::sleep_for(std::chrono::milliseconds(500));

        if (!receiver.init(signaling)) {
            std::cerr << "[Main] Failed to initialize WebRTC receiver" << std::endl;
            return 1;
        }

        // Start receiving from remote device
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        receiver.start_receive(config.remote_id);

        std::cout << std::endl;
        std::cout << "✅ Receiver is running! Waiting for connection from: " 
                  << config.remote_id << std::endl;
        std::cout << "   Press Ctrl+C to stop..." << std::endl;
        std::cout << std::endl;

        // Main loop - keep running until shutdown signal
        int stats_counter = 0;
        while (g_running.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            
            // Print statistics periodically (every N iterations of 100ms)
            if (config.enable_latency_tracking && 
                ++stats_counter >= static_cast<int>(config.stats_interval * 10))
            {
                stats_counter = 0;

                // 分层计数：一眼定位卡在 RTP 接收 / 解码 / 输出 哪一环
                std::cout << "[Stats] video: rtp=" << vid_msg_count.load()
                          << " decoded=" << video_pipe.get_frames_decoded()
                          << " corrupt=" << video_pipe.get_frames_corrupt()
                          << " dropped=" << video_pipe.get_frames_dropped()
                          << " written=" << video_out->get_frames_written()
                          << " out_dropped=" << video_out->get_frames_dropped()
                          << " | audio: rtp=" << aud_msg_count.load()
                          << " bytes=" << audio_out->get_bytes_written()
                          << std::endl;

                // Update counters in tracker for display
                tracker.video_frames_.store(video_pipe.get_frames_decoded());
                tracker.audio_packets_.store(audio_pipe.get_packets_received());

                tracker.print_stats(config.stats_interval);
            }
        }

        // Graceful shutdown
        std::cout << "[Main] Shutting down..." << std::endl;
        
        receiver.shutdown();
        video_pipe.stop();
        audio_pipe.stop();
        
        video_out->close();
        audio_out->close();

        std::cout << "[Main] Cleanup complete." << std::endl;
        
        // Print final statistics
        std::cout << std::endl;
        std::cout << "══════ FINAL STATISTICS ══════" << std::endl;
        std::cout << "Platform:             " << platform_name() << std::endl;
        std::cout << "Video backend:        " << video_out->backend_name() << std::endl;
        std::cout << "Audio backend:        " << audio_out->backend_name() << std::endl;
        std::cout << "Video frames decoded: " << video_pipe.get_frames_decoded() << std::endl;
        std::cout << "Video frames dropped: " << video_pipe.get_frames_dropped() << std::endl;
        std::cout << "Audio samples played: " << audio_pipe.get_samples_played() << std::endl;
        std::cout << "Video frames written: " << video_out->get_frames_written()
                  << " (dropped: " << video_out->get_frames_dropped() << ")" << std::endl;
        std::cout << "Audio bytes written:  " << audio_out->get_bytes_written() << std::endl;
        std::cout << "══════════════════════════════" << std::endl;

    } catch (const std::exception& e) {
        std::cerr << "[Main] Fatal error: " << e.what() << std::endl;
        return 1;
    }

    std::cout << "[Main] Goodbye!" << std::endl;
    return 0;
}
