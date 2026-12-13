#include "webrtc_publisher.h"
#include "adaptive_quality_controller.h"
#include "latency_tracker.h"
#include "network_quality.h"
#include <chrono>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <functional>
#include <future>
#include <iostream>
#include <thread>
#include <atomic>
#include <mutex>
#include <sstream>
#include <vector>
#include <memory>

#include "audio_player.h"
#include "opus_encoder.h"
#include "rtc/rtc.hpp"
#include <algorithm>
#include <random>
#include <nlohmann/json.hpp>

template <class T> weak_ptr<T> make_weak_ptr(shared_ptr<T> ptr) {
  return weak_ptr<T>(ptr);
}

// libjuice 每个 ICE description 最多保存 20 个远端候选（非 ESP 默认）。
// Chrome 打开 TURN 后会 trickle 大量候选（TCP / mDNS / RTCP component 等），
// 一旦塞满，后续的 peer-reflexive 候选无法加入，ICE 检查全部失败：
//   "Description already has the maximum number of candidates"
//   "Failed to add remote peer reflexive candidate from STUN message"
// 这里只保留低延迟场景真正有用的候选：RTP component 的 UDP、非 mDNS。
// 单个 peer 最多加入多少个远端候选。libjuice 上限是 20，留 8 个空位给
// STUN 触发的 peer-reflexive 候选，避免再次撞顶。
static constexpr int kMaxRemoteCandidatesPerPeer = 12;

static bool parseUsableRemoteCandidate(const std::string &sdp,
                                       std::string *keyOut) {
  // candidate:<foundation> <component> <transport> <priority> <addr> <port> typ <type> ...
  std::istringstream iss(sdp);
  std::string prefix, transport, addr, typKeyword, type;
  int component = 0, port = 0;
  unsigned long priority = 0;
  if (!(iss >> prefix >> component >> transport >> priority >> addr >> port))
    return false;
  if (prefix.rfind("candidate:", 0) != 0)
    return false;
  if (!(iss >> typKeyword) || typKeyword != "typ")
    return false;
  if (!(iss >> type))
    return false;
  if (component != 1)
    return false;  // rtcp-mux：不需要 RTCP component
  if (transport != "udp")
    return false;  // TCP 候选对低延迟链路无用，且数量很多
  if (addr.size() >= 5 && addr.compare(addr.size() - 5, 5, ".local") == 0)
    return false;  // mDNS 候选，板子无法解析
  if (type != "host" && type != "srflx" && type != "prflx" && type != "relay")
    return false;
  if (keyOut)
    *keyOut = addr + ":" + std::to_string(port);
  return true;
}

// ====== 分辨率字符串校验/归一化（来自不可信 DataChannel，必须白名单化）======
// 合法输入形如 "1920x1080"（x 大小写均可）。返回归一化后的 "WxH"；
// 返回空串表示"不合法/保持原值"，调用方应回退为 "-1"。
// 约束：纯数字、2~4 位、范围 160~4096、统一横向、宽高取偶数（H.264 要求）。
static std::string normalizeResolution(const std::string &in) {
  if (in.empty() || in == "-1") return "";

  size_t pos = in.find_first_of("xX");
  if (pos == std::string::npos || pos == 0 || pos + 1 >= in.size()) return "";

  std::string ws = in.substr(0, pos);
  std::string hs = in.substr(pos + 1);
  auto all_digits = [](const std::string &s) {
    if (s.empty() || s.size() > 4) return false;
    for (char c : s) {
      if (c < '0' || c > '9') return false;
    }
    return true;
  };
  if (!all_digits(ws) || !all_digits(hs)) return "";

  int w = std::stoi(ws);
  int h = std::stoi(hs);
  if (w < h) std::swap(w, h);
  if (w < 160 || w > 4096 || h < 120 || h > 4096) return "";
  w &= ~1;  // H.264/H.265 要求偶数
  h &= ~1;
  return std::to_string(w) + "x" + std::to_string(h);
}

// Helper function to generate a random ID
std::string randomId(size_t length) {
  using std::chrono::high_resolution_clock;
  static thread_local std::mt19937 rng(static_cast<unsigned int>(
      high_resolution_clock::now().time_since_epoch().count()));
  static const std::string characters(
      "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz");
  std::string id(length, '0');
  std::uniform_int_distribution<int> uniform(0, int(characters.size() - 1));
  std::generate(id.begin(), id.end(),
                [&]() { return characters.at(uniform(rng)); });
  return id;
}

// 从远端 SDP 中解析指定媒体类型的 a=mid 值。
// 浏览器 offer 的 mid 通常是 "0"/"1"/"2"，本端 track 必须使用相同 mid，
// 否则 libdatachannel 无法把本地 track 与远端 m-line 配对，会把视频拒成
// m=video 0 并另发一次重协商 offer；Chrome 不接受 m-line 顺序变化，连接会卡死。
static std::string findMediaMid(const std::string &sdp,
                                const std::string &kind) {
  std::istringstream iss(sdp);
  std::string line;
  bool inTarget = false;
  while (std::getline(iss, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.rfind("m=", 0) == 0) {
      inTarget = (line.rfind("m=" + kind + " ", 0) == 0);
      continue;
    }
    if (inTarget && line.rfind("a=mid:", 0) == 0) {
      std::string mid = line.substr(6);
      if (!mid.empty())
        return mid;
    }
  }
  return "";
}

