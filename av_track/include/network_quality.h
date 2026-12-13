#ifndef NETWORK_QUALITY_H
#define NETWORK_QUALITY_H

#include <cstdint>
#include <mutex>

// 前端通过 DataChannel 回传的 e2e_report 快照（接收端真实统计）。
// 由 libdatachannel 工作线程写、自适应控制器线程只读。
struct NetworkQualitySnapshot {
  double loss_percent = 0.0;      // packetLoss * 100，最近窗口丢包率
  double rtt_ms = 0.0;            // WebRTC stats 的 currentRoundTripTime (ms)
  double jitter_buffer_ms = 0.0;  // jitterBuffer (ms)
  double video_buffer_ms = 0.0;   // videoBuffer (ms)，live 流常为 0
  double total_playback_ms = 0.0; // totalPlayback (ms)：JB + VBuf + Decode
  double decode_ms = 0.0;         // decode (ms)
  double fps = 0.0;               // 接收端实际解码/渲染帧率
  uint64_t frames_decoded = 0;    // 累计解码帧数
  uint64_t frames_dropped = 0;    // 累计丢帧数
  uint64_t frame_drop_delta = 0;  // 相对上一份报告的丢帧增量
  double frame_drop_rate = 0.0;   // 窗口内丢帧 / (丢帧 + 解码)
  int64_t last_report_ms = 0;     // 最近一次 e2e_report 的 steady 时刻，0 = 从未收到
  uint64_t report_count = 0;      // 累计收到报告数，用于一份报告只判定一次
};

class NetworkQualityState {
public:
  NetworkQualitySnapshot snapshot() const;
  // 写入一份前端回传的接收端指标；无效/非有限值会被过滤成 0。
  void updateFromE2e(double loss_percent, double rtt_ms,
                     double jitter_buffer_ms, double video_buffer_ms,
                     double total_playback_ms, double decode_ms, double fps,
                     uint64_t frames_decoded, uint64_t frames_dropped);

private:
  mutable std::mutex mutex_;
  NetworkQualitySnapshot data_;
};

#endif // NETWORK_QUALITY_H
