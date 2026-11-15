#include "adaptive_quality_controller.h"
#include "network_quality.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>

namespace {
constexpr int64_t kMaxBitrateBps = 20000000LL;        // 20 Mbps 输入上限
constexpr int64_t kMinBaselineBitrateBps = 100000LL;  // 基线码率下限
constexpr int kMaxFps = 60;
constexpr int kMaxDimension = 4096;
} // namespace

int64_t AdaptiveQualityController::nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

AdaptiveQualityController::AdaptiveQualityController(
    VideoCapturer *capturer, AdaptiveConfig cfg, QualityBaseline baseline,
    std::shared_ptr<NetworkQualityState> quality)
    : capturer_(capturer), quality_(std::move(quality)), cfg_(cfg),
      baseline_(baseline) {
  // 配置夹紧：异常值不得导致忙等、永不降档或资源耗尽。
  cfg_.sample_ms = std::clamp(cfg_.sample_ms, 50, 1000);
  cfg_.bad_window_percent = std::clamp(cfg_.bad_window_percent, 1, 100);
  cfg_.bad_loss_percent = std::clamp(cfg_.bad_loss_percent, 1, 100);
  cfg_.bad_rtt_ms = std::clamp(cfg_.bad_rtt_ms, 50, 5000);
  cfg_.bad_jitter_ms = std::clamp(cfg_.bad_jitter_ms, 10, 2000);
  cfg_.bad_total_playback_ms =
      std::clamp(cfg_.bad_total_playback_ms, 20, 5000);
  cfg_.min_fps_ratio_percent =
      std::clamp(cfg_.min_fps_ratio_percent, 10, 100);
  cfg_.bad_frame_drop_delta = std::clamp(cfg_.bad_frame_drop_delta, 0, 1000);
  cfg_.feedback_timeout_ms = std::clamp(cfg_.feedback_timeout_ms, 1000, 60000);
  cfg_.no_feedback_max_level =
      std::clamp(cfg_.no_feedback_max_level, 0, kLevelCount - 1);
  cfg_.good_samples_to_recover =
      std::clamp(cfg_.good_samples_to_recover, 1, 20);
  cfg_.cooldown_ms = std::clamp(cfg_.cooldown_ms, 1000, 60000);
  cfg_.min_fps = std::clamp(cfg_.min_fps, 1, kMaxFps);
  cfg_.min_bitrate_kbps = std::clamp(cfg_.min_bitrate_kbps, 50, 20000);

  baseline_.width = std::clamp(baseline_.width & ~1, 16, kMaxDimension);
  baseline_.height = std::clamp(baseline_.height & ~1, 16, kMaxDimension);
  baseline_.fps = std::clamp(baseline_.fps, 1, kMaxFps);
  // 0 表示"编码器尚未 open、码率未知"，保留标记留给 start() 用只读 getter 补齐；
  // 不能钳成默认下限，否则会把自动码率误当成 100kbps。
  if (baseline_.bitrate_bps > 0) {
    baseline_.bitrate_bps = std::clamp<int64_t>(
        baseline_.bitrate_bps, kMinBaselineBitrateBps, kMaxBitrateBps);
  }
  last_applied_ = baseline_;
}

AdaptiveQualityController::~AdaptiveQualityController() { stop(); }

int AdaptiveQualityController::currentLevel() const {
  std::lock_guard<std::mutex> lock(adapt_mutex_);
  return level_;
}

void AdaptiveQualityController::start() {
  if (!cfg_.enabled || capturer_ == nullptr || running_.exchange(true)) {
    return;
  }

  QualityBaseline start_base;
  {
    std::lock_guard<std::mutex> lock(adapt_mutex_);
    // 构造时编码器可能尚未 open（bitrate 未知），启动前用只读 getter 补齐基线。
    if (baseline_.bitrate_bps <= 0) {
      baseline_ = capturer_->get_quality_baseline();
      baseline_.width = std::clamp(baseline_.width & ~1, 16, kMaxDimension);
      baseline_.height = std::clamp(baseline_.height & ~1, 16, kMaxDimension);
      baseline_.fps = std::clamp(baseline_.fps, 1, kMaxFps);
      baseline_.bitrate_bps = std::clamp<int64_t>(
          baseline_.bitrate_bps, kMinBaselineBitrateBps, kMaxBitrateBps);
      last_applied_ = baseline_;
    }
    int64_t now = nowMs();
    resetWindow(now);
    // 启动观察期：等首个前端 e2e_report 到达（上报周期 5s），避免开局误判。
    suppress_until_ms_ = now + cfg_.cooldown_ms;
    start_base = baseline_;
  }

  thread_ = std::thread(&AdaptiveQualityController::decisionLoop, this);
  std::cout << "[ADAPT] controller started (e2e_report): sample="
            << cfg_.sample_ms << "ms window=" << kDecisionWindowMs
            << "ms loss>=" << cfg_.bad_loss_percent << "% rtt>="
            << cfg_.bad_rtt_ms << "ms jb>=" << cfg_.bad_jitter_ms
            << "ms playback>=" << cfg_.bad_total_playback_ms
            << "ms fps<" << cfg_.min_fps_ratio_percent << "%target"
            << " drop>=" << cfg_.bad_frame_drop_delta
            << " feedback_timeout=" << cfg_.feedback_timeout_ms
            << "ms no_feedback_bad=" << (cfg_.no_feedback_as_bad ? 1 : 0)
            << " bad_window>=" << cfg_.bad_window_percent
            << "% cooldown=" << cfg_.cooldown_ms
            << "ms baseline=" << start_base.width << "x" << start_base.height
            << "@" << start_base.fps << "fps "
            << start_base.bitrate_bps / 1000 << "kbps" << std::endl;
}