// 创建并设置 PeerConnection
shared_ptr<rtc::PeerConnection> WebRTCPublisher::createPeerConnection(
    const rtc::Configuration &config,
    weak_ptr<rtc::WebSocket> wws,
    const std::string &id,
    const std::string &videoMid,
    const std::string &audioMid) {
  auto pc = std::make_shared<rtc::PeerConnection>(config);

  pc->onGatheringStateChange([](rtc::PeerConnection::GatheringState state) {
    std::cout << "Gathering State: " << state << std::endl;
  });

  pc->onLocalDescription([wws, id](rtc::Description description) {
    std::cout << "send answer, type: " << description.typeString() << std::endl;
    // Debug: 打印 SDP 中 video/audio media 行
    std::string sdp = std::string(description);
    size_t pos = 0;
    while ((pos = sdp.find("m=", pos)) != std::string::npos) {
      size_t end = sdp.find('\n', pos);
      std::cout << "  SDP media: " << sdp.substr(pos, end - pos) << std::endl;
      pos = end + 1;
    }
    json message = {{"id", id},
                    {"type", description.typeString()},
                    {"description", std::string(description)}};

    if (auto ws = wws.lock())
      ws->send(message.dump());
  });

  pc->onLocalCandidate([wws, id](rtc::Candidate candidate) {
    json message = {{"id", id},
                    {"type", "candidate"},
                    {"candidate", std::string(candidate)},
                    {"mid", candidate.mid()}};

    if (auto ws = wws.lock())
      ws->send(message.dump());
  });

  // 生成唯一的 SSRC 和 CNAME
  static std::random_device rd;
  static std::mt19937 gen(rd());
  static std::uniform_int_distribution<uint32_t> dis(1, 0xFFFFFFFF);
  shared_ptr<rtc::Track> video_track = nullptr;
  shared_ptr<rtc::Track> audio_track = nullptr;

  if (video_capturer_ != nullptr && video_capturer_->is_running()) {
    // 获取当前视频编码器类型
    std::string video_codec = video_capturer_->get_video_codec();
    std::cout << "Using video codec: " << video_codec << std::endl;

    // Create video track and add to connection
    rtc::Description::Video media(videoMid.empty() ? "video" : videoMid,
                                  rtc::Description::Direction::SendOnly);

    // 根据编码器类型添加相应的codec
    uint8_t payload_type;
    if (video_codec == "h265") {
      media.addH265Codec(97); // Add H.265 codec with payload type 97
      // 设置 H.265 参数（可选）
      media.addH265Codec(97, "level-id-id=93;profile-id=1");
      payload_type = 97;
    } else {
      media.addH264Codec(96); // Add H.264 codec with payload type 96
      // 设置 H.264 参数（可选）
      // media.addH264Codec(96,
      // "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f");
      payload_type = 96;
    }

    uint32_t video_ssrc = dis(gen);
    std::string cname = "video_" + std::to_string(video_ssrc);
    std::string msid = "stream_" + id;

    media.addSSRC(video_ssrc, cname, msid, cname);

    video_track = pc->addTrack(media);

    // 设置 RTP 媒体处理器
    auto rtpConfig = std::make_shared<rtc::RtpPacketizationConfig>(
        video_ssrc, cname,
        payload_type,
        rtc::H264RtpPacketizer::ClockRate); // H.265使用相同的时钟频率

    // 根据编码器类型创建相应的RTP打包器
    std::shared_ptr<rtc::MediaHandler> packetizer;
    if (video_codec == "h265") {
      // 创建 H.265 RTP 打包器
      packetizer = std::make_shared<rtc::H265RtpPacketizer>(
          rtc::NalUnit::Separator::StartSequence, // 使用长起始序列
          rtpConfig);
      std::cout << "Created H.265 RTP packetizer" << std::endl;
    } else {
      // 创建 H.264 RTP 打包器
      packetizer = std::make_shared<rtc::H264RtpPacketizer>(
          rtc::NalUnit::Separator::StartSequence, // 使用长起始序列
          rtpConfig);
      std::cout << "Created H.264 RTP packetizer" << std::endl;
    }

    // 添加 RTCP SR (Sender Report) 报告器
    auto srReporter = std::make_shared<rtc::RtcpSrReporter>(rtpConfig);
    packetizer->addToChain(srReporter);

    // 添加 RTCP NACK 响应器
    auto nackResponder = std::make_shared<rtc::RtcpNackResponder>();
    packetizer->addToChain(nackResponder);

    // 设置轨道的媒体处理器
    video_track->setMediaHandler(packetizer);

    video_track->onOpen([id, video_track, this]() {
      std::cout << "Video track to " << id << " is now open" << std::endl;
      // Keep track of start time for timestamp calculation
      uint64_t start_time =
          std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::steady_clock::now().time_since_epoch())
              .count();

      // 使用add_track_callback支持多peer连接
      video_capturer_->add_track_callback(
          id,
          [video_track, start_time](const std::byte *data, size_t size) {
            if (video_track && video_track->isOpen()) {
              try {
                // Calculate timestamp in microseconds since start
                uint64_t current_time =
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count();
                uint64_t timestamp_us = current_time - start_time;
                // Send frame with timestamp like in the streamer example
                video_track->sendFrame(
                    reinterpret_cast<const std::byte *>(data), size,
                    std::chrono::duration<double, std::micro>(timestamp_us));
              } catch (const std::exception &e) {
                std::cerr << "Failed to send video data: " << e.what()
                          << std::endl;
              }
            }
          });

      // 恢复采集（如果已启动且没有其他active peer）
      video_capturer_->resume_capture();
    });

    video_track->onClosed([id, pc, this]() {
      std::cout << "Video Track to " << id << " closed" << std::endl;
      // 仅当该 id 当前仍指向本 PeerConnection 时才清理，避免旧 PC 的异步
      // onClosed 在新 PC 建立后误删采集回调 / 暂停采集（断联重连后 AV 失效的根因）
      bool is_current = false;
      {
        std::lock_guard<std::mutex> lk(pcMapMutex_);
        auto it = peerConnectionMap_.find(id);
        is_current = (it != peerConnectionMap_.end() && it->second == pc);
      }
      if (!is_current) return;
      // 检查capturer是否仍然有效
      if (video_capturer_) {
        video_capturer_->remove_track_callback(id);
        // 如果没有其他active peer，暂停采集
        if (!video_capturer_->has_track_callbacks()) {
          video_capturer_->pause_capture();
        }
      }
    });
  }

  if (audio_capturer_ != nullptr && audio_capturer_->is_running()) {
    rtc::Description::Audio audio_media(audioMid.empty() ? "audio" : audioMid,
                                        rtc::Description::Direction::SendRecv);
    audio_media.addOpusCodec(111); // Add Opus codec with payload type 111
    uint32_t audio_ssrc = dis(gen);
    std::string audio_cname = "audio_" + std::to_string(audio_ssrc);
    std::string audio_msid = "stream_" + id;

    audio_media.addSSRC(audio_ssrc, audio_cname, audio_msid, audio_cname);

    audio_track = pc->addTrack(audio_media);

    // 设置 Opus RTP 媒体处理器
    auto audio_rtpConfig =
        std::make_shared<rtc::RtpPacketizationConfig>(audio_ssrc, audio_cname,
                                                      111, // Opus payload type
                                                      48000); // Opus clock rate

    // 创建 Opus RTP 打包器
    auto audio_packetizer =
        std::make_shared<rtc::OpusRtpPacketizer>(audio_rtpConfig);

    // 添加 RTCP SR (Sender Report) 报告器
    auto audio_srReporter =
        std::make_shared<rtc::RtcpSrReporter>(audio_rtpConfig);
    audio_packetizer->addToChain(audio_srReporter);

    // 添加 RTCP NACK 响应器
    auto audio_nackResponder = std::make_shared<rtc::RtcpNackResponder>();
    audio_packetizer->addToChain(audio_nackResponder);

    // 设置轨道的媒体处理器
    audio_track->setMediaHandler(audio_packetizer);

    audio_track->onOpen([id, audio_track, this]() {
      std::cout << "Audio track to " << id << " is now open" << std::endl;
      // Keep track of start time for timestamp calculation
      uint64_t start_time =
          std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::steady_clock::now().time_since_epoch())
              .count();

      // 使用add_track_callback支持多peer连接
      audio_capturer_->add_track_callback(
          id,
          [audio_track, start_time](const std::byte *data, size_t size) {
            if (audio_track && audio_track->isOpen()) {
              try {
                // Calculate timestamp in microseconds since start
                uint64_t current_time =
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count();
                uint64_t timestamp_us = current_time - start_time;
                // Send frame with timestamp like in the streamer example
                audio_track->sendFrame(
                    reinterpret_cast<const std::byte *>(data), size,
                    std::chrono::duration<double, std::micro>(timestamp_us));
              } catch (const std::exception &e) {
                std::cerr << "Failed to send audio data: " << e.what()
                          << std::endl;
              }
            }
          });

      // 恢复采集（如果已启动且没有其他active peer）
      audio_capturer_->resume_capture();
    });

    audio_track->onClosed([id, pc, this]() {
      std::cout << "Audio Track to " << id << " closed" << std::endl;
      // 身份保护：仅当该 id 当前仍指向本 PeerConnection 时才清理
      bool is_current = false;
      {
        std::lock_guard<std::mutex> lk(pcMapMutex_);
        auto it = peerConnectionMap_.find(id);
        is_current = (it != peerConnectionMap_.end() && it->second == pc);
      }
      if (!is_current) return;
      // 检查capturer是否仍然有效
      if (audio_capturer_) {
        audio_capturer_->remove_track_callback(id);
        // 如果没有其他active peer，暂停采集
        if (!audio_capturer_->has_track_callbacks()) {
          audio_capturer_->pause_capture();
        }
      }
    });
  }

  // 修复音频接收逻辑
  std::shared_ptr<rtc::Track> audioReceiver = nullptr;
  pc->onTrack([this, audioReceiver](
                  const std::shared_ptr<rtc::Track> &track) mutable {
    if (track->description().type() == "audio") {
      audioReceiver = track;

      // Set up the receiving pipeline
      auto depacketizer = std::make_shared<rtc::OpusRtpDepacketizer>(48000);
      depacketizer->addToChain(std::make_shared<rtc::RtcpReceivingSession>());
      audioReceiver->setMediaHandler(depacketizer);
      audioReceiver->onOpen([audioReceiver]() {
        std::cout << "Received Audio Track from " << audioReceiver->mid()
                  << " is now open" << std::endl;
      });
      audioReceiver->onClosed([audioReceiver]() {
        std::cout << "Audio Track from " << audioReceiver->mid() << " closed"
                  << std::endl;
      });
      audioReceiver->onFrame(
          [this](const rtc::binary &data, const rtc::FrameInfo &info) {
            if (audio_player_ != nullptr) {
              audio_player_->receiveAudioData(data, info);
            }
          });
    }
  });
  // DataChannel 处理
  pc->onDataChannel([id, wws, this](std::shared_ptr<rtc::DataChannel> dc) {
    std::cout << "DataChannel from " << id << " received with label \""
              << dc->label() << "\"" << std::endl;

    dc->onOpen([id, dc]() {
      std::cout << "DataChannel from " << id << " open" << std::endl;

      // 能力协商：告知前端本端支持的动态配置项。
      // 旧前端不认识此消息（无 type 分支匹配，走默认日志分支），不受影响；
      // 新前端只有在收到 resolution_switch=true 时才会下发具体分辨率，
      // 避免旧固件"改编码器尺寸但不缩放"导致花屏。
      json caps;
      caps["type"] = "video_caps";
      caps["resolution_switch"] = true;   // 支持 "1920x1080" 形式的编码分辨率切换
      caps["format_switch"] = false;      // 暂不支持动态切换采集格式
      try {
        dc->send(caps.dump());
      } catch (const std::exception &e) {
        std::cerr << "Failed to send video caps: " << e.what() << std::endl;
      }
    });

    dc->onMessage([id, dc, wws, this](auto data) {
      if (std::holds_alternative<std::string>(data)) {
        const std::string &str_data = std::get<std::string>(data);
        try {
          json msg = json::parse(str_data);

          if (msg.contains("type")) {
            std::string type = msg["type"];

            if (type == "video_config") {
              std::cout << "Received video config from " << id << std::endl;

              if (video_capturer_) {
                // 兼容旧客户端：resolution 缺失或非字符串时一律按 "-1"（保持）处理
                std::string resolution = "-1";
                if (msg.contains("resolution") && msg["resolution"].is_string()) {
                  std::string normalized = normalizeResolution(msg["resolution"].get<std::string>());
                  if (normalized.empty()) {
                    std::cerr << "Invalid resolution ignored: "
                              << msg["resolution"].get<std::string>() << std::endl;
                  } else {
                    resolution = normalized;
                  }
                }
                // 兼容：数值字段可能是 int / float / 数字字符串，解析失败按 "-1"(保持) 处理，
                // 避免旧/异构客户端因类型不匹配导致整条消息被丢弃。
                auto readInt = [&msg](const char *key) -> int {
                  auto it = msg.find(key);
                  if (it == msg.end()) return -1;
                  if (it->is_number_integer()) return it->get<int>();
                  if (it->is_number_float()) return static_cast<int>(it->get<double>());
                  if (it->is_string()) {
                    try {
                      return std::stoi(it->get<std::string>());
                    } catch (const std::exception &) {
                      return -1;
                    }
                  }
                  return -1;
                };
                auto readStr = [&msg](const char *key) -> std::string {
                  auto it = msg.find(key);
                  if (it != msg.end() && it->is_string()) return it->get<std::string>();
                  return "-1";
                };
                int fps = readInt("fps");
                int bitrate = readInt("bitrate");
                std::string format = readStr("format");

                std::cout << "Video config: ";
                if (resolution != "-1") std::cout << resolution << ", ";
                if (fps != -1) std::cout << fps << "fps, ";
                if (bitrate != -1) std::cout << bitrate << "bps, ";
                if (format != "-1") std::cout << format;
                std::cout << std::endl;

                if (adaptiveStopped_.load()) {
                  // stop() 已开始：不再触碰 video_capturer_，避免与析构交错。
                  std::cout << "Video config ignored (publisher stopping)"
                            << std::endl;
                } else if (adaptiveController_) {
                  // 手动参数成为新的满档基线。-1（保持）必须用保存的基线值补全，
                  // 否则会把自动降档后的低画质固化成新基线。
                  QualityBaseline b = manualBaseline_;
                  if (resolution != "-1" && !resolution.empty()) {
                    int w = 0, h = 0;
                    if (sscanf(resolution.c_str(), "%dx%d", &w, &h) == 2 &&
                        w > 0 && h > 0) {
                      b.width = w & ~1;
                      b.height = h & ~1;
                    }
                  }
                  if (fps != -1) {
                    b.fps = fps;
                  }
                  if (bitrate != -1) {
                    b.bitrate_bps = bitrate;
                  }
                  manualBaseline_ = b;
                  // 控制器内部持 adapt_mutex_ 串行完成"重置基线 + 下发
                  // reconfigure"，避免后台决策线程用旧基线覆盖手动参数。
                  adaptiveController_->onManualConfig(b, format);
                } else {
                  // 自适应关闭：完全保持原有行为（含 -1 保持语义）。
                  video_capturer_->reconfigure(resolution, fps, bitrate, format);
                }
              }

            // ====== E2E 延时：接收前端回传的网络/渲染延时 ======
            } else if (type == "e2e_report") {
              double jitter = msg.value("jitterBuffer", 0.0);
              double decode = msg.value("decode", 0.0);
              double buffer = msg.value("videoBuffer", 0.0);
              double rtt = msg.value("rtt", 0.0);
              // 前端每 5s 上报一次接收端真实统计，供弱网自适应只读采样。
              // 原有 e2e_backend 应答逻辑保持不变。
              double packet_loss = msg.value("packetLoss", 0.0);
              double total_playback = msg.value("totalPlayback", 0.0);
              double recv_fps = msg.value("fps", 0.0);
              // 累计帧数用 double 中转，兼容前端 JSON 里的整数/浮点表示。
              double decoded_d = msg.value("framesDecoded", 0.0);
              double dropped_d = msg.value("framesDropped", 0.0);
              uint64_t frames_decoded =
                  decoded_d > 0 ? static_cast<uint64_t>(decoded_d) : 0;
              uint64_t frames_dropped =
                  dropped_d > 0 ? static_cast<uint64_t>(dropped_d) : 0;
              if (networkQuality_) {
                networkQuality_->updateFromE2e(
                    packet_loss * 100.0, rtt, jitter, buffer, total_playback,
                    decode, recv_fps, frames_decoded, frames_dropped);
              }

              if (video_capturer_) {
                auto* tracker = video_capturer_->get_latency_tracker();
                auto stats = tracker->get_stats();

                json e2e_resp;
                e2e_resp["type"] = "e2e_backend";
                // 服务器当前时间戳 (毫秒，用于客户端时间同步)
                e2e_resp["server_time_ms"] = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                // 后端各阶段平均延时 (ms, 保留0.1ms精度)
                // 注意: avg_stage_us[CAPTURE] 始终为0（get_stats 从 DECODE 开始计算），
                // decode 字段已经包含 capture→decode 的完整时间
                e2e_resp["capture"] = round(stats.avg_stage_us[LatencyTracker::Stage::CAPTURE] / 100.0) / 10.0;
                e2e_resp["decode"] = round(stats.avg_stage_us[LatencyTracker::Stage::DECODE] / 100.0) / 10.0;
                e2e_resp["filter"] = round(stats.avg_stage_us[LatencyTracker::Stage::FILTER] / 100.0) / 10.0;
                e2e_resp["encode"] = round(stats.avg_stage_us[LatencyTracker::Stage::ENCODE] / 100.0) / 10.0;
                e2e_resp["send"] = round(stats.avg_stage_us[LatencyTracker::Stage::SEND] / 100.0) / 10.0;
                e2e_resp["e2e_total"] = round(stats.total_avg_ms * 10.0) / 10.0;
                // 摄像头传感器预采集延迟估算: 从传感器开始曝光到 av_read_frame() 返回
                // 约为 1 帧间隔 (曝光+传感器读出+ISP+驱动缓冲)
                e2e_resp["sensor_precapture_ms"] = round(10000.0 / video_capturer_->get_framerate()) / 10.0;
                // 后端各阶段最大延时 (ms, 保留0.1ms精度)
                e2e_resp["capture_max"] = round(stats.max_stage_us[LatencyTracker::Stage::CAPTURE] / 100.0) / 10.0;
                e2e_resp["decode_max"] = round(stats.max_stage_us[LatencyTracker::Stage::DECODE] / 100.0) / 10.0;
                e2e_resp["filter_max"] = round(stats.max_stage_us[LatencyTracker::Stage::FILTER] / 100.0) / 10.0;
                e2e_resp["encode_max"] = round(stats.max_stage_us[LatencyTracker::Stage::ENCODE] / 100.0) / 10.0;
                e2e_resp["send_max"] = round(stats.max_stage_us[LatencyTracker::Stage::SEND] / 100.0) / 10.0;
                e2e_resp["total_max"] = round(stats.total_max_ms * 10.0) / 10.0;
                e2e_resp["frame_count"] = stats.frame_count;

                // 逐帧 send 时间戳 (用于前端计算每帧网络/接收延时)
                auto send_times = tracker->get_recent_send_times(60);
                json st_arr = json::array();
                for (auto& [fid, send_us] : send_times) {
                  st_arr.push_back({fid, send_us});
                }
                e2e_resp["frame_send_times"] = st_arr;

                // 逐帧各阶段延时明细 (JSON 数组)
                std::string frames_json = tracker->dump_recent_frames_json(30);
                e2e_resp["frame_detail_json"] = frames_json;

                // 通过 DataChannel 回传给前端（非信令 WebSocket）
                dc->send(e2e_resp.dump());
              }
            }
          }
        } catch (const std::exception &e) {
          std::cerr << "Failed to parse JSON from " << id << ": " << e.what() << std::endl;
        }
      } else if (std::holds_alternative<rtc::binary>(data)) {
        // TODO: 暂不处理二进制数据
      }
    });
    // 注意：同一 id 重连时旧 dc 可能还在，必须用 operator[] 覆盖而非
    // emplace（emplace 不会覆盖，会导致后续关闭旧 dc 时误删新 dc 的映射）
    {
      std::lock_guard<std::mutex> lk(dcMapMutex_);
      dataChannelMap_[id] = dc;
    }
    dc->onClosed([id, dc, this]() {
      std::cout << "DataChannel from " << id << " closed" << std::endl;
      std::lock_guard<std::mutex> lk(dcMapMutex_);
      if (dataChannelMap_.count(id) && dataChannelMap_[id] == dc) {
        dataChannelMap_.erase(id);
      }
    });
  });

  // 通道关闭时，停止音视频捕获（仅在最后一个peer关闭时）
  pc->onStateChange(
      [id, pc, wws, this](rtc::PeerConnection::State state) {
        if (state == rtc::PeerConnection::State::Disconnected ||
            state == rtc::PeerConnection::State::Failed ||
            state == rtc::PeerConnection::State::Closed) {
          // 身份保护：仅当该 id 当前仍指向本 PeerConnection 时才清理，
          // 并立即从 map 中移除，避免旧 PC 的延迟回调在新 PC 建立后
          // 误删采集回调 / 暂停采集（断联重连后 AV 失效的根因）
          bool is_current = false;
          {
            std::lock_guard<std::mutex> lk(pcMapMutex_);
            auto it = peerConnectionMap_.find(id);
            is_current = (it != peerConnectionMap_.end() && it->second == pc);
            if (is_current) peerConnectionMap_.erase(id);
          }
          if (!is_current) return;
          std::cout << "PeerConnection " << id << " closed, removing callbacks..." << std::endl;
          // 检查capturer是否仍然有效，移除对应的回调
          if (video_capturer_ && video_capturer_->is_running()) {
            video_capturer_->remove_track_callback(id);
            if (!video_capturer_->has_track_callbacks()) {
              video_capturer_->pause_capture();
            }
          }
          if (audio_capturer_ && audio_capturer_->is_running()) {
            audio_capturer_->remove_track_callback(id);
            if (!audio_capturer_->has_track_callbacks()) {
              audio_capturer_->pause_capture();
            }
          }
        }
        if (state == rtc::PeerConnection::State::Connected) {
          std::cout << "PeerConnection connected" << std::endl;
          // 连接成功时，停止重连线程
          std::lock_guard<std::mutex> lock(reconnectMutex_);
          if (reconnectThreads_.find(id) != reconnectThreads_.end()) {
            auto& thread = reconnectThreads_[id];
            if (thread && thread->joinable()) {
              std::cout << "Stopping reconnect thread for " << id << std::endl;
              // 设置线程退出标志（通过关闭 ws 来触发）
            }
            reconnectThreads_.erase(id);
          }
        }
      });
  // 记录 PeerConnection
  {
    std::lock_guard<std::mutex> lk(pcMapMutex_);
    peerConnectionMap_.emplace(id, pc);
  }
  return pc;
}

