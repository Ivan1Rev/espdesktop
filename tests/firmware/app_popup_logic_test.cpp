// Host tests for the app pop-ups' pure logic
// (components/espdesktop/sheets/app_popup_logic.h): icon tint, folder order,
// tile layout, Claude usage wording and colours, chart scaling and layout.

#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "app_popup_logic.h"
#include "app_sheet_cards.h"

using namespace espdesktop::sheets;
using namespace espdesktop::sheets::app_popup;
using namespace espdesktop::app_sheet;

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

static void test_tint() {
  // 2 x 2 picture: two opaque pure-red pixels, two transparent blue ones.
  uint8_t pixels[4 * 3] = {};
  const uint16_t red = 0xF800, blue = 0x001F;
  const uint16_t colours[4] = {red, red, blue, blue};
  for (int i = 0; i < 4; ++i) {
    pixels[i * 2] = static_cast<uint8_t>(colours[i] & 0xFF);
    pixels[i * 2 + 1] = static_cast<uint8_t>(colours[i] >> 8);
  }
  pixels[8] = 255;
  pixels[9] = 255;
  pixels[10] = 0;
  pixels[11] = 0;
  uint32_t rgb = 0;
  CHECK(average_colour(pixels, 2, rgb));
  CHECK(rgb == 0xFF0000);
  // Fully transparent: no colour.
  pixels[8] = pixels[9] = 0;
  CHECK(!average_colour(pixels, 2, rgb));
  CHECK(!average_colour(nullptr, 2, rgb));

  const Gradient g = tint_gradient(0xFF0000);
  CHECK(g.top == 0x6A0000);
  CHECK(((g.bottom >> 16) & 0xFF) > 0x0F && (g.bottom & 0xFF) == 0x16);
  // A dark purple keeps its hue and is lifted to the same level.
  const Gradient purple = tint_gradient(0x201030);
  CHECK((purple.top & 0xFF) == 0x6A && ((purple.top >> 16) & 0xFF) == 0x46);
  // Black: nothing to tint with.
  CHECK(tint_gradient(0x050505).top == VIOLET.top);
}

static void test_order() {
  const auto a = ordered_cards("B,1,2,3,4,5,6,7", 7);
  CHECK(a.size() == 7 && a[0] == 0 && a[6] == 6);
  const auto b = ordered_cards("B,3,1w,,2", 3);
  CHECK(b.size() == 3 && b[0] == 2 && b[1] == 0 && b[2] == 1);
  // Unknown / repeated / out-of-range numbers ignored, missing cards appended.
  const auto c = ordered_cards("B,9,2,2,x", 3);
  CHECK(c.size() == 3 && c[0] == 1 && c[1] == 0 && c[2] == 2);
  CHECK(ordered_cards("", 2).size() == 2);
  CHECK(ordered_cards("1,2", 0).empty());
}

static void test_tiles() {
  CHECK(tile_layout(0).empty());
  const auto six = tile_layout(6);
  CHECK(six.size() == 6);
  CHECK(six[0].x == 13 && six[0].y == 196 && six[0].width == 146 && six[0].height == 132);
  CHECK(six[2].x + six[2].width == 13 + 3 * 146 + 2 * 8);  // centred: 1 px spare on each side
  CHECK(six[3].y == 196 + 132 + 8);
  // Two fixed tiles only: one centred row.
  const auto two = tile_layout(2);
  CHECK(two.size() == 2 && two[0].y == 196 && two[1].y == 196);
  CHECK(two[0].x - 12 == 12 + 456 - (two[1].x + two[1].width));
  // Four: 2 + 2, both rows centred.
  const auto four = tile_layout(4);
  CHECK(four.size() == 4 && four[1].y == 196 && four[2].y == 336 && four[0].x == four[2].x);
  // Five: 3 + 2.
  const auto five = tile_layout(5);
  CHECK(five.size() == 5 && five[2].y == 196 && five[3].y == 336 && five[3].x > five[0].x);
  CHECK(tile_layout(9).size() == 6);
}

