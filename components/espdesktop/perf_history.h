#pragma once

// Performance history (fork add-on, phase P7): the last 30 samples (60 s at the
// companion's 2 s cadence) of CPU %, GPU %, memory % and the network rate, for
// the performance widget and the "This PC" sheet's graphs.
//
// Filled on the main loop (perf_history_feed.cpp) whenever a stock
// `system_metrics` message (every companion: macOS, Windows, Linux) or an
// `info.perf` sample (Linux companion) arrives, whether or not anything shows
// it. Plain uint8_t / uint16_t arrays: about 160 bytes.
//
// Rules (host tested in tests/firmware/perf_history_test.cpp):
//   - One sample per `system_metrics` message: CPU and memory from it (the stat
//     cards show the same numbers), GPU and the download rate from the latest
//     info.perf data when the store has some. Without system_metrics for 5 s an
//     info.perf sample is taken on its own (CPU, memory from its MiB figures).
//   - Network: info.perf's download rate when known, else system_metrics'
//     total throughput (in + out); `network_is_download()` says which one the
//     newest sample holds. KB/s, clamped to 65534 (64 MB/s) in the history; the
//     live value for the label comes from the store.
//   - A value that is unknown in a sample is a gap (the graph leaves it out).
//   - Cleared when no sample arrived for 10 s (the companion is away).
//   - The network graph is scaled to its own recent maximum (plus an eighth of
//     headroom, at least 16 KB/s); the percentages to 100.
//
// No LVGL and no ESPHome here.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace espdesktop::perf_history {

inline constexpr size_t SAMPLES = 30;
inline constexpr uint8_t NO_PERCENT = 0xFF;
inline constexpr uint16_t NO_RATE = 0xFFFF;
inline constexpr uint16_t RATE_MAX = 0xFFFE;
inline constexpr uint16_t NO_VALUE = 0xFFFF;  // what value() returns for a gap
inline constexpr uint32_t CLEAR_AFTER_MS = 10000;
inline constexpr uint32_t METRICS_SILENCE_MS = 5000;
inline constexpr uint32_t NETWORK_SCALE_FLOOR = 16;  // KB/s

enum class Series : uint8_t { CPU, GPU, MEMORY, NETWORK };
inline constexpr size_t SERIES_COUNT = 4;

struct Sample {
  uint8_t cpu{NO_PERCENT};
  uint8_t gpu{NO_PERCENT};
  uint8_t memory{NO_PERCENT};
  uint16_t network{NO_RATE};  // KB/s
};

// 0..100 from a float percentage; NO_PERCENT when not finite or out of range.
inline uint8_t percent_from(float value) {
  if (!std::isfinite(value) || value < 0.0f || value > 100.5f) return NO_PERCENT;
  const long rounded = std::lround(value);
  return static_cast<uint8_t>(rounded > 100 ? 100 : rounded);
}

inline uint8_t percent_from(uint32_t value, uint32_t unknown) {
  if (value == unknown) return NO_PERCENT;
  return static_cast<uint8_t>(value > 100 ? 100 : value);
}

inline uint16_t rate_from(float kbps) {
  if (!std::isfinite(kbps) || kbps < 0.0f) return NO_RATE;
  if (kbps >= static_cast<float>(RATE_MAX)) return RATE_MAX;
  return static_cast<uint16_t>(std::lround(kbps));
}

inline uint16_t rate_from(uint32_t kbps, uint32_t unknown) {
  if (kbps == unknown) return NO_RATE;
  return static_cast<uint16_t>(kbps >= RATE_MAX ? RATE_MAX : kbps);
}

// Memory in use as a percentage of the installed memory (MiB figures).
inline uint8_t memory_percent(uint32_t used_mb, uint32_t total_mb, uint32_t unknown) {
  if (used_mb == unknown || total_mb == unknown || total_mb == 0) return NO_PERCENT;
  const uint64_t percent = (static_cast<uint64_t>(used_mb) * 100u + total_mb / 2u) / total_mb;
  return static_cast<uint8_t>(percent > 100 ? 100 : percent);
}

class History {
 public:
  void clear() {
    if (count_ == 0) return;
    count_ = 0;
    head_ = 0;
    bump();
  }

  void push(const Sample &sample, bool network_is_download) {
    cpu_[head_] = sample.cpu;
    gpu_[head_] = sample.gpu;
    memory_[head_] = sample.memory;
    network_[head_] = sample.network;
    head_ = static_cast<uint8_t>((head_ + 1) % SAMPLES);
    if (count_ < SAMPLES) ++count_;
    network_is_download_ = network_is_download;
    bump();
  }

  size_t count() const { return count_; }
  // Changes with every push and clear (never 0 after the first change).
  uint32_t revision() const { return revision_; }
  bool network_is_download() const { return network_is_download_; }