WebRTCPublisher::WebRTCPublisher(const std::string &client_id, Config *config)
    : client_id_(client_id), config_(config) {
  rtc::InitLogger(rtc::LogLevel::Info);
  localId_ = client_id;
  
  if (config_ == nullptr) {
    throw std::runtime_error("Config object is null");
  }
  
  config_->display();
  
  // 弱网自适应总开关：默认开启；关闭后完全回到原有固定画质行为，
  // 不创建后台线程、不改动任何流水线逻辑。
  adaptiveEnabled_ = config_->getAsBool("adaptiveQualityEnabled", true);
  // 对端 RTCP 反馈状态：所有 PeerConnection 共用，控制器只读快照。
  networkQuality_ = std::make_shared<NetworkQualityState>();

  int framerate = config_->getAsInt("framerate", 30);
  // 低延时优化：将队列容量从 fps+4 (34帧≈1.1秒) 缩小到 fps/5+2 (8帧≈0.26秒)
  // 配合 try_push + clear 策略，满队列时会主动清空旧帧，优先保证低延时
  // 原来 framerate * 2 = 60帧(2秒) 对低延时场景太大
  size_t queue_size = (framerate / 5) + 2;
  if (queue_size < 3) queue_size = 3;   // 最少 3 帧缓冲
  std::cout << "Queue size for low latency: " << queue_size 
            << " frames (~" << (queue_size * 1000 / framerate) << "ms max buffering)" << std::endl;
  
  // Initialize video capturer
  std::string videoDevice = config_->get("videoDevice", "");
  if (!videoDevice.empty()) {
    video_capturer_ = new VideoCapturer(videoDevice, 
                                        config_->getAsBool("debug", false),
                                        config_->get("resolution", "640x480"),
                                        framerate,
                                        config_->get("videoFormat", ""), 
                                        queue_size,
                                        queue_size, queue_size);
    // 设置视频编码器类型和场景 profile
    video_capturer_->set_video_codec(config_->get("videoCodec", "h264"));
    video_capturer_->set_profile(config_->get("profile", "lowlatency"));
  } else {
    video_capturer_ = nullptr;
  }

  // Initialize audio capturer if audio device is specified
  std::string audioDevice = config_->get("audioDevice", "");
  if (!audioDevice.empty()) {
    AudioDeviceParams audio_params;
    audio_params.device = audioDevice;
    audio_params.channels = config_->getAsInt("channels", 2);
    audio_params.input_format = config_->get("audioFormat", "");
    audio_params.sample_rate = config_->getAsInt("sampleRate", 44100);
    audio_capturer_ =
        new AudioCapturer(audio_params, config_->getAsBool("debug", false), 
                          queue_size, queue_size, queue_size);
  } else {
    audio_capturer_ = nullptr;
  }

  // Initialize audio player with the specified playback device
  std::string speakerDevice = config_->get("speakerDevice", "");
  if (!speakerDevice.empty()) {
    AudioPlayerDeviceParams audio_params;
    audio_params.out_channels = config_->getAsInt("outChannels", 2);
    audio_params.out_device = speakerDevice;
    audio_params.out_sample_rate = config_->getAsInt("outSampleRate", 44100);
    audio_params.volume = config_->getAsFloat("volume", 1.0f);
    audio_player_ = new AudioPlayer(audio_params);
  } else {
    audio_player_ = nullptr;
  }

  std::cout << "WebRTCPublisher init from config file..." << std::endl;
}

