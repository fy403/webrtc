#include "network_quality.h"

#include <chrono>
#include <cmath>

namespace {
int64_t steadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

double sanitize(double value) {
  if (!std::isfinite(value) || value < 0.0 || value > 100000.0) {
    return 0.0;
  }
  return value;
}
} // namespace

NetworkQualitySnapshot NetworkQualityState::snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return data_;
}

void NetworkQualityState::updateFromE2e(double loss_percent, double rtt_ms,
                                        double jitter_buffer_ms,
                                        double video_buffer_ms,
                                        double total_playback_ms,
                                        double decode_ms, double fps,
                                        uint64_t frames_decoded,
                                        uint64_t frames_dropped) {
  std::lock_guard<std::mutex> lock(mutex_);

  // 累计值做差分。首份报告没有基线，增量记 0，避免把历史累计值当成弱网事件。
  uint64_t dropped_delta = 0;
  uint64_t decoded_delta = 0;
  if (data_.report_count > 0) {
    if (frames_dropped >= data_.frames_dropped) {
      dropped_delta = frames_dropped - data_.frames_dropped;
    }
    if (frames_decoded >= data_.frames_decoded) {
      decoded_delta = frames_decoded - data_.frames_decoded;
    }
  }
  const uint64_t total = dropped_delta + decoded_delta;
  data_.frame_drop_delta = dropped_delta;
  data_.frame_drop_rate =
      total > 0 ? static_cast<double>(dropped_delta) / total : 0.0;
  data_.frames_decoded = frames_decoded;
  data_.frames_dropped = frames_dropped;

  data_.loss_percent = sanitize(loss_percent);
  data_.rtt_ms = sanitize(rtt_ms);
  data_.jitter_buffer_ms = sanitize(jitter_buffer_ms);
  data_.video_buffer_ms = sanitize(video_buffer_ms);
  data_.total_playback_ms = sanitize(total_playback_ms);
  data_.decode_ms = sanitize(decode_ms);
  data_.fps = sanitize(fps);
  data_.last_report_ms = steadyMs();
  ++data_.report_count;
}