void AdaptiveQualityController::stop() {
  {
    std::lock_guard<std::mutex> lock(stop_mutex_);
    running_.store(false);
  }
  // 唤醒 wait_for，保证 stop 在毫秒级返回而不是等一个完整采样周期。
  stop_cv_.notify_all();
  if (thread_.joinable()) {
    thread_.join();
  }
}

void AdaptiveQualityController::decisionLoop() {
  while (running_.load()) {
    {
      std::unique_lock<std::mutex> lock(stop_mutex_);
      if (stop_cv_.wait_for(lock,
                            std::chrono::milliseconds(cfg_.sample_ms),
                            [this] { return !running_.load(); })) {
        break;
      }
    }
    if (!running_.load()) {
      break;
    }
    try {
      sampleAndDecide(nowMs());
    } catch (const std::exception &e) {
      std::cerr << "[ADAPT] sampling error: " << e.what() << std::endl;
    }
  }
  std::cout << "[ADAPT] controller stopped" << std::endl;
}

void AdaptiveQualityController::resetWindow(int64_t now_ms) {
  window_samples_ = 0;
  window_high_ = 0;
  peak_loss_percent_ = 0.0;
  peak_rtt_ms_ = 0.0;
  peak_jitter_ms_ = 0.0;
  peak_total_playback_ms_ = 0.0;
  last_loss_percent_ = 0.0;
  last_rtt_ms_ = 0.0;
  last_jitter_ms_ = 0.0;
  last_total_playback_ms_ = 0.0;
  last_video_buffer_ms_ = 0.0;
  last_fps_ = 0.0;
  last_frame_drop_delta_ = 0;
  // last_seen_report_count_ 跨窗口保留：一份报告只判定一次。
  window_start_ms_ = now_ms;
}