// 析构函数
WebRTCPublisher::~WebRTCPublisher() {
  stop();
}

void WebRTCPublisher::startAdaptiveController() {
  if (!adaptiveEnabled_.load() || adaptiveStopped_.load() ||
      video_capturer_ == nullptr || adaptiveController_ != nullptr) {
    return;
  }

  AdaptiveConfig cfg;
  cfg.enabled = true;
  cfg.sample_ms = config_->getAsInt("adaptiveSampleMs", 200);
  cfg.bad_window_percent =
      config_->getAsInt("adaptiveBadWindowPercent", 30);
  cfg.good_samples_to_recover =
      config_->getAsInt("adaptiveGoodWindowsToRecover", 3);
  cfg.cooldown_ms = config_->getAsInt("adaptiveCooldownMs", 5000);
  cfg.min_fps = config_->getAsInt("adaptiveMinFps", 10);
  cfg.min_bitrate_kbps = config_->getAsInt("adaptiveMinBitrateKbps", 300);
  cfg.bad_loss_percent = config_->getAsInt("adaptiveBadLossPercent", 2);
  cfg.bad_rtt_ms = config_->getAsInt("adaptiveBadRttMs", 300);
  cfg.bad_jitter_ms = config_->getAsInt("adaptiveBadJitterMs", 150);
  cfg.bad_total_playback_ms =
      config_->getAsInt("adaptiveBadTotalPlaybackMs", 200);
  cfg.min_fps_ratio_percent =
      config_->getAsInt("adaptiveMinFpsRatioPercent", 70);
  cfg.bad_frame_drop_delta =
      config_->getAsInt("adaptiveBadFrameDropDelta", 2);
  cfg.feedback_timeout_ms =
      config_->getAsInt("adaptiveFeedbackTimeoutMs", 7000);
  cfg.no_feedback_as_bad =
      config_->getAsBool("adaptiveNoFeedbackAsBad", true);
  cfg.no_feedback_max_level =
      config_->getAsInt("adaptiveNoFeedbackMaxLevel", 2);

  // 编码器已在 video_capturer_->start() 中打开；config.txt 没有码率键，
  // 启动时走自动码率，所以满档基线必须从编码器上下文只读取得。
  manualBaseline_ = video_capturer_->get_quality_baseline();
  adaptiveController_ = std::make_unique<AdaptiveQualityController>(
      video_capturer_, cfg, manualBaseline_, networkQuality_);
  adaptiveController_->start();
  std::cout << "[ADAPT] weak-network adaptive quality enabled (e2e_report)"
            << std::endl;
}