static void test_usage() {
  CHECK(usage_bar_colour(0) == CLAY_BAR);
  CHECK(usage_bar_colour(79) == CLAY_BAR);
  CHECK(usage_bar_colour(80) == AMBER_BAR);
  CHECK(usage_bar_colour(94) == AMBER_BAR);
  CHECK(usage_bar_colour(95) == RED_BAR);
  CHECK(usage_bar_colour(100) == RED_BAR);

  const uint32_t now = 1796207580;
  CHECK(reset_text(now, now, 0, 9, 0, false) == "resets now");
  CHECK(reset_text(now, now + 30, 0, 9, 0, false) == "resets in 1 min");
  CHECK(reset_text(now, now + 45 * 60, 0, 9, 0, false) == "resets in 45 min");
  CHECK(reset_text(now, now + 3600, 0, 9, 0, false) == "resets in 1 h");
  CHECK(reset_text(now, now + 2 * 3600 + 14 * 60, 0, 9, 0, false) == "resets in 2 h 14 min");
  CHECK(reset_text(now, now + 2 * 3600 + 13 * 60 + 1, 0, 9, 0, false) == "resets in 2 h 14 min");
  CHECK(reset_text(now, now + 23 * 3600 + 59 * 60, 0, 9, 0, false) == "resets in 23 h 59 min");
  CHECK(reset_text(now, now + 3 * 86400, 0, 9, 0, false) == "resets Sunday 09:00");
  CHECK(reset_text(now, now + 3 * 86400, 3, 21, 5, false) == "resets Wednesday 21:05");
  CHECK(reset_text(now, now + 3 * 86400, 3, 21, 5, true) == "resets Wednesday 9:05 PM");
  CHECK(reset_text(now, now + 3 * 86400, 6, 0, 30, true) == "resets Saturday 12:30 AM");
}

static void test_chart() {
  CHECK(!chart_range(nullptr, 0).valid);
  // Ordinary range: margins of 6 %.
  const Ohlc normal[2] = {{100, 110, 90, 105}, {105, 120, 100, 118}};
  const PriceRange r = chart_range(normal, 2);
  CHECK(r.valid && r.low < 90 && r.high > 120);
  CHECK(std::fabs(r.low - (90 - 30 * 0.06)) < 1e-9 && std::fabs(r.high - (120 + 30 * 0.06)) < 1e-9);
  CHECK(price_y(r.high, r, 10, 200) == 10);
  CHECK(price_y(r.low, r, 10, 200) == 209);
  CHECK(price_y(1e9, r, 10, 200) == 10);   // clamped
  CHECK(price_y(-1e9, r, 10, 200) == 209);
  // Flat market / one doji: a visible span, value in the middle.
  const Ohlc flat[1] = {{4218.6f, 4218.6f, 4218.6f, 4218.6f}};
  const PriceRange f = chart_range(flat, 1);
  CHECK(f.valid && f.high > f.low);
  CHECK(std::abs(price_y(4218.6f, f, 0, 201) - 100) <= 1);
  // Tiny prices (forex-like, crypto fractions) and huge ones.
  const Ohlc tiny[2] = {{0.000012f, 0.000013f, 0.000011f, 0.000012f}, {0.000012f, 0.000014f, 0.000012f, 0.000013f}};
  const PriceRange t = chart_range(tiny, 2);
  CHECK(t.valid && t.high > t.low && price_y(0.000014f, t, 0, 100) < price_y(0.000011f, t, 0, 100));
  const Ohlc zero[1] = {{0, 0, 0, 0}};
  const PriceRange z = chart_range(zero, 1);
  CHECK(z.valid && z.high > z.low);
  const Ohlc huge[2] = {{9.9e8f, 1e9f, 9.8e8f, 9.95e8f}, {9.95e8f, 1e9f, 9.9e8f, 9.9e8f}};
  const PriceRange h = chart_range(huge, 2);
  CHECK(h.valid && price_y(1e9f, h, 0, 100) < price_y(9.8e8f, h, 0, 100));
  // Negative prices (a spread) still order correctly.
  const Ohlc negative[2] = {{-5, -1, -9, -2}, {-2, 3, -3, 2}};
  const PriceRange n = chart_range(negative, 2);
  CHECK(n.valid && n.low < -9 && n.high > 3 && price_y(3, n, 0, 100) < price_y(-9, n, 0, 100));

  // Columns: 40 candles fill 430 px from the right, inside the chart.
  const CandleColumn last = candle_column(39, 40, 12, 430);
  const CandleColumn first = candle_column(0, 40, 12, 430);
  CHECK(last.centre <= 12 + 430 && last.centre > 12 + 430 - 11);
  CHECK(first.centre >= 12 && first.centre < 12 + 11);
  CHECK(first.body_width % 2 == 1 && first.body_width <= 14 && first.body_width >= 1);
  CHECK(first.body_left + first.body_width / 2 == first.centre);
  // One candle: at most 40 px pitch, right side, body capped.
  const CandleColumn one = candle_column(0, 1, 12, 430);
  CHECK(one.centre == 12 + 430 - 20 && one.body_width == 13);
  CHECK(candle_column(0, 0, 0, 100).body_width == 1);
}

