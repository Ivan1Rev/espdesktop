#pragma once

// The `widget` card type (fork add-on, spec D1): rules that need no LVGL, so the
// host tests can run them. One card type, option `widget_kind` picks what it
// shows. Every kind is declared in the contract (product/v2/cards/widget.json);
// a kind that is not built yet draws a neutral placeholder (its icon and name)
// and does nothing on tap.
//
// Drawing and taps: widget_card.h / widget_card.cpp (one table of kinds) and one
// file per built kind (widget_now_playing.cpp, ...).

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace espdesktop::widgets {

enum class Kind : uint8_t {
  NOW_PLAYING,
  TOOLS,
  CLOCK,
  CLOCK_ANALOG,
  WEATHER,
  DATE,
  PERFORMANCE,
  SETTINGS,
  TIMER,
};

struct KindInfo {
  Kind kind;
  const char *name;       // the widget_kind value
  const char *label;      // shown by the placeholder and the editor
  const char *icon_name;  // card icon (product/v2/icons.json name)
  bool built;             // drawn by its own code in this firmware
};

inline constexpr size_t KIND_COUNT = 9;

// The order of the contract's widget_kind values.
inline const KindInfo *kind_table() {
  static const KindInfo table[KIND_COUNT] = {
      {Kind::NOW_PLAYING, "now_playing", "Now playing", "Music", true},
      {Kind::TOOLS, "tools", "Games & tools", "Gamepad", true},
      {Kind::CLOCK, "clock", "Clock", "Clock", false},
      {Kind::CLOCK_ANALOG, "clock_analog", "Analog clock", "Progress Clock", false},
      {Kind::WEATHER, "weather", "Weather", "Sun", false},
      {Kind::DATE, "date", "Date", "Calendar", false},
      {Kind::PERFORMANCE, "performance", "Performance", "Gauge", false},
      {Kind::SETTINGS, "settings", "Settings", "Settings", false},
      {Kind::TIMER, "timer", "Timer", "Timer", true},
  };
  return table;
}

inline constexpr const char *DEFAULT_KIND = "now_playing";

// The kind a saved widget_kind names; unknown or missing: the default.
inline const KindInfo &kind_info(const std::string &name) {
  const KindInfo *table = kind_table();
  for (size_t i = 0; i < KIND_COUNT; ++i)
    if (name == table[i].name) return table[i];
  return table[0];
}

inline bool known_kind(const std::string &name) {
  const KindInfo *table = kind_table();
  for (size_t i = 0; i < KIND_COUNT; ++i)
    if (name == table[i].name) return true;
  return false;
}

// The raw value of `key=value` in a card's comma-separated options ("" when
// absent). Values stay percent-encoded as saved.
inline std::string option_raw(const std::string &options, const char *key) {
  const std::string prefix = std::string(key) + "=";
  size_t start = 0;
  while (start <= options.size()) {
    size_t end = options.find(',', start);
    if (end == std::string::npos) end = options.size();
    if (options.compare(start, prefix.size(), prefix) == 0 && end - start >= prefix.size())
      return options.substr(start + prefix.size(), end - start - prefix.size());
    start = end + 1;
  }
  return {};
}

inline bool option_flag(const std::string &options, const char *key) {
  size_t start = 0;
  while (start <= options.size()) {
    size_t end = options.find(',', start);
    if (end == std::string::npos) end = options.size();
    if (options.compare(start, end - start, key) == 0 && std::char_traits<char>::length(key) == end - start)
      return true;
    start = end + 1;
  }
  return false;
}

// Hook normalize_widget_options (the web editor's normalizeWidgetOptions does
// the same): widget_kind always present and known, widget_app when set, the
// clock flags when set, in the contract's order; anything else is dropped.
inline std::string normalize_options(const std::string &options) {
  std::string kind = option_raw(options, "widget_kind");
  if (!known_kind(kind)) kind = DEFAULT_KIND;
  std::string out = "widget_kind=" + kind;
  const std::string app = option_raw(options, "widget_app");
  if (!app.empty()) out += ",widget_app=" + app;
  for (const char *flag : {"widget_seconds", "widget_am_pm", "widget_no_date"})
    if (option_flag(options, flag)) {
      out += ",";
      out += flag;
    }
  return out;
}

// ---------------------------------------------------------------------------
// Timer: an icon + label card. The label says "Timer" (or the card's own
// label) while the countdown of the timer sheet is idle, the time left while
// it runs or is paused, and "Done" once it has reached zero (until the sheet
// acknowledges it).
// ---------------------------------------------------------------------------

enum class TimerPhase : uint8_t { IDLE, RUNNING, PAUSED, FINISHED };

// "4:59", "12:00", "1:05:00" (whole seconds, as the sheet rounds them).
inline std::string format_time_left(uint32_t seconds) {
  char text[16];
  const uint32_t hours = seconds / 3600, minutes = (seconds / 60) % 60, secs = seconds % 60;
  if (hours > 0)
    std::snprintf(text, sizeof(text), "%u:%02u:%02u", static_cast<unsigned>(hours), static_cast<unsigned>(minutes),
                  static_cast<unsigned>(secs));
  else
    std::snprintf(text, sizeof(text), "%u:%02u", static_cast<unsigned>(minutes), static_cast<unsigned>(secs));
  return text;
}

inline std::string timer_card_text(TimerPhase phase, uint32_t seconds_left, const std::string &idle_label) {
  switch (phase) {
    case TimerPhase::RUNNING:
    case TimerPhase::PAUSED: return format_time_left(seconds_left);
    case TimerPhase::FINISHED: return "Done";
    case TimerPhase::IDLE: break;
  }
  return idle_label.empty() ? "Timer" : idle_label;
}

// ---------------------------------------------------------------------------
// Now playing (mock-up 01)
// ---------------------------------------------------------------------------

// The progress line moves at most this often (it is a small area, but the
// panel tears on frequent redraws).
inline constexpr uint32_t PROGRESS_PERIOD_MS = 5000;

inline const char *status_line(bool playing) { return playing ? "SPOTIFY \xC2\xB7 PLAYING" : "SPOTIFY \xC2\xB7 PAUSED"; }

// Width in pixels of the played part of a `width` pixel line.
inline int32_t progress_width(uint32_t position_ms, uint32_t duration_ms, int32_t width) {
  if (width <= 0 || duration_ms == 0) return 0;
  if (position_ms >= duration_ms) return width;
  return static_cast<int32_t>((static_cast<uint64_t>(position_ms) * static_cast<uint64_t>(width)) / duration_ms);
}

// The 120 x 120 cover thumbnail shrunk (area average, any size up to 120) to a
// `side` x `side` RGB565 picture with round corners of `radius` whose outside
// is the card colour `background` (0xRRGGBB): drawn as one opaque image, no
// blending. `out` must hold side * side * 2 bytes; it is written
// little-endian (LVGL's RGB565). Returns false for bad arguments.
inline bool rounded_cover(const uint8_t *thumb, int thumb_side, bool thumb_big_endian, int side, int radius,
                          uint32_t background, uint8_t *out) {
  if (!thumb || !out || thumb_side <= 0 || side <= 0 || side > thumb_side) return false;
  const uint32_t bg_r = (background >> 16) & 0xFF, bg_g = (background >> 8) & 0xFF, bg_b = background & 0xFF;
  for (int y = 0; y < side; ++y) {
    // Source rows [y0, y1) and columns [x0, x1) of this output pixel.
    const int y0 = y * thumb_side / side, y1 = (y + 1) * thumb_side / side;
    for (int x = 0; x < side; ++x) {
      const int x0 = x * thumb_side / side, x1 = (x + 1) * thumb_side / side;
      uint32_t r = 0, g = 0, b = 0, n = 0;
      for (int sy = y0; sy < (y1 > y0 ? y1 : y0 + 1); ++sy) {
        for (int sx = x0; sx < (x1 > x0 ? x1 : x0 + 1); ++sx) {
          const uint8_t *p = thumb + (static_cast<size_t>(sy) * thumb_side + sx) * 2;
          const uint16_t v = thumb_big_endian ? static_cast<uint16_t>((p[0] << 8) | p[1])
                                              : static_cast<uint16_t>((p[1] << 8) | p[0]);
          r += ((v >> 11) & 0x1F) * 255 / 31;
          g += ((v >> 5) & 0x3F) * 255 / 63;
          b += (v & 0x1F) * 255 / 31;
          ++n;
        }
      }
      r /= n;
      g /= n;
      b /= n;
      // Corner coverage, 0..16, sampled 4 x 4 inside the pixel.
      int cover = 16;
      if (radius > 0) {
        const int cx = x < radius ? radius : (x >= side - radius ? side - radius - 1 : -1);
        const int cy = y < radius ? radius : (y >= side - radius ? side - radius - 1 : -1);
        if (cx >= 0 && cy >= 0) {
          cover = 0;
          for (int j = 0; j < 4; ++j)
            for (int i = 0; i < 4; ++i) {
              const float dx = x + (i + 0.5f) / 4.0f - (cx + 0.5f);
              const float dy = y + (j + 0.5f) / 4.0f - (cy + 0.5f);
              if (dx * dx + dy * dy <= static_cast<float>(radius) * radius) ++cover;
            }
        }
      }
      r = (r * cover + bg_r * (16 - cover)) / 16;
      g = (g * cover + bg_g * (16 - cover)) / 16;
      b = (b * cover + bg_b * (16 - cover)) / 16;
      const uint16_t v = static_cast<uint16_t>(((r * 31 + 127) / 255) << 11 | ((g * 63 + 127) / 255) << 5 |
                                               ((b * 31 + 127) / 255));
      uint8_t *o = out + (static_cast<size_t>(y) * side + x) * 2;
      o[0] = static_cast<uint8_t>(v & 0xFF);
      o[1] = static_cast<uint8_t>(v >> 8);
    }
  }
  return true;
}

// Mixes two 0xRRGGBB colours; amount 0..255 of `b`.
inline uint32_t mix(uint32_t a, uint32_t b, uint32_t amount) {
  uint32_t out = 0;
  for (int shift = 0; shift <= 16; shift += 8) {
    const uint32_t ca = (a >> shift) & 0xFF, cb = (b >> shift) & 0xFF;
    out |= ((ca * (255 - amount) + cb * amount + 127) / 255) << shift;
  }
  return out;
}

}  // namespace espdesktop::widgets