void WebRTCPublisher::stopAdaptiveController() {
  if (adaptiveStopped_.exchange(true)) {
    return; // stop() 会被 main 与析构各调一次，保持幂等
  }
  if (adaptiveController_) {
    // 置停止标志、唤醒 wait_for 并 join。对象保留到本类析构，
    // 避免与在途的 DataChannel 回调并发销毁。
    adaptiveController_->stop();
    std::cout << "[ADAPT] weak-network adaptive quality stopped" << std::endl;
  }
}

void WebRTCPublisher::start() {
  // 启动视频捕获
  if (video_capturer_ != nullptr) {
    if (!video_capturer_->start()) {
      throw std::runtime_error("Failed to start video capture");
    } else {
      std::cout << "Video capture thread started" << std::endl;
      // 编码器已打开，此时才能读到真实基线并启动后台异步统计线程。
      startAdaptiveController();
    }
  } else {
    std::cout << "No video device is specified" << std::endl;
  }

  // 启动音频捕获
  if (audio_capturer_ != nullptr) {
    if (!audio_capturer_->start()) {
      throw std::runtime_error("Failed to start audio capture");
    } else {
      std::cout << "Audio capture thread started" << std::endl;
    }
  } else {
    std::cout << "No audio device is specified" << std::endl;
  }

  // 启动音频播放器
  if (audio_player_ != nullptr) {
    audio_player_->start();
    std::cout << "Audio player started" << std::endl;
  }

  // 创建 WebSocket
  ws_ = std::make_shared<rtc::WebSocket>();

  // 使用 shared_ptr 管理 promise
  auto wsPromise = std::make_shared<std::promise<void>>();
  auto wsFuture = wsPromise->get_future();

  // 设置 WebSocket 回调和消息处理
  setupWebSocketCallbacks(ws_, wsPromise);

  // 连接服务器 - 从配置文件读取
  std::string webSocketServer = config_->get("webSocketServer", "localhost");
  int webSocketPort = config_->getAsInt("webSocketPort", 8000);

  const std::string wsPrefix =
      webSocketServer.find("://") == std::string::npos ? "ws://" : "";
  const std::string url = wsPrefix + webSocketServer + ":" +
                          std::to_string(webSocketPort) + "/" + client_id_;

  std::cout << "WebSocket URL is " << url << std::endl;
  ws_->open(url);

  std::cout << "Waiting for signaling to be connected..." << std::endl;
  wsFuture.get();

  // 更新活动时间戳
  lastWsActivity_.store(
    std::chrono::duration_cast<std::chrono::seconds>(
      std::chrono::system_clock::now().time_since_epoch()
    ).count()
  );

  // 启动心跳检测线程
  startWsHeartbeat();

  std::cout << "Publisher is ready. Client ID: " << client_id_ << std::endl;
  std::cout << "Viewers can connect using this client ID." << std::endl;
  // 测试线程，10s后手动关闭ws
  // std::thread testThread([&]() {
  //   std::this_thread::sleep_for(std::chrono::seconds(10));
  //   std::cout << "Closing WebSocket connection after 10 seconds" << std::endl;
  //   ws_->close();
  // });
  //
  // testThread.join();
}

