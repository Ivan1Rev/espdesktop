#pragma once

// Warm light and "follow the computer" (fork add-on, phase P8): the rules,
// without LVGL or ESPHome so the host tests can run them. The glue that reads
// the settings and the info feed and applies the result is display_follow.cpp.
//
// Warm light: panel setting display_warmth (0..100) tints the screen
// (components/mipi_rgb/warm_filter.h). With display_warmth_follow on, the
// panel uses the computer's night light from the `display` info feed instead:
// its warmth while the night light is on, 0 when it is off or the feed is
// absent, moving at most 5 points a second.
//
// Brightness: with display_brightness_follow on and a monitor brightness in
// the feed, the panel's normal brightness is the computer's (at least 10 %),
// moving smoothly. It replaces the manual / day-night level only; the
// screensaver dim, the night schedule and display-off keep working on top
// (backlight_apply_brightness). When the feed goes away the followed level is
// kept for 30 s, then the stock level applies again.

#include <algorithm>
#include <cstdint>
#include <string>

namespace espdesktop::display_follow {

inline constexpr uint32_t NO_VALUE = 0xFFFFFFFFu;
inline constexpr uint32_t MAX_WARMTH = 100;
inline constexpr uint32_t BRIGHTNESS_FLOOR = 10;
inline constexpr uint32_t FEED_GRACE_MS = 30000;
// Warmth: at most 5 points a second, applied in one step per second (each
// step redraws the whole screen once).
inline constexpr uint32_t WARMTH_STEP_MS = 1000;
inline constexpr uint32_t WARMTH_STEP = 5;
// Brightness: at most 10 points every half second (the light fades between).
inline constexpr uint32_t BRIGHTNESS_STEP_MS = 500;
inline constexpr uint32_t BRIGHTNESS_STEP = 10;

// What the `display` feed says now (info_state.h Display, or a debug override).
struct FeedView {
  bool have{false};
  uint32_t brightness{NO_VALUE};  // monitor brightness, percent
  int8_t night_light_active{-1};  // -1 unknown, 0 off, 1 on
  uint32_t warmth{NO_VALUE};      // 0..100
};

struct Settings {
  uint32_t manual_warmth{0};
  bool follow_warmth{false};
  bool follow_brightness{false};
};

inline uint32_t clamp_warmth(uint32_t value) { return std::min<uint32_t>(value, MAX_WARMTH); }

// The computer's monitor percent as the panel's brightness percent.
inline uint32_t map_brightness(uint32_t percent) {
  return std::max<uint32_t>(BRIGHTNESS_FLOOR, std::min<uint32_t>(percent, 100));
}

inline bool feed_has_brightness(const FeedView &feed) { return feed.have && feed.brightness != NO_VALUE; }

// The warmth the panel moves towards.
inline uint32_t warmth_target(const Settings &settings, const FeedView &feed) {
  if (!settings.follow_warmth) return clamp_warmth(settings.manual_warmth);
  if (!feed.have || feed.night_light_active != 1 || feed.warmth == NO_VALUE) return 0;
  return clamp_warmth(feed.warmth);
}

inline uint32_t step_toward(uint32_t current, uint32_t target, uint32_t max_step) {
  if (current < target) return std::min(target, current + max_step);
  if (current > target) return current - std::min(current - target, max_step);
  return current;
}

struct Change {
  bool warmth{false};      // the tint changed: rebuild the tables, redraw the screen
  bool brightness{false};  // the followed level started, moved or ended: apply the backlight again
};

class Follower {
 public:
  // Call about four times a second. `preview_warmth` (NO_VALUE when none) is
  // the warm-light slider while a finger drags it: shown at once.
  Change update(uint32_t now_ms, const Settings &settings, const FeedView &feed,
                uint32_t preview_warmth = NO_VALUE) {
    Change change;
    // ---- warmth
    uint32_t next = warmth_;
    if (preview_warmth != NO_VALUE) {
      next = clamp_warmth(preview_warmth);
      warmth_step_ms_ = now_ms;
      started_ = true;
    } else if (!settings.follow_warmth || !started_) {
      // Manual: the saved value at once. The first pass after boot also takes
      // the target at once (no slow fade-in at power-up).
      next = warmth_target(settings, feed);
      warmth_step_ms_ = now_ms;
      started_ = true;
    } else if (now_ms - warmth_step_ms_ >= WARMTH_STEP_MS) {
      next = step_toward(warmth_, warmth_target(settings, feed), WARMTH_STEP);
      warmth_step_ms_ = now_ms;
    }
    if (next != warmth_) {
      warmth_ = next;
      change.warmth = true;
    }

    // ---- brightness
    if (!settings.follow_brightness) {
      if (brightness_active_) {
        brightness_active_ = false;
        change.brightness = true;
      }
      lost_ = false;
      return change;
    }
    if (feed_has_brightness(feed)) {
      lost_ = false;
      const uint32_t target = map_brightness(feed.brightness);
      brightness_target_ = target;
      if (!brightness_active_) {
        brightness_active_ = true;
        brightness_ = target;
        brightness_step_ms_ = now_ms;
        change.brightness = true;
      } else if (brightness_ != target && now_ms - brightness_step_ms_ >= BRIGHTNESS_STEP_MS) {
        brightness_ = step_toward(brightness_, target, BRIGHTNESS_STEP);
        brightness_step_ms_ = now_ms;
        change.brightness = true;
      }
    } else if (brightness_active_) {
      if (!lost_) {
        lost_ = true;
        lost_ms_ = now_ms;
      } else if (now_ms - lost_ms_ >= FEED_GRACE_MS) {
        brightness_active_ = false;
        lost_ = false;
        change.brightness = true;
      }
    }
    return change;
  }

