#pragma once

// App pop-ups (fork add-on, phase P6): the pure maths behind the default app
// sheet, the Claude usage sheet and the TradingView chart sheet. No LVGL, no
// ESPHome: host tested by tests/firmware/app_popup_logic_test.cpp.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "sheet_gradient.h"

namespace espdesktop::sheets::app_popup {

// ---------------------------------------------------------------------------
// Default app sheet (mock-up 16)
// ---------------------------------------------------------------------------

// The violet of the mock-up, used when the app has no icon picture.
inline constexpr Gradient VIOLET{0x4B2F9E, 0x0F0F16};

// The sheet's gradient from the icon's average colour: the hue kept, the top
// brought to a fixed dark-but-coloured level (brightest channel 0x6A), the
// bottom near black with a trace of it. A grey icon gives a grey sheet; a
// black one (nothing to tint with) the violet preset.
inline Gradient tint_gradient(uint32_t average_rgb) {
  const uint32_t r = (average_rgb >> 16) & 0xFF, g = (average_rgb >> 8) & 0xFF, b = average_rgb & 0xFF;
  uint32_t top = r > g ? r : g;
  if (b > top) top = b;
  if (top < 24) return VIOLET;
  constexpr uint32_t TOP_LEVEL = 0x6A;
  auto scale = [&](uint32_t c) { return c * TOP_LEVEL / top; };
  const uint32_t tr = scale(r), tg = scale(g), tb = scale(b);
  // Bottom: 12 % of the top colour over #0F0F16.
  auto bottom = [](uint32_t c, uint32_t base) { return base + (c * 12) / 100; };
  const uint32_t br = bottom(tr, 0x0F), bg = bottom(tg, 0x0F), bb = bottom(tb, 0x16);
  return {(tr << 16) | (tg << 8) | tb, ((br > 0xFF ? 0xFF : br) << 16) | ((bg > 0xFF ? 0xFF : bg) << 8) |
                                           (bb > 0xFF ? 0xFF : bb)};
}

// Grid of glass tiles under the app's name: three columns, two rows, the
// rows centred. Tiles are filled row by row; with four tiles the rows are
// 2 + 2 (a lone tile under three looks lost).
struct TileBox {
  int32_t x{0}, y{0}, width{0}, height{0};
};
inline constexpr int32_t TILE_AREA_X = 12;
inline constexpr int32_t TILE_AREA_Y = 196;
inline constexpr int32_t TILE_AREA_WIDTH = 456;
inline constexpr int32_t TILE_AREA_HEIGHT = 272;
inline constexpr int32_t TILE_GAP = 8;
inline constexpr int32_t TILE_WIDTH = (TILE_AREA_WIDTH - 2 * TILE_GAP) / 3;   // 146
inline constexpr int32_t TILE_HEIGHT = (TILE_AREA_HEIGHT - TILE_GAP) / 2;      // 132

inline std::vector<TileBox> tile_layout(size_t tiles) {
  std::vector<TileBox> out;
  if (tiles == 0) return out;
  if (tiles > 6) tiles = 6;
  size_t first_row = tiles <= 3 ? tiles : (tiles == 4 ? 2 : 3);
  const size_t rows[2] = {first_row, tiles - first_row};
  for (int row = 0; row < 2; ++row) {
    const size_t n = rows[row];
    if (n == 0) continue;
    const int32_t width = static_cast<int32_t>(n) * TILE_WIDTH + static_cast<int32_t>(n - 1) * TILE_GAP;
    const int32_t x0 = TILE_AREA_X + (TILE_AREA_WIDTH - width) / 2;
    for (size_t i = 0; i < n; ++i)
      out.push_back({x0 + static_cast<int32_t>(i) * (TILE_WIDTH + TILE_GAP),
                     TILE_AREA_Y + row * (TILE_HEIGHT + TILE_GAP), TILE_WIDTH, TILE_HEIGHT});
  }
  return out;
}

// ---------------------------------------------------------------------------
// Claude usage sheet (mock-up 07)
// ---------------------------------------------------------------------------

inline constexpr uint32_t CLAY_BAR = 0xE8956B;
inline constexpr uint32_t AMBER_BAR = 0xFFB340;
inline constexpr uint32_t RED_BAR = 0xFF5E57;

inline uint32_t usage_bar_colour(uint32_t percent) {
  if (percent >= 95) return RED_BAR;
  if (percent >= 80) return AMBER_BAR;
  return CLAY_BAR;
}

inline const char *weekday_name(int wday) {
  static const char *const NAMES[7] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
  return wday >= 0 && wday < 7 ? NAMES[wday] : "";
}

// "resets in 45 min" under an hour, "resets in 2 h 14 min" under a day,
// "resets Sunday 09:00" (or "Sunday 9:00 AM") otherwise. The weekday and the
// clock time are the reset moment on the panel's own clock (localtime of
// resets_at), passed in so this stays pure. Minutes are rounded up, so the
// text never says 0 min while the window is still open.
inline std::string reset_text(uint32_t now, uint32_t resets_at, int wday, int hour, int minute, bool use_12h) {
  if (resets_at <= now) return "resets now";
  const uint32_t left = resets_at - now;
  const uint32_t minutes = (left + 59) / 60;
  char buffer[48];
  if (minutes < 60) {
    std::snprintf(buffer, sizeof(buffer), "resets in %u min", static_cast<unsigned>(minutes));
  } else if (left < 24u * 3600u) {
    const unsigned h = static_cast<unsigned>(minutes / 60), m = static_cast<unsigned>(minutes % 60);
    if (m == 0)
      std::snprintf(buffer, sizeof(buffer), "resets in %u h", h);
    else
      std::snprintf(buffer, sizeof(buffer), "resets in %u h %u min", h, m);
  } else if (use_12h) {
    const int h12 = hour % 12 == 0 ? 12 : hour % 12;
    std::snprintf(buffer, sizeof(buffer), "resets %s %d:%02d %s", weekday_name(wday), h12, minute,
                  hour < 12 ? "AM" : "PM");
  } else {
    std::snprintf(buffer, sizeof(buffer), "resets %s %02d:%02d", weekday_name(wday), hour, minute);
  }
  return buffer;
}

// ---------------------------------------------------------------------------
// TradingView chart sheet (mock-up 06)
// ---------------------------------------------------------------------------

struct Ohlc {
  float o{0}, h{0}, l{0}, c{0};
};

struct PriceRange {
  double low{0};
  double high{0};
  bool valid{false};
};

// The visible candles' lowest low and highest high plus 6 % of the span on
// both sides. A flat market (or a single doji) gets a span of 0.2 % of the
// price (at least 1e-6), so it draws as a line in the middle.
inline PriceRange chart_range(const Ohlc *candles, size_t count) {
  PriceRange range;
  if (!candles || count == 0) return range;
  double lo = 0, hi = 0;
  bool any = false;
  for (size_t i = 0; i < count; ++i) {
    const double values[4] = {candles[i].o, candles[i].h, candles[i].l, candles[i].c};
    for (double v : values) {
      if (!std::isfinite(v)) continue;
      if (!any) {
        lo = hi = v;
        any = true;
      } else {
        if (v < lo) lo = v;
        if (v > hi) hi = v;
      }
    }
  }
  if (!any) return range;
  double span = hi - lo;
  if (span <= 0) {
    span = std::fabs(hi) * 0.002;
    if (span < 1e-6) span = 1e-6;
    lo -= span / 2;
    hi += span / 2;
  }
  const double margin = (hi - lo) * 0.06;
  range.low = lo - margin;
  range.high = hi + margin;
  range.valid = true;
  return range;
}

// Pixel row of a price inside a chart `height` pixels tall that starts at
// `top`; higher prices are higher up. Clamped to the chart.
inline int32_t price_y(double value, const PriceRange &range, int32_t top, int32_t height) {
  if (!range.valid || height <= 1 || !(range.high > range.low)) return top + height / 2;
  double t = (range.high - value) / (range.high - range.low);
  if (!(t >= 0)) t = 0;
  if (t > 1) t = 1;
  return top + static_cast<int32_t>(std::lround(t * (height - 1)));
}

// Horizontal place of candle i of n in a chart `width` pixels wide starting
// at `left`: the candles fill the width from the right edge with one pitch
// per candle (at most 40 px), so a short history sits at the right like a
// live chart. Body width 60 % of the pitch, at least 1 and at most 14 px, odd
// so the wick is centred.
struct CandleColumn {
  int32_t centre{0};
  int32_t body_left{0};
  int32_t body_width{1};
};

inline CandleColumn candle_column(size_t index, size_t count, int32_t left, int32_t width) {
  CandleColumn column;
  if (count == 0 || width <= 0) return column;
  double pitch = static_cast<double>(width) / static_cast<double>(count);
  if (pitch > 40) pitch = 40;
  const double right = static_cast<double>(left + width);
  const double centre = right - pitch * (static_cast<double>(count - index) - 0.5);
  int32_t body = static_cast<int32_t>(pitch * 0.6);
  if (body > 14) body = 14;
  if (body < 1) body = 1;
  if (body % 2 == 0) body -= 1;
  if (body < 1) body = 1;
  column.centre = static_cast<int32_t>(std::lround(centre));
  column.body_left = column.centre - body / 2;
  column.body_width = body;
  return column;
}

// ---------------------------------------------------------------------------
// Price scale on the right of the chart (owner's note 19)
// ---------------------------------------------------------------------------

// Decimals of a price the companion formatted ("4,218.60" -> 2, "1.0531" ->
// 4, "91,234" -> 0). Without a usable text: from the size of `fallback_value`
// (2 from 100 up, 4 from 1, 6 below), the companion's own rule.
inline int price_decimals(const char *text, double fallback_value) {
  if (text) {
    bool digit = false;
    int after = -1;
    for (const char *p = text; *p; ++p) {
      if (*p >= '0' && *p <= '9') {
        digit = true;
        if (after >= 0) ++after;
      } else if (*p == '.') {
        if (after >= 0) break;
        after = 0;
      }
    }
    if (digit) return after < 0 ? 0 : (after > 6 ? 6 : after);
  }
  const double size = std::fabs(fallback_value);
  if (size >= 100) return 2;
  if (size >= 1) return 4;
  return 6;
}

// "4,215.00", "-0.000120", "91,500": fixed decimals (0..6) with thousands
// separators, the way the companion writes prices. Returns `out`.
inline char *format_price(double value, int decimals, char *out, size_t size) {
  if (!out || size == 0) return out;
  if (decimals < 0) decimals = 0;
  if (decimals > 6) decimals = 6;
  char raw[40];
  if (!std::isfinite(value)) value = 0;
  std::snprintf(raw, sizeof(raw), "%.*f", decimals, value);
  // "-0.00" reads as a fall: a rounded zero has no sign.
  const char *digits = raw;
  bool negative = false;
  if (*digits == '-') {
    ++digits;
    for (const char *p = digits; *p; ++p)
      if (*p >= '1' && *p <= '9') negative = true;
  }
  size_t whole = 0;
  while (digits[whole] && digits[whole] != '.') ++whole;
  size_t n = 0;
  auto put = [&](char c) {
    if (n + 1 < size) out[n++] = c;
  };
  if (negative) put('-');
  for (size_t i = 0; i < whole; ++i) {
    if (i && (whole - i) % 3 == 0) put(',');
    put(digits[i]);
  }
  for (const char *p = digits + whole; *p; ++p) put(*p);
  out[n] = '\0';
  return out;
}

// Round-number levels for the scale: a step of 1, 2, 2.5 or 5 times a power
// of ten, never finer than the price's last decimal, chosen so that 4 to 6
// levels fall inside the range (as close to 5 as the steps allow; 3 or 7 only
// when no step gives 4..6). The levels run from the lowest up.
struct PriceTicks {
  double step{0};
  int count{0};
  double values[8]{};
  int decimals{0};  // decimals the labels are written with
};

inline PriceTicks price_ticks(const PriceRange &range, int price_decimals_value) {
  PriceTicks ticks;
  if (!range.valid || !(range.high > range.low) || !std::isfinite(range.high) || !std::isfinite(range.low))
    return ticks;
  if (price_decimals_value < 0) price_decimals_value = 0;
  if (price_decimals_value > 6) price_decimals_value = 6;
  const double finest = std::pow(10.0, -price_decimals_value);
  const double span = range.high - range.low;
  auto levels = [&](double step) {
    const double first = std::ceil(range.low / step - 1e-9);
    const double last = std::floor(range.high / step + 1e-9);
    return last >= first ? static_cast<int>(last - first) + 1 : 0;
  };
  double best_step = 0;
  int best_count = 0;
  int best_score = 1 << 30;
  const double multipliers[4] = {1, 2, 2.5, 5};
  int exponent = static_cast<int>(std::floor(std::log10(span / 5.0))) - 1;
  for (int e = exponent; e <= exponent + 3; ++e) {
    const double magnitude = std::pow(10.0, e);
    for (double m : multipliers) {
      const double step = m * magnitude;
      if (step < finest * 0.999) continue;
      // 2.5 at the finest decimal would need one more decimal.
      if (m == 2.5 && magnitude < finest * 9.99) continue;
      const int count = levels(step);
      if (count < 2 || count > 8) continue;
      const int score = count >= 4 && count <= 6 ? std::abs(count - 5) : 10 + std::abs(count - 5);
      if (score < best_score) {
        best_score = score;
        best_step = step;
        best_count = count;
      }
    }
  }
  if (best_count == 0) return ticks;
  if (best_count > 8) best_count = 8;
  ticks.step = best_step;
  ticks.count = best_count;
  const double first = std::ceil(range.low / best_step - 1e-9);
  for (int i = 0; i < best_count; ++i) ticks.values[i] = (first + i) * best_step;
  // Labels keep the symbol's precision; above 10,000 (bitcoin) whole steps
  // drop the decimals, which only widen the column.
  ticks.decimals = price_decimals_value;
  const double top = std::fabs(range.high) > std::fabs(range.low) ? std::fabs(range.high) : std::fabs(range.low);
  if (top >= 10000 && best_step >= 1) ticks.decimals = 0;
  return ticks;
}

// The levels that get a label: none closer than `gap` pixels to the
// last-price tag at `tag_y` (TradingView hides the ones under it) and none
// whose label would leave the plot (`top`..`top + height`, label `label_height`
// tall, centred on its line). `ys[i]` is the pixel row of level i. Returns a
// bit mask of the levels to label.
inline uint32_t visible_tick_labels(const int32_t *ys, int count, int32_t tag_y, bool has_tag, int32_t label_height,
                                    int32_t top, int32_t height) {
  uint32_t mask = 0;
  int32_t last_y = INT32_MIN / 2;
  for (int i = count - 1; i >= 0; --i) {  // from the top of the chart down
    const int32_t y = ys[i];
    if (y - label_height / 2 < top || y + (label_height + 1) / 2 > top + height) continue;
    if (has_tag && std::abs(y - tag_y) < label_height + 2) continue;
    if (y - last_y < label_height + 2) continue;
    mask |= 1u << i;
    last_y = y;
  }
  return mask;
}

// How often the open chart asks for fresh data: every 20 s on the 1-minute
// chart, every 60 s on the others (owner's note 19).
inline uint32_t chart_refresh_ms(const char *timeframe) {
  return timeframe && timeframe[0] == '1' && timeframe[1] == 'm' && timeframe[2] == '\0' ? 20000u : 60000u;
}

}  // namespace espdesktop::sheets::app_popup