// 创建 ICE 配置
rtc::Configuration WebRTCPublisher::createIceConfig() {
  rtc::Configuration config;

  // 从配置文件读取ICE配置
  bool noStun = config_->getAsBool("noStun", false);
  std::string stunServer = config_->get("stunServer", "stun.l.google.com");
  int stunPort = config_->getAsInt("stunPort", 19302);
  std::string turnServer = config_->get("turnServer", "");
  std::string turnUser = config_->get("turnUser", "");
  std::string turnPass = config_->get("turnPass", "");
  int turnPort = config_->getAsInt("turnPort", 3478);
  bool udpMux = config_->getAsBool("udpMux", false);

  if (!noStun) {
    std::string stunUrl = "stun:";
    if (stunServer.substr(0, 5) == "stun:") {
      stunUrl = stunServer;
    } else {
      stunUrl += stunServer;
    }

    stunUrl += ":" + std::to_string(stunPort);
    std::cout << "STUN server is " << stunUrl << std::endl;
    config.iceServers.emplace_back(stunUrl);
  } else {
    std::cout << "No STUN server is configured. Only local hosts and public IP "
                 "addresses supported."
              << std::endl;
  }

  // 添加 TURN 服务器配置（凭证不正确会返回 401/403，导致拿不到 relay 候选、
  // DTLS 握手超时；用户名/密码必须与前端 config.js 中的 TURN 配置一致）
  if (!turnServer.empty()) {
    std::cout << "TURN server is " << turnServer << ":" << turnPort
              << " (enabled, TurnUdp, user=" << turnUser << ")" << std::endl;
    if (!turnUser.empty() && !turnPass.empty()) {
      config.iceServers.push_back(
          rtc::IceServer(turnServer, turnPort, turnUser, turnPass,
                         rtc::IceServer::RelayType::TurnUdp));
    } else {
      std::cerr << "TURN credentials are empty, skipping" << std::endl;
    }
  }

  if (udpMux) {
    std::cout << "ICE UDP mux enabled" << std::endl;
    config.enableIceUdpMux = true;
  }

  return config;
}