  // `index` 0 is the oldest sample, count() - 1 the newest. NO_VALUE for a gap
  // or an index past the end.
  uint16_t value(Series series, size_t index) const {
    if (index >= count_) return NO_VALUE;
    const size_t slot = (head_ + SAMPLES - count_ + index) % SAMPLES;
    switch (series) {
      case Series::CPU: return cpu_[slot] == NO_PERCENT ? NO_VALUE : cpu_[slot];
      case Series::GPU: return gpu_[slot] == NO_PERCENT ? NO_VALUE : gpu_[slot];
      case Series::MEMORY: return memory_[slot] == NO_PERCENT ? NO_VALUE : memory_[slot];
      case Series::NETWORK: return network_[slot];
    }
    return NO_VALUE;
  }

  uint16_t latest(Series series) const { return count_ ? value(series, count_ - 1) : NO_VALUE; }

  // True when at least one sample holds a value of the series.
  bool has_any(Series series) const {
    for (size_t i = 0; i < count_; ++i)
      if (value(series, i) != NO_VALUE) return true;
    return false;
  }

  // The value the top of a graph stands for: 100 for the percentages; the
  // network's recent maximum plus an eighth, at least NETWORK_SCALE_FLOOR.
  uint32_t scale_max(Series series) const {
    if (series != Series::NETWORK) return 100;
    uint32_t peak = 0;
    for (size_t i = 0; i < count_; ++i) {
      const uint16_t v = value(series, i);
      if (v != NO_VALUE && v > peak) peak = v;
    }
    const uint32_t scaled = peak + peak / 8;
    return scaled < NETWORK_SCALE_FLOOR ? NETWORK_SCALE_FLOOR : scaled;
  }

 private:
  void bump() {
    if (++revision_ == 0) revision_ = 1;
  }

  uint8_t cpu_[SAMPLES]{};
  uint8_t gpu_[SAMPLES]{};
  uint8_t memory_[SAMPLES]{};
  uint16_t network_[SAMPLES]{};
  uint8_t head_{0};
  uint8_t count_{0};
  bool network_is_download_{false};
  uint32_t revision_{0};
};

// What the loop reads from the stock system_metrics snapshot
// (CompanionSystemMetricsSnapshot) and from the info store's perf slot.
struct MetricsInput {
  uint32_t generation{0};  // 0: none (not connected, or "available": false)
  float cpu{NAN};
  float memory{NAN};
  float network_total{NAN};  // KB/s, in + out
};

struct PerfInput {
  bool have{false};
  uint32_t revision{0};
  uint32_t cpu{0xFFFFFFFFu};
  uint32_t gpu{0xFFFFFFFFu};
  uint32_t memory_used_mb{0xFFFFFFFFu};
  uint32_t memory_total_mb{0xFFFFFFFFu};
  uint32_t network_down{0xFFFFFFFFu};
};

inline constexpr uint32_t INPUT_UNKNOWN = 0xFFFFFFFFu;

// Decides when a sample is taken and what it holds (see the rules at the top).
class Sampler {
 public:
  // Returns true when a sample was pushed (or the history was cleared).
  bool update(History &history, uint32_t now_ms, const MetricsInput &metrics, const PerfInput &perf) {
    bool changed = false;
    const bool metrics_new = metrics.generation != 0 && metrics.generation != last_generation_;
    const bool perf_new = perf.have && perf.revision != last_perf_revision_;
    if (metrics.generation != 0) last_generation_ = metrics.generation;
    if (perf.have) last_perf_revision_ = perf.revision;
    if (metrics_new) {
      metrics_seen_ = true;
      last_metrics_ms_ = now_ms;
      Sample sample;
      sample.cpu = percent_from(metrics.cpu);
      sample.memory = percent_from(metrics.memory);
      bool download = false;
      if (perf.have) {
        sample.gpu = percent_from(perf.gpu, INPUT_UNKNOWN);
        sample.network = rate_from(perf.network_down, INPUT_UNKNOWN);
        download = sample.network != NO_RATE;
      }
      if (sample.network == NO_RATE) sample.network = rate_from(metrics.network_total);
      history.push(sample, download);
      last_sample_ms_ = now_ms;
      changed = true;
    } else if (perf_new && (!metrics_seen_ || now_ms - last_metrics_ms_ >= METRICS_SILENCE_MS)) {
      Sample sample;
      sample.cpu = percent_from(perf.cpu, INPUT_UNKNOWN);
      sample.gpu = percent_from(perf.gpu, INPUT_UNKNOWN);
      sample.memory = memory_percent(perf.memory_used_mb, perf.memory_total_mb, INPUT_UNKNOWN);
      sample.network = rate_from(perf.network_down, INPUT_UNKNOWN);
      history.push(sample, sample.network != NO_RATE);
      last_sample_ms_ = now_ms;
      changed = true;
    }
    if (!changed && history.count() > 0 && now_ms - last_sample_ms_ >= CLEAR_AFTER_MS) {
      history.clear();
      metrics_seen_ = false;
      changed = true;
    }
    return changed;
  }

