// Info feed (fork add-on, phase P3): see info_feed.h.

#include "info_feed.h"

#include <atomic>
#include <ctime>
#include <new>
#include <string>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include "companion_runtime_access.h"
#include "debug_remote.h"
#include "perf_history_feed.h"

#if defined(USE_ESP32)
#include <esp_heap_caps.h>
#endif

namespace espdesktop::info {
namespace {

constexpr const char *const TAG = "info";

std::atomic<int> &debug_pending() {
  static std::atomic<int> pending{-1};
  return pending;
}

bool &debug_stale() {
  static bool stale = false;
  return stale;
}

uint32_t &request_counter() {
  static uint32_t counter = 0;
  return counter;
}

void describe_json(std::string &json) { store().describe_json(json, esphome::millis()); }

}  // namespace

Store &store() {
  static Store *instance = nullptr;
  if (!instance) {
    void *memory = nullptr;
#if defined(USE_ESP32)
    // About 3 KB that internal RAM can do without.
    memory = heap_caps_malloc(sizeof(Store), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    instance = memory ? new (memory) Store() : new Store();
  }
  return *instance;
}

void loop(uint32_t now_ms) {
  static bool registered = false;
  if (!registered) {
    registered = true;
    debug_remote::register_state_section("info", describe_json);
  }
  store().tick(now_ms, companion_runtime_service().connected());
  // Phase P7: the performance graphs keep their last 60 s whether or not
  // anything shows them.
  perf_history::loop(now_ms);
  const int debug = debug_pending().exchange(-1);
  if (debug == 0) {
    debug_stale() = false;
    store().touch_weather();
  } else if (debug == 1) {
    debug_stale() = false;
    store().forget_weather();
  } else if (debug == 2) {
    debug_stale() = true;
    store().touch_weather();
  }
}

void debug_weather(int what) { debug_pending().store(what); }

bool request(Kind kind, const char *verb, const char *argument) {
  const std::string action = action_id(kind, verb, argument);
  if (action.empty()) {
    ESP_LOGW(TAG, "Malformed info request for %s", kind_name(kind));
    return false;
  }
  auto &runtime = companion_runtime_service();
  if (!runtime.action_sender || !runtime.connected()) {
    ESP_LOGD(TAG, "Companion unavailable; %s not sent", action.c_str());
    return false;
  }
  if (++request_counter() == 0) request_counter() = 1;
  const std::string request_id = "in-" + std::to_string(request_counter());
  const bool sent = runtime.action_sender(action, request_id, "new_window", "");
  if (sent) ESP_LOGD(TAG, "Sent %s (%s)", action.c_str(), request_id.c_str());
  else ESP_LOGW(TAG, "Could not send %s", action.c_str());
  return sent;
}

uint32_t epoch_now() {
  const time_t now = time(nullptr);
  // Before NTP the clock starts in 1970.
  return now > 1700000000 ? static_cast<uint32_t>(now) : 0;
}

bool weather_stale() {
  return (debug_stale() && store().weather.have) || store().weather_stale(esphome::millis(), epoch_now());
}

}  // namespace espdesktop::info