// Owner's note 19: the price scale on the right and the 1-minute pace.
static void test_price_scale() {
  CHECK(price_decimals("4,218.60", 0) == 2);
  CHECK(price_decimals("1.0531", 0) == 4);
  CHECK(price_decimals("91,234", 0) == 0);
  CHECK(price_decimals("0.000012", 0) == 6);
  CHECK(price_decimals("", 4218.6) == 2);
  CHECK(price_decimals(nullptr, 1.05) == 4);
  CHECK(price_decimals("\xE2\x80\x93", 0.5) == 6);

  char buffer[24];
  CHECK(std::string(format_price(4215, 2, buffer, sizeof(buffer))) == "4,215.00");
  CHECK(std::string(format_price(91500, 0, buffer, sizeof(buffer))) == "91,500");
  CHECK(std::string(format_price(1234567.891, 2, buffer, sizeof(buffer))) == "1,234,567.89");
  CHECK(std::string(format_price(1.05255, 4, buffer, sizeof(buffer))) == "1.0526" ||
        std::string(buffer) == "1.0525");
  CHECK(std::string(format_price(999.999, 2, buffer, sizeof(buffer))) == "1,000.00");
  CHECK(std::string(format_price(-1234.5, 1, buffer, sizeof(buffer))) == "-1,234.5");
  CHECK(std::string(format_price(-0.001, 2, buffer, sizeof(buffer))) == "0.00");
  CHECK(std::string(format_price(12, 0, buffer, sizeof(buffer))) == "12");
  char small[5];
  CHECK(std::string(format_price(4215, 2, small, sizeof(small))) == "4,21");  // cut, still terminated

  auto check_ticks = [](const PriceRange &range, int decimals, int want_decimals, int low = 4, int high = 6) {
    const PriceTicks t = price_ticks(range, decimals);
    CHECK(t.count >= low && t.count <= high);
    CHECK(t.decimals == want_decimals);
    for (int i = 0; i < t.count; ++i) {
      CHECK(t.values[i] >= range.low - 1e-9 && t.values[i] <= range.high + 1e-9);
      // A whole number of steps, and the step never finer than the last decimal.
      const double steps = t.values[i] / t.step;
      CHECK(std::fabs(steps - std::round(steps)) < 1e-6);
      if (i) CHECK(t.values[i] > t.values[i - 1]);
    }
    CHECK(t.step >= std::pow(10.0, -decimals) * 0.999);
  };
  // Gold, an hour of 1-minute candles; gold over a month; EURUSD; bitcoin.
  check_ticks({4210.2, 4219.9, true}, 2, 2);
  check_ticks({3980, 4260, true}, 2, 2);
  check_ticks({1.04812, 1.05391, true}, 4, 4);
  // 500 gives 7 levels, 1000 only 3: the closer to 5 with more levels wins.
  check_ticks({89250, 92710, true}, 2, 0, 7, 7);
  check_ticks({89250, 92010, true}, 2, 0);
  // Six decimals and a span of three last digits: only 3 levels exist.
  check_ticks({0.0000112, 0.0000141, true}, 6, 6, 3, 3);
  check_ticks({0.0000112, 0.0000171, true}, 6, 6);
  // A range narrower than the last decimal: few levels, never finer steps.
  const PriceTicks narrow = price_ticks({4218.601, 4218.609, true}, 2);
  CHECK(narrow.count == 0 || narrow.step >= 0.00999);
  CHECK(price_ticks({1, 1, true}, 2).count == 0);
  CHECK(price_ticks({1, 2, false}, 2).count == 0);
  // Every sensible span gives 3..7 levels.
  for (double span = 0.05; span < 50000; span *= 1.37) {
    const PriceTicks t = price_ticks({1000, 1000 + span, true}, 2);
    CHECK(t.count >= 3 && t.count <= 7);
  }

  // Labels: not under the tag, not off the plot, not on top of each other.
  const int32_t ys[5] = {400, 300, 200, 100, 4};  // lowest level at the bottom
  uint32_t mask = visible_tick_labels(ys, 5, 205, true, 16, 0, 410);
  CHECK((mask & (1u << 2)) == 0);  // 200 is under the tag at 205
  CHECK((mask & (1u << 4)) == 0);  // 4 would stick out at the top
  CHECK((mask & (1u << 0)) && (mask & (1u << 1)) && (mask & (1u << 3)));
  mask = visible_tick_labels(ys, 5, 0, false, 16, 0, 410);
  CHECK((mask & (1u << 2)) != 0);
  const int32_t close[3] = {130, 100, 95};
  mask = visible_tick_labels(close, 3, 0, false, 16, 0, 410);
  CHECK(mask == ((1u << 2) | (1u << 0)));  // 100 is too close to 95

  CHECK(chart_refresh_ms("1m") == 20000);
  CHECK(chart_refresh_ms("15m") == 60000);
  CHECK(chart_refresh_ms("1M") == 60000);
  CHECK(chart_refresh_ms("1H") == 60000);
  CHECK(chart_refresh_ms("") == 60000);
  CHECK(chart_refresh_ms(nullptr) == 60000);
}

int main() {
  test_tint();
  test_order();
  test_tiles();
  test_usage();
  test_chart();
  test_price_scale();
  if (failures) {
    std::cerr << failures << " of " << checks << " checks failed\n";
    return 1;
  }
  std::cout << "app_popup_logic_test: " << checks << " checks passed\n";
  return 0;
}