// 设置 WebSocket 回调和消息处理
void WebRTCPublisher::setupWebSocketCallbacks(std::shared_ptr<rtc::WebSocket> ws,
                                          std::shared_ptr<std::promise<void>> wsPromise) {
  // 获取 ICE 配置
  auto config = createIceConfig();
  auto wws = make_weak_ptr(ws);

  ws->onOpen([this, wsPromise, ws]() {
    std::cout << "WebSocket connected, signaling ready" << std::endl;
    // 替换旧的 WebSocket
    if (ws_ && ws_ != ws) {
      std::cout << "Replacing old WebSocket" << std::endl;
      ws_->close();
    }
    ws_ = ws;
    // WebSocket 连接成功，停止重连
    this->stopWsReconnect();
    // 重新启动心跳线程（如果之前停止了）
    if (!wsHeartbeatRunning_.load()) {
      startWsHeartbeat();
    }
    // 更新活动时间戳
    lastWsActivity_.store(
      std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()
      ).count()
    );
    wsPromise->set_value();
  });

  ws->onError([wsPromise](std::string s) {
    std::cout << "WebSocket error: " << s << std::endl;
    wsPromise->set_exception(std::make_exception_ptr(std::runtime_error(s)));
  });

  ws->onClosed([this]() {
    std::cout << "WebSocket closed" << std::endl;
    // 关闭所有残留的 PeerConnection，避免断联后旧 PC 一直引用已死的
    // WebSocket 导致重连后音视频无法恢复
    std::vector<shared_ptr<rtc::PeerConnection>> pcs;
    std::vector<std::string> ids;
    {
      std::lock_guard<std::mutex> lk(pcMapMutex_);
      for (auto &kv : peerConnectionMap_) {
        pcs.push_back(kv.second);
        ids.push_back(kv.first);
      }
      peerConnectionMap_.clear();
    }
    {
      std::lock_guard<std::mutex> lk(dcMapMutex_);
      dataChannelMap_.clear();
    }
    for (auto &p : pcs) {
      if (p) p->close();
    }
    // 旧 PC 的异步回调会因 map 已清空而跳过清理，这里显式移除采集回调并
    // 暂停采集，避免断联后采集器空转；重连后新轨道 onOpen 会重新恢复
    if (video_capturer_) {
      for (auto &id : ids) video_capturer_->remove_track_callback(id);
      video_capturer_->pause_capture();
    }
    if (audio_capturer_) {
      for (auto &id : ids) audio_capturer_->remove_track_callback(id);
      audio_capturer_->pause_capture();
    }
    // 启动 WebSocket 自动重连
    this->startWsReconnect();
  });

  ws->onMessage([config, wws, this](auto data) {
    // 更新活动时间戳
    lastWsActivity_.store(
      std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()
      ).count()
    );

    // data holds either std::string or rtc::binary
    if (!std::holds_alternative<std::string>(data))
      return;

    json message = json::parse(std::get<std::string>(data));

    auto it = message.find("id");
    if (it == message.end())
      return;

    auto id = it->get<std::string>();

    it = message.find("type");
    if (it == message.end())
      return;

    auto type = it->get<std::string>();
    if (type == "ping") {
        return;
    }

    shared_ptr<rtc::PeerConnection> pc;
    bool need_create = false;
    {
      std::lock_guard<std::mutex> lk(pcMapMutex_);
      auto jt = peerConnectionMap_.find(id);
      if (jt != peerConnectionMap_.end()) {
        if (type == "offer") {
          std::cout << "Release old pc" << std::endl;
          jt->second->close();
          peerConnectionMap_.erase(id);
          need_create = true;
        } else {
          pc = jt->second;
        }
      } else if (type == "offer") {
        need_create = true;
      } else {
        return;
      }
    }
    std::string remoteSdp;
    if (type == "offer" || type == "answer") {
      remoteSdp = message["description"].get<std::string>();
    }

    // 先释放锁再创建新 PC，避免 createPeerConnection 内部加锁产生死锁
    if (need_create) {
      {
        std::lock_guard<std::mutex> lk(remoteCandidateMutex_);
        remoteCandidateKeys_.erase(id);
      }
      std::cout << "Answering to " + id << std::endl;
      std::string videoMid = type == "offer" ? findMediaMid(remoteSdp, "video") : "";
      std::string audioMid = type == "offer" ? findMediaMid(remoteSdp, "audio") : "";
      std::cout << "Using remote mids: video=" << videoMid
                << ", audio=" << audioMid << std::endl;
      pc = createPeerConnection(config, wws, id, videoMid, audioMid);
    }

    if (type == "offer" || type == "answer") {
      pc->setRemoteDescription(rtc::Description(remoteSdp, type));
    } else if (type == "candidate") {
      auto sdp = message["candidate"].get<std::string>();
      auto mid = message["mid"].get<std::string>();
      std::string key;
      if (!parseUsableRemoteCandidate(sdp, &key)) {
        std::cout << "Ignored ICE candidate (TCP/mDNS/RTCP/unknown): " << sdp
                  << std::endl;
        return;
      }
      std::lock_guard<std::mutex> lk(remoteCandidateMutex_);
      auto &keys = remoteCandidateKeys_[id];
      if (keys.size() >= kMaxRemoteCandidatesPerPeer) {
        std::cout << "Ignored ICE candidate: per-peer limit "
                  << kMaxRemoteCandidatesPerPeer << " reached (" << sdp << ")"
                  << std::endl;
        return;
      }
      if (!keys.insert(key).second) {
        std::cout << "Ignored duplicate ICE candidate: " << sdp << std::endl;
        return;
      }
      pc->addRemoteCandidate(rtc::Candidate(sdp, mid));
      std::cout << "Added remote ICE candidate (" << keys.size() << "/"
                << kMaxRemoteCandidatesPerPeer << "): " << sdp << std::endl;
    }
  });
}

void WebRTCPublisher::stop() {
  // 必须最先停止并 join 后台决策线程：它持有 video_capturer_ 裸指针，
  // 而本函数末尾会 delete video_capturer_ 并关闭编码器。
  stopAdaptiveController();

  // 停止 WebSocket 心跳线程
  stopWsHeartbeat();
  // 停止 WebSocket 重连线程
  stopWsReconnect();

  // 关闭所有PeerConnection以确保回调被清理
  {
    std::lock_guard<std::mutex> lk(pcMapMutex_);
    for (auto &pair : peerConnectionMap_) {
      if (pair.second) {
        pair.second->close();
      }
    }
    peerConnectionMap_.clear();
  }
  {
    std::lock_guard<std::mutex> lk(remoteCandidateMutex_);
    remoteCandidateKeys_.clear();
  }
  {
    std::lock_guard<std::mutex> lk(dcMapMutex_);
    dataChannelMap_.clear();
  }

  if (ws_) {
    ws_->close();
    ws_.reset();
  }

  // 等待一小段时间确保所有回调都已完成
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  if (video_capturer_ != nullptr) {
    video_capturer_->stop();
    delete video_capturer_;
    video_capturer_ = nullptr;
  }

  if (audio_capturer_ != nullptr) {
    audio_capturer_->stop();
    delete audio_capturer_;
    audio_capturer_ = nullptr;
  }

  if (audio_player_ != nullptr) {
    audio_player_->stop();
    delete audio_player_;
    audio_player_ = nullptr;
  }
}

