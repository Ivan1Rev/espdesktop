// Performance history (fork add-on, phase P7): see perf_history_feed.h.

#include "perf_history_feed.h"

#include <cstdio>
#include <string>

#include "companion_runtime_access.h"
#include "debug_remote.h"
#include "info_feed.h"

namespace espdesktop::perf_history {
namespace {

struct Feed {
  History history;
  Sampler sampler;
};

Feed &feed() {
  static Feed instance;
  return instance;
}

void append_value(std::string &json, const char *key, uint16_t value) {
  json += ",\"";
  json += key;
  json += "\":";
  json += value == NO_VALUE ? std::string("null") : std::to_string(value);
}

void describe_json(std::string &json) {
  const History &h = feed().history;
  json += "{\"count\":" + std::to_string(h.count()) + ",\"revision\":" + std::to_string(h.revision());
  append_value(json, "cpu", h.latest(Series::CPU));
  append_value(json, "gpu", h.latest(Series::GPU));
  append_value(json, "memory", h.latest(Series::MEMORY));
  append_value(json, "network", h.latest(Series::NETWORK));
  json += ",\"network_is_download\":";
  json += h.network_is_download() ? "true" : "false";
  json += ",\"network_scale\":" + std::to_string(h.scale_max(Series::NETWORK));
  json += "}";
}

}  // namespace

const History &history() { return feed().history; }

void loop(uint32_t now_ms) {
  static bool registered = false;
  if (!registered) {
    registered = true;
    debug_remote::register_state_section("perf", describe_json);
  }
  Feed &f = feed();
  auto &runtime = companion_runtime_service();
  MetricsInput metrics;
  // The generation alone is a cheap read; the snapshot (with its lists) is
  // copied only when a new message arrived.
  static uint32_t seen_generation = 0;
  static MetricsInput last_metrics;
  const uint32_t generation = runtime.system_metrics_generation();
  if (generation != seen_generation) {
    seen_generation = generation;
    const CompanionSystemMetricsSnapshot snapshot = runtime.system_metrics();
    last_metrics.generation = snapshot.generation;
    last_metrics.cpu = snapshot.cpu_usage_percent;
    last_metrics.memory = snapshot.memory_usage_percent;
    last_metrics.network_total = snapshot.network_throughput_kbps;
  }
  metrics = last_metrics;
  PerfInput perf;
  const auto &slot = info::store().perf;
  if (slot.have) {
    perf.have = true;
    perf.revision = slot.revision;
    perf.cpu = slot.data.cpu_percent;
    perf.gpu = slot.data.gpu_percent;
    perf.memory_used_mb = slot.data.mem_used_mb;
    perf.memory_total_mb = slot.data.mem_total_mb;
    perf.network_down = slot.data.net_down_kbps;
  }
  f.sampler.update(f.history, now_ms, metrics, perf);
}

}  // namespace espdesktop::perf_history
