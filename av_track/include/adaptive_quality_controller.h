#ifndef ADAPTIVE_QUALITY_CONTROLLER_H
#define ADAPTIVE_QUALITY_CONTROLLER_H

#include "video_capturer.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

class NetworkQualityState;

// 弱网自适应配置。判据来自前端回传的 e2e_report（接收端真实统计）。
struct AdaptiveConfig {
  bool enabled = true;
  int sample_ms = 200;              // 异步线程只读采样周期(ms)
  int bad_window_percent = 30;      // 决策窗口内坏报告占比阈值(%)
  int good_samples_to_recover = 3;  // 连续多少个「有新报告且良好」窗口才回升一档
  int cooldown_ms = 5000;           // 换档冷却 / 启动与重配后的观察期(ms)
  int min_fps = 10;                 // 降档帧率下限
  int min_bitrate_kbps = 300;       // 降档码率下限
  int bad_loss_percent = 2;         // e2e packetLoss*100 达到该值判弱网(%)
  int bad_rtt_ms = 300;             // e2e rtt 达到该值判弱网(ms)
  int bad_jitter_ms = 150;          // e2e jitterBuffer 达到该值判弱网(ms)
  int bad_total_playback_ms = 200;  // totalPlayback / videoBuffer 达到该值判弱网(ms)
  int min_fps_ratio_percent = 70;   // 接收端 fps 低于目标帧率该比例判弱网(%)
  int bad_frame_drop_delta = 2;     // 相邻报告间丢帧增量达到该值判弱网(帧)
  int feedback_timeout_ms = 7000;   // 上报周期 5s，允许丢一次
  bool no_feedback_as_bad = true;   // 收不到前端上报时判弱网
  int no_feedback_max_level = 2;    // 无反馈时最多降到第几档，避免最低画质卡死
};

/**
 * 弱网自动降画质控制器。
 *
 * 唯一的后台线程周期读取前端 e2e_report 快照并判定，采集/解码/滤镜/编码/发送
 * 五个流水线线程零改动；档位变化统一调用既有 VideoCapturer::reconfigure() 下发。
 *
 * 前端每 5s 上报一次，因此用 report_count 去重：一份报告只参与一次判定，
 * 回升要求连续 N 个「有新报告且良好」的窗口，避免旧报告被重复计数把档位推满。
 */
class AdaptiveQualityController {
public:
  AdaptiveQualityController(VideoCapturer *capturer, AdaptiveConfig cfg,
                            QualityBaseline baseline,
                            std::shared_ptr<NetworkQualityState> quality);
  ~AdaptiveQualityController();

  AdaptiveQualityController(const AdaptiveQualityController &) = delete;
  AdaptiveQualityController &operator=(const AdaptiveQualityController &) = delete;

  void start();
  void stop();

  void onManualConfig(const QualityBaseline &b,
                      const std::string &format = "-1");

  int currentLevel() const; // 0 = 满档

private:
  void decisionLoop();
  void sampleAndDecide(int64_t now_ms);
  void applyLevel(int level, int64_t now_ms, const std::string &format,
                  bool force);
  QualityBaseline paramsForLevel(int level) const;
  void resetWindow(int64_t now_ms);
  static int64_t nowMs();

  inline static constexpr int kDecisionWindowMs = 2000;
  inline static constexpr int kLevelCount = 5;
  inline static constexpr double kLevelScales[kLevelCount] = {
      1.00, 0.70, 0.50, 0.35, 0.25};

  VideoCapturer *capturer_;
  std::shared_ptr<NetworkQualityState> quality_;
  AdaptiveConfig cfg_;

  mutable std::mutex adapt_mutex_;
  QualityBaseline baseline_;
  QualityBaseline last_applied_;
  int level_ = 0;

  int window_samples_ = 0;   // 窗口内收到的新报告数
  int window_high_ = 0;      // 其中判坏的报告数
  double peak_loss_percent_ = 0.0;
  double peak_rtt_ms_ = 0.0;
  double peak_jitter_ms_ = 0.0;
  double peak_total_playback_ms_ = 0.0;
  double last_loss_percent_ = 0.0;
  double last_rtt_ms_ = 0.0;
  double last_jitter_ms_ = 0.0;
  double last_total_playback_ms_ = 0.0;
  double last_video_buffer_ms_ = 0.0;
  double last_fps_ = 0.0;
  uint64_t last_frame_drop_delta_ = 0;
  uint64_t last_seen_report_count_ = 0; // 跨窗口保留，只随新报告推进
  int64_t window_start_ms_ = 0;
  int64_t suppress_until_ms_ = 0;
  int good_windows_ = 0;
  int summary_counter_ = 0;

  std::atomic<bool> running_{false};
  std::mutex stop_mutex_;
  std::condition_variable stop_cv_;
  std::thread thread_;
};

#endif // ADAPTIVE_QUALITY_CONTROLLER_H