  uint32_t warmth() const { return warmth_; }
  // True while the panel's normal brightness is the computer's.
  bool brightness_active() const { return brightness_active_; }
  uint32_t brightness() const { return brightness_; }
  uint32_t brightness_target() const { return brightness_target_; }
  bool feed_lost() const { return lost_; }

 private:
  uint32_t warmth_{0};
  uint32_t warmth_step_ms_{0};
  bool started_{false};
  bool brightness_active_{false};
  uint32_t brightness_{100};
  uint32_t brightness_target_{100};
  uint32_t brightness_step_ms_{0};
  bool lost_{false};
  uint32_t lost_ms_{0};
};

// ---------------------------------------------------------------------------
// The settings sheet's summary of the clock bar ("Weather · Time + seconds ·
// Icons"), from the same panel settings the bar reads.
// ---------------------------------------------------------------------------

struct TopBarFlags {
  bool time{true};
  bool seconds{false};
  bool weather{false};
  bool now_playing{false};
  bool network{true};
};

inline std::string top_bar_summary(const TopBarFlags &flags) {
  std::string out;
  auto add = [&out](const char *part) {
    if (!out.empty()) out += " \xC2\xB7 ";
    out += part;
  };
  if (flags.weather) add("Weather");
  if (flags.time) add(flags.seconds ? "Time + seconds" : "Time");
  if (flags.now_playing || flags.network) add("Icons");
  if (out.empty()) out = "Nothing";
  return out;
}

// Parses the debug override "brightness,night_light_active,warmth" (each a
// whole number; "-" for none), e.g. "100,1,40". False when malformed.
inline bool parse_override(const std::string &text, FeedView &out) {
  FeedView view;
  view.have = true;
  uint32_t values[3] = {NO_VALUE, NO_VALUE, NO_VALUE};
  size_t start = 0;
  for (int i = 0; i < 3; ++i) {
    size_t end = text.find(',', start);
    if (end == std::string::npos) {
      if (i != 2) return false;
      end = text.size();
    }
    const std::string part = text.substr(start, end - start);
    if (part != "-") {
      if (part.empty() || part.size() > 5) return false;
      uint32_t value = 0;
      for (char c : part) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<uint32_t>(c - '0');
      }
      values[i] = value;
    }
    start = end + 1;
  }
  if (start <= text.size()) return false;  // a fourth field
  if (values[0] != NO_VALUE && values[0] > 100) return false;
  if (values[1] != NO_VALUE && values[1] > 1) return false;
  if (values[2] != NO_VALUE && values[2] > 100) return false;
  view.brightness = values[0];
  view.night_light_active = values[1] == NO_VALUE ? -1 : static_cast<int8_t>(values[1]);
  view.warmth = values[2];
  out = view;
  return true;
}

}  // namespace espdesktop::display_follow
