// Host tests for the performance history (components/espdesktop/perf_history.h):
// wrap-around, gaps, the sampling rules, clearing, network scaling and the
// graph geometry / fill mask.

#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "perf_history.h"

using namespace espdesktop::perf_history;

static int failures = 0;
static int checks = 0;

#define CHECK(condition)                                                        \
  do {                                                                          \
    ++checks;                                                                   \
    if (!(condition)) {                                                         \
      std::cerr << __FILE__ << ":" << __LINE__ << ": " #condition "\n";         \
      ++failures;                                                               \
    }                                                                           \
  } while (false)

static Sample sample(uint8_t cpu, uint8_t gpu = NO_PERCENT, uint8_t memory = NO_PERCENT, uint16_t network = NO_RATE) {
  Sample s;
  s.cpu = cpu;
  s.gpu = gpu;
  s.memory = memory;
  s.network = network;
  return s;
}

static void test_wrap_around() {
  History h;
  CHECK(h.count() == 0);
  CHECK(h.revision() == 0);
  CHECK(h.latest(Series::CPU) == NO_VALUE);
  for (int i = 0; i < 45; ++i) h.push(sample(static_cast<uint8_t>(i)), false);
  CHECK(h.count() == SAMPLES);
  // Oldest kept is sample 15, newest 44.
  CHECK(h.value(Series::CPU, 0) == 15);
  CHECK(h.value(Series::CPU, SAMPLES - 1) == 44);
  CHECK(h.latest(Series::CPU) == 44);
  CHECK(h.value(Series::CPU, SAMPLES) == NO_VALUE);
  for (size_t i = 0; i < SAMPLES; ++i) CHECK(h.value(Series::CPU, i) == 15 + i);
  CHECK(h.revision() == 45);
  h.clear();
  CHECK(h.count() == 0);
  CHECK(h.revision() == 46);
  h.clear();  // nothing to clear: no change
  CHECK(h.revision() == 46);
}

static void test_gaps() {
  History h;
  h.push(sample(10, NO_PERCENT, 40, 100), true);
  h.push(sample(20, 50, NO_PERCENT, NO_RATE), true);
  CHECK(h.value(Series::GPU, 0) == NO_VALUE);
  CHECK(h.value(Series::GPU, 1) == 50);
  CHECK(h.value(Series::MEMORY, 1) == NO_VALUE);
  CHECK(h.value(Series::NETWORK, 1) == NO_VALUE);
  CHECK(h.has_any(Series::GPU));
  CHECK(h.has_any(Series::NETWORK));
  History empty_gpu;
  empty_gpu.push(sample(5), false);
  CHECK(!empty_gpu.has_any(Series::GPU));
  CHECK(empty_gpu.has_any(Series::CPU));
}

static void test_conversions() {
  CHECK(percent_from(37.4f) == 37);
  CHECK(percent_from(37.6f) == 38);
  CHECK(percent_from(100.2f) == 100);
  CHECK(percent_from(-1.0f) == NO_PERCENT);
  CHECK(percent_from(NAN) == NO_PERCENT);
  CHECK(percent_from(150.0f) == NO_PERCENT);
  CHECK(percent_from(uint32_t{52}, 0xFFFFFFFFu) == 52);
  CHECK(percent_from(0xFFFFFFFFu, 0xFFFFFFFFu) == NO_PERCENT);
  CHECK(rate_from(12.6f) == 13);
  CHECK(rate_from(1.0e7f) == RATE_MAX);
  CHECK(rate_from(NAN) == NO_RATE);
  CHECK(rate_from(uint32_t{100000000}, 0xFFFFFFFFu) == RATE_MAX);
  CHECK(memory_percent(11469, 31994, 0xFFFFFFFFu) == 36);
  CHECK(memory_percent(1, 0, 0xFFFFFFFFu) == NO_PERCENT);
}

static void test_sampler() {
  History h;
  Sampler s;
  MetricsInput m;
  PerfInput p;
  // Nothing yet.
  CHECK(!s.update(h, 0, m, p));
  // A system_metrics message: one sample, no GPU, the total throughput.
  m.generation = 1;
  m.cpu = 37.0f;
  m.memory = 35.0f;
  m.network_total = 50.0f;
  CHECK(s.update(h, 1000, m, p));
  CHECK(h.count() == 1);
  CHECK(h.latest(Series::CPU) == 37);
  CHECK(h.latest(Series::GPU) == NO_VALUE);
  CHECK(h.latest(Series::NETWORK) == 50);
  CHECK(!h.network_is_download());
  // The same generation again: nothing.
  CHECK(!s.update(h, 1500, m, p));
  CHECK(h.count() == 1);
  // A perf sample while system_metrics flows: no sample of its own...
  p.have = true;
  p.revision = 1;
  p.gpu = 52;
  p.network_down = 12698;
  p.cpu = 99;
  CHECK(!s.update(h, 2000, m, p));
  CHECK(h.count() == 1);
  // ...but the next system_metrics sample takes its GPU and download rate.
  m.generation = 2;
  m.cpu = 40.0f;
  CHECK(s.update(h, 3000, m, p));
  CHECK(h.count() == 2);
  CHECK(h.latest(Series::CPU) == 40);  // CPU stays the stat cards' figure
  CHECK(h.latest(Series::GPU) == 52);
  CHECK(h.latest(Series::NETWORK) == 12698);
  CHECK(h.network_is_download());
  // system_metrics stops (a companion without it): after 5 s perf samples count.
  p.revision = 2;
  p.memory_used_mb = 16000;
  p.memory_total_mb = 32000;
  CHECK(!s.update(h, 6000, m, p));  // 3 s since the last system_metrics
  p.revision = 3;
  CHECK(s.update(h, 8000, m, p));  // 5 s
  CHECK(h.count() == 3);
  CHECK(h.latest(Series::CPU) == 99);
  CHECK(h.latest(Series::MEMORY) == 50);
  // Silence for 10 s: cleared.
  CHECK(!s.update(h, 17000, m, p));
  CHECK(h.count() == 3);
  CHECK(s.update(h, 18000, m, p));
  CHECK(h.count() == 0);
  // A companion that only sends perf (no system_metrics ever): sampled at once.
  History h2;
  Sampler s2;
  PerfInput q;
  q.have = true;
  q.revision = 7;
  q.cpu = 12;
  CHECK(s2.update(h2, 100, MetricsInput{}, q));
  CHECK(h2.latest(Series::CPU) == 12);
  // A restarted companion counts its generation from 1 again: still a new sample.
  History h3;
  Sampler s3;
  MetricsInput a;
  a.generation = 50;
  a.cpu = 1;
  a.memory = 1;
  CHECK(s3.update(h3, 0, a, PerfInput{}));
  a.generation = 1;
  CHECK(s3.update(h3, 2000, a, PerfInput{}));
  CHECK(h3.count() == 2);
}

