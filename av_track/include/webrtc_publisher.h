#ifndef WEBRTC_PUBLISHER_H
#define WEBRTC_PUBLISHER_H

#include <memory>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <thread>
#include <atomic>

#include "audio_capturer.h"
#include "audio_player.h"
#include "nlohmann/json.hpp"
#include "rtc/rtc.hpp"
#include "video_capturer.h"
#include "config_parser.h"

using std::shared_ptr;
using std::weak_ptr;

using nlohmann::json;

std::string randomId(size_t length);

class AdaptiveQualityController;
class NetworkQualityState;

class WebRTCPublisher {
public:
  WebRTCPublisher(const std::string &client_id, Config *config);
  ~WebRTCPublisher();
  
  void start();
  void stop();

  VideoCapturer *video_capturer_ = nullptr;
  AudioCapturer *audio_capturer_ = nullptr;
  AudioPlayer *audio_player_ = nullptr;

  // 获取 PeerConnection 映射
  const std::unordered_map<std::string, shared_ptr<rtc::PeerConnection>>& getPeerConnectionMap() const {
    return peerConnectionMap_;
  }

  // 获取 DataChannel 映射
  const std::unordered_map<std::string, std::shared_ptr<rtc::DataChannel>>& getDataChannelMap() const {
    return dataChannelMap_;
  }

private:
  // ====== 弱网自适应（后台异步统计，不侵入采集/编码/发送流水线）======
  std::unique_ptr<AdaptiveQualityController> adaptiveController_;
  std::shared_ptr<NetworkQualityState> networkQuality_; // 对端 RTCP 反馈（多 peer 共享）
  QualityBaseline manualBaseline_{}; // 启动/手动下发的满档基线
  std::atomic<bool> adaptiveEnabled_{false};
  std::atomic<bool> adaptiveStopped_{false}; // stop 开始后不再触碰 video_capturer_
  void startAdaptiveController();
  void stopAdaptiveController();

  std::string client_id_;
  Config *config_;
  std::shared_ptr<rtc::WebSocket> ws_;

  // 全局状态管理
  std::string localId_;
  std::unordered_map<std::string, shared_ptr<rtc::PeerConnection>> peerConnectionMap_;
  std::unordered_map<std::string, std::shared_ptr<rtc::DataChannel>> dataChannelMap_;

  // 保护 peerConnectionMap_ / dataChannelMap_ 的并发访问
  // （信令线程的 onMessage 与 libdatachannel 工作线程的回调会同时访问）
  mutable std::mutex pcMapMutex_;
  mutable std::mutex dcMapMutex_;

  // 每个 peer 已加入的远端 ICE 候选 key(addr:port)，去重并硬性限量。
  // libjuice 每个 description 最多 20 个候选，塞满后 peer-reflexive 候选无法加入，
  // 会导致 ICE failed。这里的计数必须在重建 PC 时清零。
  std::unordered_map<std::string, std::unordered_set<std::string>> remoteCandidateKeys_;
  std::mutex remoteCandidateMutex_;

  // 重连状态管理
  std::unordered_map<std::string, std::shared_ptr<std::thread>> reconnectThreads_;
  std::mutex reconnectMutex_;

  // WebSocket 重连相关
  std::shared_ptr<std::thread> wsReconnectThread_;
  std::atomic<bool> wsReconnectRunning_{false};

  // WebSocket 心跳和超时检测
  std::shared_ptr<std::thread> wsHeartbeatThread_;
  std::atomic<bool> wsHeartbeatRunning_{false};
  std::atomic<uint64_t> lastWsActivity_{0};
  static constexpr uint64_t WS_HEARTBEAT_INTERVAL = 3;    // 心跳间隔（秒）
  static constexpr uint64_t WS_TIMEOUT_SECONDS = 10;      // 超时阈值（秒）

  // WebSocket 自动重连
  void startWsReconnect();
  void stopWsReconnect();

  // WebSocket 心跳和超时检测
  void startWsHeartbeat();
  void stopWsHeartbeat();

  // WebSocket 设置和消息处理（封装以供重连复用）
  void setupWebSocketCallbacks(std::shared_ptr<rtc::WebSocket> ws, std::shared_ptr<std::promise<void>> wsPromise);
  rtc::Configuration createIceConfig();

  // 创建并设置 PeerConnection
  shared_ptr<rtc::PeerConnection> createPeerConnection(
      const rtc::Configuration &config,
      weak_ptr<rtc::WebSocket> wws,
      const std::string &id,
      const std::string &videoMid = "",
      const std::string &audioMid = "");
};

#endif // WEBRTC_PUBLISHER_H
