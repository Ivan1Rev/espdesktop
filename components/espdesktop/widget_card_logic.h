#pragma once

// The `widget` card type (fork add-on, spec D1): rules that need no LVGL, so the
// host tests can run them. One card type, option `widget_kind` picks what it
// shows. Every kind is declared in the contract (product/v2/cards/widget.json);
// a kind that is not built yet draws a neutral placeholder (its icon and name)
// and does nothing on tap.
//
// Drawing and taps: widget_card.h / widget_card.cpp (one table of kinds) and one
// file per built kind (widget_now_playing.cpp, ...).

#include <algorithm>
#include <cmath>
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
  LAYOUTS,  // phase P9: opens the saved layouts sheet
};

struct KindInfo {
  Kind kind;
  const char *name;       // the widget_kind value
  const char *label;      // shown by the placeholder and the editor
  const char *icon_name;  // card icon (product/v2/icons.json name)
  bool built;             // drawn by its own code in this firmware
};

inline constexpr size_t KIND_COUNT = 10;

// The order of the contract's widget_kind values.
inline const KindInfo *kind_table() {
  static const KindInfo table[KIND_COUNT] = {
      {Kind::NOW_PLAYING, "now_playing", "Music", "Music", true},
      {Kind::TOOLS, "tools", "Games & tools", "Gamepad", true},
      {Kind::CLOCK, "clock", "Clock", "Clock", true},
      {Kind::CLOCK_ANALOG, "clock_analog", "Analog clock", "Progress Clock", true},
      {Kind::WEATHER, "weather", "Weather", "Forecast Sunny", true},
      {Kind::DATE, "date", "Date", "Calendar", true},
      {Kind::PERFORMANCE, "performance", "Performance", "Gauge", true},
      {Kind::SETTINGS, "settings", "Settings", "Settings", true},
      {Kind::TIMER, "timer", "Timer", "Timer", true},
      {Kind::LAYOUTS, "layouts", "Layouts", "View Grid", true},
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
  for (const char *flag : {"widget_seconds", "widget_am_pm", "widget_no_date", "widget_cover", "widget_details"})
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
// Clock, analog clock and date (phase P1b, mock-up 02)
// ---------------------------------------------------------------------------

// A tap on these kinds opens the calendar sheet, when this firmware has one
// (looked up by name at tap time; phase P7 adds it).
// A tap on the weather widget opens the weather sheet (phase P3).
inline bool opens_weather(Kind kind) { return kind == Kind::WEATHER; }
// A tap on the performance widget opens the "This PC" sheet (phase P7).
inline bool opens_performance(Kind kind) { return kind == Kind::PERFORMANCE; }

inline bool opens_calendar(Kind kind) {
  return kind == Kind::CLOCK || kind == Kind::CLOCK_ANALOG || kind == Kind::DATE;
}

// The clock follows the panel's 12 / 24-hour setting; "Show AM / PM" asks for
// the 12-hour time with its suffix whatever that setting says.
inline bool clock_uses_12h(bool panel_12h, bool am_pm) { return panel_12h || am_pm; }

struct ClockParts {
  char main[12]{};    // "2:34", "12:34" (12-hour) or "14:34", "09:05" (24-hour)
  char seconds[8]{};  // ":07"
  char suffix[4]{};   // "AM" / "PM", or "" (24-hour, or the suffix is not wanted)
};

inline ClockParts clock_parts(int hour, int minute, int second, bool use_12h, bool am_pm) {
  ClockParts parts;
  hour = ((hour % 24) + 24) % 24;
  minute = ((minute % 60) + 60) % 60;
  second = ((second % 60) + 60) % 60;
  if (use_12h) {
    const int hour12 = hour % 12 == 0 ? 12 : hour % 12;
    std::snprintf(parts.main, sizeof(parts.main), "%d:%02d", hour12, minute);
    if (am_pm) std::snprintf(parts.suffix, sizeof(parts.suffix), "%s", hour >= 12 ? "PM" : "AM");
  } else {
    std::snprintf(parts.main, sizeof(parts.main), "%02d:%02d", hour, minute);
  }
  std::snprintf(parts.seconds, sizeof(parts.seconds), ":%02d", second);
  return parts;
}

// Before the panel has the time (no NTP yet).
inline constexpr const char *CLOCK_UNKNOWN = "--:--";

// Names (English; the panel's text fonts are Latin). `weekday` 0 = Sunday as
// struct tm's tm_wday, `month` 0 = January as tm_mon.
inline const char *weekday_name(int weekday) {
  static const char *const names[7] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
  return names[((weekday % 7) + 7) % 7];
}

inline const char *weekday_short(int weekday) {
  static const char *const names[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  return names[((weekday % 7) + 7) % 7];
}

// "WED": the red line on top of the date widget.
inline const char *weekday_caps(int weekday) {
  static const char *const names[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
  return names[((weekday % 7) + 7) % 7];
}

inline const char *month_name(int month) {
  static const char *const names[12] = {"January", "February", "March",     "April",   "May",      "June",
                                        "July",    "August",   "September", "October", "November", "December"};
  return names[((month % 12) + 12) % 12];
}

inline const char *month_short(int month) {
  static const char *const names[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  return names[((month % 12) + 12) % 12];
}

// "Wednesday 2 December" (wide clock), "Wed 2 Dec" (narrow clock).
inline std::string long_date(int weekday, int day, int month) {
  return std::string(weekday_name(weekday)) + " " + std::to_string(day) + " " + month_name(month);
}

inline std::string short_date(int weekday, int day, int month) {
  return std::string(weekday_short(weekday)) + " " + std::to_string(day) + " " + month_short(month);
}

// "December 2026" (the bottom line of a wide date widget).
inline std::string month_year(int month, int year) { return std::string(month_name(month)) + " " + std::to_string(year); }

// --- Digital clock layout -------------------------------------------------
// The card tries a few font sizes, biggest first, and takes the first that
// fits: the time on one line with the seconds and AM / PM after it (INLINE,
// mock-up 02), or the seconds and AM / PM on a smaller line under the time
// (STACKED, narrow cards). The firmware measures the fonts; the choice is
// here so the host tests can check it.

enum class ClockArrangement : uint8_t { INLINE, STACKED };

struct ClockTier {
  bool available{false};
  int32_t main_w{0};    // widest time ("00:00") in the time font
  int32_t main_h{0};    // digit height of the time font
  int32_t second_w{0};  // ":00" in the seconds font
  int32_t second_h{0};  // digit height of the seconds font
  int32_t suffix_w{0};  // gap + "PM" in the suffix font
  int32_t date_w{0};    // the date line (as it will be shown)
  int32_t date_h{0};    // cap height + descent of the date font
  int32_t gap{0};       // between the time and the line under it
};

struct ClockChoice {
  int tier{-1};  // index into the tiers, -1: none fits (the caller takes the smallest, stacked)
  ClockArrangement arrangement{ClockArrangement::INLINE};
};

inline int32_t clock_inline_width(const ClockTier &t, bool seconds, bool suffix) {
  return t.main_w + (seconds ? t.second_w : 0) + (suffix ? t.suffix_w : 0);
}

inline int32_t clock_second_line_width(const ClockTier &t, bool seconds, bool suffix) {
  return (seconds ? t.second_w : 0) + (suffix ? t.suffix_w : 0);
}

inline int32_t clock_block_height(const ClockTier &t, ClockArrangement arrangement, bool seconds, bool suffix,
                                  bool date) {
  int32_t height = t.main_h;
  if (arrangement == ClockArrangement::STACKED && (seconds || suffix)) height += t.gap + t.second_h;
  if (date) height += t.gap + t.date_h;
  return height;
}

// `max_main_h`: the time's digits may not be taller than this (keeps the time
// at the mock-up's size on a 136 px card instead of filling it).
inline ClockChoice choose_clock_layout(const ClockTier *tiers, size_t count, int32_t width, int32_t height,
                                       int32_t max_main_h, bool seconds, bool suffix, bool date) {
  for (size_t i = 0; i < count; ++i) {
    const ClockTier &t = tiers[i];
    if (!t.available || t.main_h > max_main_h) continue;
    if (date && t.date_w > width) continue;
    if (clock_inline_width(t, seconds, suffix) <= width &&
        clock_block_height(t, ClockArrangement::INLINE, seconds, suffix, date) <= height)
      return {static_cast<int>(i), ClockArrangement::INLINE};
    if ((seconds || suffix) && t.main_w <= width && clock_second_line_width(t, seconds, suffix) <= width &&
        clock_block_height(t, ClockArrangement::STACKED, seconds, suffix, date) <= height)
      return {static_cast<int>(i), ClockArrangement::STACKED};
  }
  return {};
}

// --- Analog clock ---------------------------------------------------------
// Angles in tenths of a degree, clockwise from 12 o'clock.
inline int32_t hour_hand_angle(int hour, int minute) { return ((hour % 12) * 300) + (minute % 60) * 5; }
inline int32_t minute_hand_angle(int minute) { return (minute % 60) * 60; }
inline int32_t second_hand_angle(int second) { return (second % 60) * 60; }

struct HandGeometry {
  int32_t x1{0}, y1{0}, x2{0}, y2{0};             // tail end and tip
  int32_t left{0}, top{0}, right{0}, bottom{0};  // what drawing it covers (inclusive)
};

// A hand from `tail` px behind the centre to `length` px in front of it, `width`
// px thick with round ends. The box is all a move of the hand redraws.
inline HandGeometry hand_geometry(int32_t cx, int32_t cy, int32_t angle_tenths, int32_t length, int32_t tail,
                                  int32_t width) {
  const double radians = static_cast<double>(angle_tenths) * 3.14159265358979323846 / 1800.0;
  const double dx = std::sin(radians), dy = -std::cos(radians);
  HandGeometry g;
  g.x1 = cx - static_cast<int32_t>(std::lround(dx * tail));
  g.y1 = cy - static_cast<int32_t>(std::lround(dy * tail));
  g.x2 = cx + static_cast<int32_t>(std::lround(dx * length));
  g.y2 = cy + static_cast<int32_t>(std::lround(dy * length));
  const int32_t half = width / 2 + 2;  // round caps and anti-aliasing
  g.left = (g.x1 < g.x2 ? g.x1 : g.x2) - half;
  g.right = (g.x1 > g.x2 ? g.x1 : g.x2) + half;
  g.top = (g.y1 < g.y2 ? g.y1 : g.y2) - half;
  g.bottom = (g.y1 > g.y2 ? g.y1 : g.y2) + half;
  return g;
}

// ---------------------------------------------------------------------------
// Now playing (mock-up 01)
// ---------------------------------------------------------------------------

// The progress line moves at most this often (it is a small area, but the
// panel tears on frequent redraws).
inline constexpr uint32_t PROGRESS_PERIOD_MS = 5000;

inline const char *status_line(bool playing) { return playing ? "SPOTIFY \xC2\xB7 PLAYING" : "SPOTIFY \xC2\xB7 PAUSED"; }

// Phase N15 (Music widget): "SOUNDCLOUD · PLAYING". The source's name in
// capitals, limited to what the 13 px status font has (A-Z, 0-9, space) and to
// 14 letters; "MUSIC" when there is no usable name.
inline std::string music_status_line(const std::string &source, bool playing) {
  std::string name;
  bool space = false;
  for (const char raw : source) {
    char c = raw;
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    const bool keep = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    if (!keep) {
      space = !name.empty();
      continue;
    }
    if (space) name += ' ';
    space = false;
    name += c;
    if (name.size() >= 14) break;
  }
  while (!name.empty() && name.back() == ' ') name.pop_back();
  if (name.empty()) name = "MUSIC";
  return name + (playing ? " \xC2\xB7 PLAYING" : " \xC2\xB7 PAUSED");
}

// The Music widget's icon (phase N15, owner's note 15): our own rounded
// square with a warm red-pink gradient (the white note is a font glyph drawn
// on top). Colours from top to bottom; written like rounded_cover (RGB565
// little-endian, corners blended into `background`), ordered-dithered so the
// gradient shows no bands on the 5-6-5 panel.
inline constexpr uint32_t MUSIC_ICON_TOP = 0xFF6F86;
inline constexpr uint32_t MUSIC_ICON_BOTTOM = 0xEE2A4B;
inline constexpr uint32_t MUSIC_ACCENT = 0xFF6F86;  // status line and bars

inline bool music_icon(int side, int radius, uint32_t background, uint8_t *out) {
  if (!out || side <= 0) return false;
  static const uint8_t BAYER[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
  const uint32_t bg_r = (background >> 16) & 0xFF, bg_g = (background >> 8) & 0xFF, bg_b = background & 0xFF;
  const int tr = (MUSIC_ICON_TOP >> 16) & 0xFF, tg = (MUSIC_ICON_TOP >> 8) & 0xFF, tb = MUSIC_ICON_TOP & 0xFF;
  const int br = (MUSIC_ICON_BOTTOM >> 16) & 0xFF, bgc = (MUSIC_ICON_BOTTOM >> 8) & 0xFF,
            bb = MUSIC_ICON_BOTTOM & 0xFF;
  for (int y = 0; y < side; ++y) {
    // Slightly diagonal: a little lighter to the top left.
    for (int x = 0; x < side; ++x) {
      const int t = side > 1 ? (y * 3 + x) * 1024 / ((side - 1) * 4) : 0;  // 0..1024
      int r = tr + (br - tr) * t / 1024, g = tg + (bgc - tg) * t / 1024, b = tb + (bb - tb) * t / 1024;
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
      r = (r * cover + static_cast<int>(bg_r) * (16 - cover)) / 16;
      g = (g * cover + static_cast<int>(bg_g) * (16 - cover)) / 16;
      b = (b * cover + static_cast<int>(bg_b) * (16 - cover)) / 16;
      // Dither: an offset of up to one 5- / 6-bit step before truncating.
      const int d = BAYER[y & 3][x & 3];
      const int r5 = std::min(31, (r * 31 + d * 16) / 255);
      const int g6 = std::min(63, (g * 63 + ((d + 8) & 15) * 16) / 255);
      const int b5 = std::min(31, (b * 31 + ((d + 4) & 15) * 16) / 255);
      const uint16_t v = static_cast<uint16_t>(r5 << 11 | g6 << 5 | b5);
      uint8_t *o = out + (static_cast<size_t>(y) * side + x) * 2;
      o[0] = static_cast<uint8_t>(v & 0xFF);
      o[1] = static_cast<uint8_t>(v >> 8);
    }
  }
  return true;
}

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