static void test_network_scale() {
  History h;
  CHECK(h.scale_max(Series::CPU) == 100);
  CHECK(h.scale_max(Series::NETWORK) == NETWORK_SCALE_FLOOR);
  h.push(sample(0, 0, 0, 2), true);
  CHECK(h.scale_max(Series::NETWORK) == NETWORK_SCALE_FLOOR);
  h.push(sample(0, 0, 0, 800), true);
  CHECK(h.scale_max(Series::NETWORK) == 900);
  // The peak scrolls out after 30 samples: the scale follows the recent maximum.
  for (int i = 0; i < 29; ++i) h.push(sample(0, 0, 0, 160), true);
  CHECK(h.scale_max(Series::NETWORK) == 900);
  h.push(sample(0, 0, 0, 160), true);
  CHECK(h.scale_max(Series::NETWORK) == 180);
}

static void test_graph_points_and_fill() {
  History h;
  Point points[SAMPLES];
  CHECK(graph_points(h, Series::CPU, 0, 0, 59, 21, points) == 0);
  h.push(sample(0), false);
  h.push(sample(100), false);
  h.push(sample(NO_PERCENT), false);
  h.push(sample(50), false);
  const size_t n = graph_points(h, Series::CPU, 0, 0, 59, 21, points);
  CHECK(n == 4);
  // Newest at the right edge, two pixels per step (58 / 29).
  CHECK(points[3].x == 58);
  CHECK(points[2].x == 56);
  CHECK(points[0].x == 52);
  CHECK(!points[0].gap && points[0].y == 20);  // 0 % at the bottom
  CHECK(!points[1].gap && points[1].y == 0);   // 100 % at the top
  CHECK(points[2].gap);
  CHECK(!points[3].gap && points[3].y == 10);

  // Fill: a flat line at y 2 in a 4 x 5 mask.
  Point flat[2];
  flat[0] = {0, 2, false};
  flat[1] = {3, 2, false};
  uint8_t mask[4 * 5];
  rasterize_fill(flat, 2, mask, 4, 5, 80);
  for (int x = 0; x < 4; ++x) {
    CHECK(mask[0 * 4 + x] == 0);
    CHECK(mask[1 * 4 + x] == 0);
    CHECK(mask[2 * 4 + x] == 40);  // the line's own row is half covered
    CHECK(mask[3 * 4 + x] == 80);
    CHECK(mask[4 * 4 + x] == 80);
  }
  // A gap leaves its columns empty.
  Point gapped[3];
  gapped[0] = {0, 1, false};
  gapped[1] = {2, 1, true};
  gapped[2] = {3, 1, false};
  rasterize_fill(gapped, 3, mask, 4, 5, 80);
  for (int y = 0; y < 5; ++y)
    for (int x = 0; x < 4; ++x) CHECK(mask[y * 4 + x] == 0);
  // A rising line: column 0 is lower (bigger y) than column 3.
  Point rising[2];
  rising[0] = {0, 4, false};
  rising[1] = {3, 1, false};
  rasterize_fill(rising, 2, mask, 4, 5, 80);
  CHECK(mask[1 * 4 + 0] == 0);
  CHECK(mask[1 * 4 + 3] > 0);
  CHECK(mask[4 * 4 + 0] > 0);
  CHECK(mask[4 * 4 + 3] == 80);
}

static void test_wording() {
  CHECK(std::string(rate_text(0).value) == "0");
  CHECK(std::string(rate_text(820).unit) == "KB/s");
  CHECK(std::string(rate_text(999).value) == "999");
  CHECK(std::string(rate_text(1000).unit) == "MB/s");
  CHECK(std::string(rate_text(1000).value) == "1.0");
  CHECK(std::string(rate_text(12698).value) == "12.4");
  CHECK(std::string(rate_text(200000).value) == "195");
  CHECK(gb_text(11469) == "11.2");
  CHECK(gb_text(12288) == "12");
  CHECK(gb_text(31994) == "31.2");
  CHECK(gb_text(6246) == "6.1");
  CHECK(gb_text(0) == "0");
}

int main() {
  test_wrap_around();
  test_gaps();
  test_conversions();
  test_sampler();
  test_network_scale();
  test_graph_points_and_fill();
  test_wording();
  if (failures) {
    std::cerr << failures << " of " << checks << " checks failed\n";
    return 1;
  }
  std::cout << "perf_history_test: " << checks << " checks passed\n";
  return 0;
}