 private:
  uint32_t last_generation_{0};
  uint32_t last_perf_revision_{0};
  uint32_t last_metrics_ms_{0};
  uint32_t last_sample_ms_{0};
  bool metrics_seen_{false};
};

// ---------------------------------------------------------------------------
// Graph geometry (shared by the sheet's area graphs and the widget's sparkline)
// ---------------------------------------------------------------------------

struct Point {
  int32_t x{0};
  int32_t y{0};
  bool gap{true};  // no value: no line to or from it, no fill under it
};

// The samples as points in a `width` x `height` box at (left, top): the newest
// at the right edge, one step = width / (SAMPLES - 1), so a history that is not
// full yet starts part-way in. y = top + height - 1 for 0, top for the scale's
// maximum. Returns the number of points written to `out` (count()).
inline size_t graph_points(const History &history, Series series, int32_t left, int32_t top, int32_t width,
                           int32_t height, Point *out) {
  const size_t count = history.count();
  if (!out || width < 2 || height < 2) return 0;
  const uint32_t scale = history.scale_max(series);
  const int32_t bottom = top + height - 1;
  for (size_t i = 0; i < count; ++i) {
    const size_t slot = SAMPLES - count + i;  // position on the 30-step axis
    Point p;
    p.x = left + static_cast<int32_t>((static_cast<int64_t>(slot) * (width - 1)) / static_cast<int64_t>(SAMPLES - 1));
    const uint16_t v = history.value(series, i);
    if (v != NO_VALUE) {
      const uint32_t clamped = v > scale ? scale : v;
      p.y = bottom - static_cast<int32_t>((static_cast<int64_t>(clamped) * (height - 1) + scale / 2) / scale);
      p.gap = false;
    }
    out[i] = p;
  }
  return count;
}

// Fills an A8 mask (`width` x `height`, one byte per pixel, row by row) with
// the area under the line through `points` (coordinates relative to the
// mask): `alpha` below the line, the top pixel of each column partly covered
// (anti-aliased), 0 above it and in gaps. Points must be in x order.
inline void rasterize_fill(const Point *points, size_t count, uint8_t *mask, int32_t width, int32_t height,
                           uint8_t alpha) {
  if (!mask || width <= 0 || height <= 0) return;
  for (int32_t i = 0; i < width * height; ++i) mask[i] = 0;
  if (!points) return;
  for (size_t i = 0; i + 1 < count; ++i) {
    const Point &a = points[i], &b = points[i + 1];
    if (a.gap || b.gap || b.x <= a.x) continue;
    // Columns [a.x, b.x) belong to this segment; the last point closes the last one.
    const int32_t end = (i + 2 == count) ? b.x : b.x - 1;
    for (int32_t x = a.x; x <= end; ++x) {
      if (x < 0 || x >= width) continue;
      // The line's height at the column's centre, in 1/16 px.
      const int64_t t16 = (static_cast<int64_t>(x - a.x) * 16 * (b.y - a.y)) / (b.x - a.x);
      const int64_t y16 = static_cast<int64_t>(a.y) * 16 + t16 + 8;
      int32_t row = static_cast<int32_t>(y16 / 16);
      const int32_t frac = static_cast<int32_t>(y16 % 16);  // part of `row` above the line
      if (row < 0) row = 0;
      if (row >= height) continue;
      mask[row * width + x] = static_cast<uint8_t>((static_cast<uint32_t>(alpha) * (16 - frac)) / 16);
      for (int32_t y = row + 1; y < height; ++y) mask[y * width + x] = alpha;
    }
  }
}

// ---------------------------------------------------------------------------
// Wording
// ---------------------------------------------------------------------------

// A rate in KB/s (1 KB = 1024 bytes) as the sheet and widget print it:
// "820" + "KB/s" below 1000 KB/s, else "12.4" + "MB/s" (whole MB/s from 100).
struct RateText {
  char value[12]{};
  const char *unit{"KB/s"};
};

inline RateText rate_text(uint32_t kbps) {
  RateText t;
  if (kbps < 1000) {
    std::snprintf(t.value, sizeof(t.value), "%u", static_cast<unsigned>(kbps));
    return t;
  }
  t.unit = "MB/s";
  const double mb = static_cast<double>(kbps) / 1024.0;
  if (mb < 99.95) std::snprintf(t.value, sizeof(t.value), "%.1f", mb);
  else std::snprintf(t.value, sizeof(t.value), "%.0f", mb);
  return t;
}

// MiB as GB with one decimal, without a trailing ".0": "11.2", "12", "31.2".
inline std::string gb_text(uint32_t mb) {
  const uint32_t tenths = static_cast<uint32_t>((static_cast<uint64_t>(mb) * 10u + 512u) / 1024u);
  if (tenths % 10 == 0) return std::to_string(tenths / 10);
  return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
}

}  // namespace espdesktop::perf_history