void WebRTCPublisher::startWsReconnect() {
  // 如果已经在重连，不重复启动
  if (wsReconnectRunning_.exchange(true)) {
    std::cout << "WebSocket reconnect already running" << std::endl;
    return;
  }

  std::cout << "Starting WebSocket auto-reconnect..." << std::endl;

  // 创建重连线程
  wsReconnectThread_ = std::make_shared<std::thread>([this]() {
    std::atomic<bool> reconnecting(true); // 局部重连标志

    while (wsReconnectRunning_ && reconnecting) {
      try {
        // 创建新的 WebSocket
        auto newWs = std::make_shared<rtc::WebSocket>();

        // 使用 shared_ptr 管理 promise
        auto wsPromise = std::make_shared<std::promise<void>>();
        auto wsFuture = wsPromise->get_future();

        // 设置 WebSocket 回调和消息处理（使用封装的函数）
        setupWebSocketCallbacks(newWs, wsPromise);

        // 连接服务器 - 从配置文件读取
        std::string webSocketServer = config_->get("webSocketServer", "localhost");
        int webSocketPort = config_->getAsInt("webSocketPort", 8000);
        const std::string wsPrefix =
            webSocketServer.find("://") == std::string::npos ? "ws://" : "";
        const std::string url = wsPrefix + webSocketServer + ":" +
                              std::to_string(webSocketPort) + "/" + client_id_;

        std::cout << "Attempting to reconnect to: " << url << std::endl;
        newWs->open(url);

        // 等待连接成功
        if (wsFuture.wait_for(std::chrono::seconds(5)) == std::future_status::ready) {
          try {
            wsFuture.get(); // 尝试获取结果，如果有异常会抛出
            std::cout << "WebSocket reconnection successful!" << std::endl;
            // 连接成功，退出重连循环（但不停止线程）
            reconnecting = false;
          } catch (const std::exception &e) {
            std::cerr << "WebSocket reconnection failed: " << e.what() << std::endl;
            // 连接失败，继续循环重试
          }
        } else {
          std::cout << "WebSocket reconnection timeout, retrying in 3 seconds..." << std::endl;
        }

      } catch (const std::exception &e) {
        std::cerr << "WebSocket reconnect error: " << e.what() << std::endl;
      }

      // 等待 3 秒后重试
      std::this_thread::sleep_for(std::chrono::seconds(3));
    }

    // 重连线程退出时，重置全局标志
    wsReconnectRunning_ = false;
    std::cout << "WebSocket reconnect thread finished" << std::endl;
  });

  wsReconnectThread_->detach();
}

void WebRTCPublisher::stopWsReconnect() {
  // 设置标志让重连线程退出
  wsReconnectRunning_ = false;

  // 注意：线程会自动退出，不需要 join，因为使用的是 detach
  // 只需要重置智能指针
  if (wsReconnectThread_) {
    wsReconnectThread_.reset();
    std::cout << "WebSocket reconnect thread stopped" << std::endl;
  }
}

// WebSocket 心跳和超时检测
void WebRTCPublisher::startWsHeartbeat() {
  if (wsHeartbeatRunning_.exchange(true)) {
    std::cout << "WebSocket heartbeat already running" << std::endl;
    return;
  }

  std::cout << "Starting WebSocket heartbeat monitor..." << std::endl;

  wsHeartbeatThread_ = std::make_shared<std::thread>([this]() {
    while (wsHeartbeatRunning_) {
      try {
        auto now = std::chrono::duration_cast<std::chrono::seconds>(
          std::chrono::system_clock::now().time_since_epoch()
        ).count();

        auto last_activity = lastWsActivity_.load();
        auto elapsed = now - last_activity;

        if (elapsed >= WS_TIMEOUT_SECONDS) {
          std::cerr << "WebSocket connection timeout! No activity for " << elapsed
                    << " seconds" << std::endl;
          std::cerr << "Triggering reconnection..." << std::endl;

          // 关闭当前连接（如果还存在）
          if (ws_) {
            ws_.reset();
          }

          // 停止心跳线程本身，让重连过程重新启动心跳
          wsHeartbeatRunning_ = false;

          // 启动重连
          startWsReconnect();
          break;
        } else if (elapsed >= WS_HEARTBEAT_INTERVAL) {
          // 发送心跳包
          if (ws_) {
            try {
              json heartbeat = {
                {"id", client_id_},
                {"type", "ping"},
                {"timestamp", now}
              };
              ws_->send(heartbeat.dump());
              // 关键修复：发送成功即说明 socket 仍可用，必须刷新活动时间。
              // 旧实现只把"收到消息"算作活动，而服务端是纯中继——ping 能否回显
              // 取决于服务端 clients[id] 是否存在。一旦回显丢失（服务端 close
              // 竞态把注册删了），lastWsActivity_ 永不更新，就会每 10s 误判超时、
              // 重置 ws_ 进而把已建立的 PeerConnection/DataChannel 全部踢掉。
              lastWsActivity_.store(static_cast<uint64_t>(now));
              // std::cout << "Sent heartbeat, last activity: " << elapsed << "s ago" << std::endl;
            } catch (const std::exception &e) {
              std::cerr << "Failed to send heartbeat: " << e.what() << std::endl;
              // 停止心跳线程，让重连过程重新启动心跳
              wsHeartbeatRunning_ = false;
              // 发送失败，触发重连
              startWsReconnect();
              break;
            }
          }
        }

        // 每秒检查一次
        std::this_thread::sleep_for(std::chrono::seconds(1));
      } catch (const std::exception &e) {
        std::cerr << "Heartbeat monitor error: " << e.what() << std::endl;
      }
    }
  });

  wsHeartbeatThread_->detach();
}

void WebRTCPublisher::stopWsHeartbeat() {
  wsHeartbeatRunning_ = false;
  if (wsHeartbeatThread_ && wsHeartbeatThread_->joinable()) {
    std::cout << "Stopping WebSocket heartbeat thread..." << std::endl;
    wsHeartbeatThread_->join();
    wsHeartbeatThread_.reset();
    std::cout << "WebSocket heartbeat thread stopped" << std::endl;
  }
}