void AdaptiveQualityController::sampleAndDecide(int64_t now_ms) {
  std::lock_guard<std::mutex> lock(adapt_mutex_);

  // 无观看端 / 暂停 / 未启动 / UDP 流模式：不采样、不累计，清窗口避免旧样本污染。
  if (!capturer_->is_adaptation_active() || !quality_) {
    resetWindow(now_ms);
    return;
  }

  const NetworkQualitySnapshot q = quality_->snapshot();
  const bool fresh_now =
      q.last_report_ms > 0 &&
      (now_ms - q.last_report_ms) <= cfg_.feedback_timeout_ms;

  // 启动观察期 / 换档冷却：期间不采样、不判定，也不推进 report_count，
  // 让冷却结束后到达的首份报告能立刻参与判定。
  if (now_ms < suppress_until_ms_) {
    if (++summary_counter_ % 10 == 0) {
      std::cout << "[ADAPT] suppressed (grace/cooldown) level=" << level_
                << " reports=" << q.report_count
                << " age=" << (q.last_report_ms > 0
                                   ? (now_ms - q.last_report_ms)
                                   : -1)
                << "ms" << std::endl;
    }
    return;
  }

  // 前端每 5s 上报一次：只对「新报告」做一次判定，避免同一份旧报告
  // 在多个 200ms 采样里被重复计数，把连续好窗口凑满而一路升档。
  // fps 判据必须相对「当前档位应有的帧率」：降档后我们会主动把编码帧率
  // 调到 10~21fps，若仍拿满档 30fps 当基准，前端上报的 10fps 会被判成
  // 弱网 → 保持低档 → 永远升不回来（自锁）。
  const int expected_fps = paramsForLevel(level_).fps;
  const bool fps_bad =
      q.fps > 0.0 && expected_fps > 0 &&
      (q.fps * 100.0 <
       static_cast<double>(expected_fps) * cfg_.min_fps_ratio_percent);
  // 基于最近一份报告判断当前链路是否差。回升也以此为准，避免
  // 「旧报告仍新鲜但内容已变差」时在两次上报之间误把档位升回去。
  const bool current_bad =
      (q.loss_percent >= cfg_.bad_loss_percent) ||
      (q.rtt_ms >= cfg_.bad_rtt_ms) ||
      (q.jitter_buffer_ms >= cfg_.bad_jitter_ms) ||
      (q.total_playback_ms >= cfg_.bad_total_playback_ms) ||
      (q.video_buffer_ms >= cfg_.bad_total_playback_ms) || fps_bad ||
      (q.frame_drop_delta >=
       static_cast<uint64_t>(cfg_.bad_frame_drop_delta));

  const bool has_new_report = q.report_count > last_seen_report_count_;
  if (has_new_report) {
    last_seen_report_count_ = q.report_count;
    ++window_samples_;
    if (current_bad) {
      ++window_high_;
    }

    peak_loss_percent_ = std::max(peak_loss_percent_, q.loss_percent);
    peak_rtt_ms_ = std::max(peak_rtt_ms_, q.rtt_ms);
    peak_jitter_ms_ = std::max(peak_jitter_ms_, q.jitter_buffer_ms);
    peak_total_playback_ms_ =
        std::max(peak_total_playback_ms_, q.total_playback_ms);
    last_loss_percent_ = q.loss_percent;
    last_rtt_ms_ = q.rtt_ms;
    last_jitter_ms_ = q.jitter_buffer_ms;
    last_total_playback_ms_ = q.total_playback_ms;
    last_video_buffer_ms_ = q.video_buffer_ms;
    last_fps_ = q.fps;
    last_frame_drop_delta_ = q.frame_drop_delta;
  }

  if (now_ms - window_start_ms_ < kDecisionWindowMs) {
    return;
  }

  const int bad_percent = window_samples_ > 0
                              ? window_high_ * 100 / window_samples_
                              : 0;
  const int high = window_high_;
  const int samples = window_samples_;
  const double peak_loss = peak_loss_percent_;
  const double peak_rtt = peak_rtt_ms_;
  const double peak_jitter = peak_jitter_ms_;
  const double peak_playback = peak_total_playback_ms_;
  const double loss = last_loss_percent_;
  const double rtt = last_rtt_ms_;
  const double jitter = last_jitter_ms_;
  const double playback = last_total_playback_ms_;
  const double video_buffer = last_video_buffer_ms_;
  const double fps = last_fps_;
  const uint64_t drop_delta = last_frame_drop_delta_;
  const int64_t feedback_age =
      q.last_report_ms > 0 ? (now_ms - q.last_report_ms) : -1;
  const uint64_t reports = q.report_count;

  // 上报断流直接判坏（受 no_feedback_max_level 封顶）；否则按窗口内
  // 新报告的坏占比判定。窗口内没有新报告且旧报告仍新鲜时保持档位。
  const bool bad =
      (!fresh_now && cfg_.no_feedback_as_bad &&
       level_ < cfg_.no_feedback_max_level) ||
      (samples > 0 && bad_percent >= cfg_.bad_window_percent);
  resetWindow(now_ms);

  const int old_level = level_;
  if (bad) {
    good_windows_ = 0;
    if (level_ < kLevelCount - 1) {
      ++level_; // 降档快：一次坏报告即降一档
    }
  } else if (!fresh_now && level_ > cfg_.no_feedback_max_level) {
    // 反馈断了但档位被降得过深：逐步回到安全档，避免长期卡死。
    good_windows_ = 0;
    --level_;
  } else if (level_ > 0 && fresh_now && !current_bad) {
    // 最近一份报告良好就累计好窗口，不再要求窗口内恰好有新报告：
    // 前端 5s 上报一次、决策窗口 2s，若要求「窗口内必须有新报告」，
    // 多数窗口会被跳过，连续好窗口永远攒不满，档位降下去就升不回来。
    if (++good_windows_ >= cfg_.good_samples_to_recover) {
      good_windows_ = 0;
      --level_; // 回升慢：连续 N 个好窗口才升一档
    }
  } else {
    good_windows_ = 0;
  }

  if (level_ != old_level) {
    applyLevel(level_, now_ms, "-1", false);
  } else if (++summary_counter_ % 10 == 0) {
    std::cout << "[ADAPT] level=" << level_
              << " state=" << (bad ? "bad" : "good")
              << " loss=" << loss << "%(peak " << peak_loss << ")"
              << " rtt=" << rtt << "ms(peak " << peak_rtt << ")"
              << " jb=" << jitter << "ms(peak " << peak_jitter << ")"
              << " playback=" << playback << "ms(peak " << peak_playback
              << ") vb=" << video_buffer << "ms fps=" << fps << "/"
              << expected_fps << " drop=" << drop_delta
              << " reports=" << reports << " age=" << feedback_age << "ms"
              << " bad=" << high << "/" << samples
              << " good=" << good_windows_
              << " seen=" << last_seen_report_count_ << std::endl;
  }
}

