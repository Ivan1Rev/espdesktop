// Warm light and "follow the computer" (fork add-on, phase P8): see
// display_follow.h.

#include "display_follow.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "esphome/components/lvgl/lvgl_esphome.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include "debug_remote.h"
#include "info_feed.h"

// The warm filter exists only where the RGB panel driver is part of the build
// (ESPHome copies a component's files only when the device uses it). Other
// displays keep the setting and draw untinted.
#if __has_include("esphome/components/mipi_rgb/warm_filter.h")
#include "esphome/components/mipi_rgb/warm_filter.h"
#define ESPDESKTOP_WARM_FILTER 1
#endif

namespace espdesktop::display_follow {
namespace {

constexpr const char *const TAG = "display_follow";
constexpr uint32_t LOOP_PERIOD_MS = 250;

struct State {
  Bindings bindings{};
  bool bound{false};
  Settings settings{};
  Follower follower{};
  uint32_t preview_warmth{NO_VALUE};
  uint32_t last_loop_ms{0};
  bool looped{false};
  // Debug override of the feed (any thread writes it, the loop reads it).
  std::mutex override_mutex;
  bool override_pending{false};
  bool override_on{false};
  FeedView override_view{};
  bool override_active{false};
  FeedView override_applied{};
  // Redraw timing of the last full-screen tint change (debug).
  uint32_t redraw_level{0};
  uint32_t redraw_start_us{0};
  uint32_t redraw_us{0};
  bool redraw_pending{false};
  bool redraw_counting{false};
};

State &state() {
  static State instance;
  return instance;
}

FeedView live_feed() {
  FeedView view;
  const auto &slot = info::store().display;
  view.have = slot.have;
  if (!slot.have) return view;
  view.brightness = slot.data.brightness;
  view.night_light_active = slot.data.night_light_active;
  view.warmth = slot.data.night_light_warmth;
  return view;
}

#ifdef ESPDESKTOP_DEBUG_REMOTE
void on_display_event(lv_event_t *event) {
  State &s = state();
  switch (lv_event_get_code(event)) {
    case LV_EVENT_REFR_START:
      s.redraw_counting = s.redraw_pending;
      s.redraw_pending = false;
      s.redraw_start_us = static_cast<uint32_t>(esphome::micros());
      break;
    case LV_EVENT_REFR_READY:
      if (s.redraw_counting) s.redraw_us = static_cast<uint32_t>(esphome::micros()) - s.redraw_start_us;
      s.redraw_counting = false;
      break;
    default:
      break;
  }
}

void describe_json(std::string &json) {
  State &s = state();
  const Follower &f = s.follower;
  const FeedView feed = s.override_active ? s.override_applied : live_feed();
  auto number = [](uint32_t value) { return value == NO_VALUE ? -1 : static_cast<int>(value); };
  char text[480];
  std::snprintf(text, sizeof(text),
                "{\"supported\":%s,\"warmth\":%u,\"manual_warmth\":%u,\"follow_warmth\":%s,"
                "\"follow_brightness\":%s,\"brightness_following\":%s,\"brightness\":%u,\"brightness_target\":%u,"
                "\"feed_lost\":%s,\"preview_warmth\":%d,\"override\":%s,\"feed\":{\"have\":%s,\"brightness\":%d,"
                "\"night\":%d,\"warmth\":%d},\"redraw_level\":%u,\"redraw_ms\":%.1f}",
                warmth_supported() ? "true" : "false", static_cast<unsigned>(f.warmth()),
                static_cast<unsigned>(s.settings.manual_warmth), s.settings.follow_warmth ? "true" : "false",
                s.settings.follow_brightness ? "true" : "false", f.brightness_active() ? "true" : "false",
                static_cast<unsigned>(f.brightness()), static_cast<unsigned>(f.brightness_target()),
                f.feed_lost() ? "true" : "false", number(s.preview_warmth), s.override_active ? "true" : "false",
                feed.have ? "true" : "false", number(feed.brightness), static_cast<int>(feed.night_light_active),
                number(feed.warmth), static_cast<unsigned>(s.redraw_level), s.redraw_us / 1000.0);
  json += text;
}

void register_debug() {
  static bool done = false;
  if (done) return;
  lv_display_t *display = lv_display_get_default();
  if (!display) return;
  done = true;
  lv_display_add_event_cb(display, on_display_event, LV_EVENT_REFR_START, nullptr);
  lv_display_add_event_cb(display, on_display_event, LV_EVENT_REFR_READY, nullptr);
  debug_remote::register_state_section("display", describe_json);
}
#else
void register_debug() {}
#endif

// Puts the follower's warmth on screen: new tables, the whole screen once.
void apply_warmth(State &s) {
#ifdef ESPDESKTOP_WARM_FILTER
  auto &filter = esphome::mipi_rgb::warm_filter();
  if (!filter.set_level(s.follower.warmth())) return;
  if (!filter.supported()) return;
  lv_display_t *display = lv_display_get_default();
  // The system layer spans the whole display and is never hidden (P11 hides
  // the active screen while a full-screen sheet covers it).
  lv_obj_t *screen = display ? lv_display_get_layer_sys(display) : nullptr;
  if (screen) lv_obj_invalidate(screen);
  s.redraw_level = s.follower.warmth();
  s.redraw_pending = true;
  ESP_LOGD(TAG, "Warm light %u", static_cast<unsigned>(s.follower.warmth()));
#else
  (void) s;
#endif
}

void run_update(State &s, uint32_t now_ms) {
  {
    std::lock_guard<std::mutex> lock(s.override_mutex);
    if (s.override_pending) {
      s.override_pending = false;
      s.override_active = s.override_on;
      s.override_applied = s.override_view;
    }
  }
  const FeedView feed = s.override_active ? s.override_applied : live_feed();
  const Change change = s.follower.update(now_ms, s.settings, feed, s.preview_warmth);
  if (change.warmth) apply_warmth(s);
  if (change.brightness && s.bindings.apply_brightness) {
    ESP_LOGD(TAG, "Brightness %s %u", s.follower.brightness_active() ? "follows" : "back to the panel's",
             static_cast<unsigned>(s.follower.brightness()));
    s.bindings.apply_brightness();
  }
}

}  // namespace

void bind(const Bindings &bindings) {
  State &s = state();
  s.bindings = bindings;
  s.bound = true;
  info::register_consumer(info::Kind::DISPLAY);
}

void set_manual_warmth(uint32_t value) { state().settings.manual_warmth = clamp_warmth(value); }
void set_follow_warmth(bool on) { state().settings.follow_warmth = on; }
void set_follow_brightness(bool on) { state().settings.follow_brightness = on; }
uint32_t manual_warmth() { return state().settings.manual_warmth; }
bool follow_warmth() { return state().settings.follow_warmth; }
bool follow_brightness() { return state().settings.follow_brightness; }

void loop(uint32_t now_ms) {
  State &s = state();
  if (!s.bound) return;
  if (s.looped && now_ms - s.last_loop_ms < LOOP_PERIOD_MS) return;
  s.looped = true;
  s.last_loop_ms = now_ms;
  register_debug();
  run_update(s, now_ms);
}

bool warmth_supported() {
#ifdef ESPDESKTOP_WARM_FILTER
  return esphome::mipi_rgb::warm_filter().supported();
#else
  return false;
#endif
}

uint32_t current_warmth() { return state().follower.warmth(); }

bool brightness_override(float &percent) {
  const Follower &f = state().follower;
  if (!state().settings.follow_brightness || !f.brightness_active()) return false;
  percent = static_cast<float>(f.brightness());
  return true;
}

bool brightness_following() {
  return state().settings.follow_brightness && state().follower.brightness_active();
}

uint32_t followed_brightness() { return state().follower.brightness(); }

void preview_warmth(uint32_t value) {
  State &s = state();
  s.preview_warmth = value == NO_VALUE ? NO_VALUE : clamp_warmth(value);
  if (s.bound) run_update(s, esphome::millis());
}

void preview_brightness(uint32_t percent) {
  State &s = state();
  if (!s.bindings.preview_brightness) return;
  percent = std::max<uint32_t>(BRIGHTNESS_FLOOR, std::min<uint32_t>(percent, 100));
  s.bindings.preview_brightness(static_cast<float>(percent) / 100.0f);
}

bool debug_override(const char *text) {
  if (!text) return false;
  State &s = state();
  FeedView view;
  bool on = false;
  if (std::strcmp(text, "live") == 0) {
    on = false;
  } else if (parse_override(text, view)) {
    on = true;
  } else {
    return false;
  }
  std::lock_guard<std::mutex> lock(s.override_mutex);
  s.override_on = on;
  s.override_view = view;
  s.override_pending = true;
  return true;
}

}  // namespace espdesktop::display_follow