QualityBaseline
AdaptiveQualityController::paramsForLevel(int level) const {
  // 满档精确恢复用户设定值，不做量化，避免把 1920x1080 变成 1920x1072。
  if (level <= 0) {
    return baseline_;
  }
  const double scale = kLevelScales[std::min(level, kLevelCount - 1)];
  QualityBaseline p = baseline_;

  // 像素数与码率同向缩放：分辨率按 sqrt(scale)，保持宽高比。
  const double rs = std::sqrt(scale);
  int w = static_cast<int>(baseline_.width * rs);
  int h = static_cast<int>(baseline_.height * rs);
  // 16 对齐（同时满足偶数要求），且不超过采集/基线尺寸（禁止上采样）。
  w = std::max(16, (w / 16) * 16);
  h = std::max(16, (h / 16) * 16);
  p.width = std::max(16, std::min(w, baseline_.width & ~1) & ~1);
  p.height = std::max(16, std::min(h, baseline_.height & ~1) & ~1);

  p.fps = std::clamp(static_cast<int>(std::lround(baseline_.fps * scale)),
                     cfg_.min_fps, kMaxFps);
  const int64_t min_bps =
      static_cast<int64_t>(cfg_.min_bitrate_kbps) * 1000LL;
  p.bitrate_bps = std::clamp<int64_t>(
      static_cast<int64_t>(baseline_.bitrate_bps * scale), min_bps,
      kMaxBitrateBps);
  return p;
}

void AdaptiveQualityController::applyLevel(int level, int64_t now_ms,
                                           const std::string &format,
                                           bool force) {
  const QualityBaseline p = paramsForLevel(level);
  // reconfigure() 在参数无变化时会静默 return；主动去重可省掉一次无意义的
  // pause/清队列/重开编码器。
  if (!force && p.width == last_applied_.width &&
      p.height == last_applied_.height && p.fps == last_applied_.fps &&
      p.bitrate_bps == last_applied_.bitrate_bps) {
    return;
  }

  const std::string resolution =
      std::to_string(p.width) + "x" + std::to_string(p.height);
  // 此处只持有 adapt_mutex_，不持有 config_mutex_/encoder_mutex_/filter_mutex_
  // 或任何队列锁，避免与 reconfigure() 内部的锁顺序形成 AB-BA 死锁。
  // bitrate 显式传值以同步 VideoCapturer::last_bitrate_，format 沿用入参。
  capturer_->reconfigure(resolution, p.fps,
                         static_cast<int>(p.bitrate_bps), format);

  last_applied_ = p;
  suppress_until_ms_ = now_ms + cfg_.cooldown_ms;
  resetWindow(now_ms);
  good_windows_ = 0;
  std::cout << "[ADAPT] level=" << level
            << " scale=" << kLevelScales[level] << " -> " << resolution << "@"
            << p.fps << "fps " << p.bitrate_bps / 1000 << "kbps" << std::endl;
}

void AdaptiveQualityController::onManualConfig(const QualityBaseline &b,
                                               const std::string &format) {
  std::lock_guard<std::mutex> lock(adapt_mutex_);
  QualityBaseline nb = b;
  nb.width = std::clamp(nb.width & ~1, 16, kMaxDimension);
  nb.height = std::clamp(nb.height & ~1, 16, kMaxDimension);
  nb.fps = std::clamp(nb.fps, 1, kMaxFps);
  nb.bitrate_bps = std::clamp<int64_t>(
      nb.bitrate_bps, kMinBaselineBitrateBps, kMaxBitrateBps);

  // 手动下发的具体数值成为新的满档基线，档位归零并重新进入观察期。
  baseline_ = nb;
  level_ = 0;
  good_windows_ = 0;
  const int64_t now = nowMs();
  suppress_until_ms_ = now + cfg_.cooldown_ms;
  resetWindow(now);
  std::cout << "[ADAPT] manual config: baseline=" << nb.width << "x"
            << nb.height << "@" << nb.fps << "fps "
            << nb.bitrate_bps / 1000 << "kbps, level reset to 0" << std::endl;

  // 强制下发：与原有 video_config 行为一致，即使参数与上次相同也走一次
  // reconfigure；同时保证降档后的低画质不会被保留下来。
  applyLevel(0, now, format, true);
}
