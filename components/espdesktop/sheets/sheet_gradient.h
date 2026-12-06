#pragma once

// Background of a sheet: one vertical two-colour gradient, as the pixel
// colours the panel can really show. No LVGL here, so the host tests can
// check it (tests/firmware/sheet_logic_test.cpp).
//
// The panel shows 5-6-5 bit colour, and a dark gradient crosses only a handful
// of those levels: drawn plainly it shows as about fifteen hard bands. So the
// gradient is ordered-dithered: near a level change, pixels alternate between
// the two neighbouring levels in an 8 x 8 Bayer pattern, with a different
// threshold offset for each channel. The pattern repeats every 8 pixels
// across, so a strip GRADIENT_TILE_WIDTH pixels wide and as tall as the sheet
// holds the whole background; the sheet host tiles that strip.

#include <cstddef>
#include <cstdint>

namespace espdesktop::sheets {

// Background presets (spec section 1).
enum class Background : uint8_t {
  COOL,   // navy: calculator, timer, TradingView, performance, settings
  CLAY,   // Claude
  WARM,   // tools, calendar, games
  SKY,    // weather
  GREEN,  // layouts
  NIGHT,  // neutral dark: the Spotify sheet while there is no cover to show
  APP,    // the default app pop-up (phase P6): tinted from the app's icon, see app_gradient()
};

struct Gradient {
  uint32_t top;     // 0xRRGGBB at the first row
  uint32_t bottom;  // 0xRRGGBB at the last row
};

// Colours of Background::APP: set by the default app sheet before it opens
// (main loop). Starts as the violet of mock-up 16.
inline Gradient &app_gradient() {
  static Gradient colours{0x4B2F9E, 0x0F0F16};
  return colours;
}

inline Gradient gradient(Background background) {
  switch (background) {
    case Background::COOL:
      return {0x16204A, 0x0F0F18};
    case Background::CLAY:
      return {0x4A2C1C, 0x15110F};
    case Background::WARM:
      return {0x4A2F1C, 0x17101A};
    case Background::SKY:
      return {0x3F7FD0, 0x2A4F93};
    case Background::GREEN:
      return {0x1C4A36, 0x0F1218};
    case Background::NIGHT:
      return {0x262A38, 0x0C0C12};
    case Background::APP:
      return app_gradient();
  }
  return {0x16204A, 0x0F0F18};
}

// Two periods of the dither pattern: fewer tiles to draw, still a small strip
// (16 x 480 pixels are 15 KB).
inline constexpr uint32_t GRADIENT_TILE_WIDTH = 16;

// The classic 8 x 8 ordered-dither matrix: every value 0..63 once.
inline constexpr uint8_t BAYER_8X8[8][8] = {
    {0, 32, 8, 40, 2, 34, 10, 42},  {48, 16, 56, 24, 50, 18, 58, 26}, {12, 44, 4, 36, 14, 46, 6, 38},
    {60, 28, 52, 20, 62, 30, 54, 22}, {3, 35, 11, 43, 1, 33, 9, 41},  {51, 19, 59, 27, 49, 17, 57, 25},
    {15, 47, 7, 39, 13, 45, 5, 37}, {63, 31, 55, 23, 61, 29, 53, 21},
};

// One channel of one row as a level with 16 fraction bits: `top` and `bottom`
// are 0..255, the result is 0..max_level << 16.
constexpr uint32_t gradient_level_q16(uint32_t top, uint32_t bottom, uint32_t row, uint32_t last_row,
                                      uint32_t max_level) {
  const uint64_t value = static_cast<uint64_t>(top) * (last_row - row) + static_cast<uint64_t>(bottom) * row;
  return static_cast<uint32_t>(value * max_level * 65536u / (static_cast<uint64_t>(last_row) * 255u));
}

// The level a pixel shows: the one below or the one above the exact value,
// chosen by the pixel's place in the dither matrix. `offset` (0..63) shifts
// the thresholds, so the three channels do not all step up on the same pixels.
constexpr uint32_t dithered_level(uint32_t level_q16, uint32_t x, uint32_t row, uint32_t offset,
                                  uint32_t max_level) {
  const uint32_t threshold = ((BAYER_8X8[row & 7u][x & 7u] + offset) & 63u) * 1024u + 512u;
  const uint32_t level = (level_q16 + threshold) >> 16;
  return level > max_level ? max_level : level;
}

// Fills one row of the background, `width` RGB565 pixels starting at x = 0,
// for a gradient that is `last_row + 1` rows tall.
inline void gradient_row(Gradient colours, uint32_t row, uint32_t last_row, uint16_t *pixels, size_t width) {
  if (pixels == nullptr) return;
  if (last_row == 0) last_row = 1;
  if (row > last_row) row = last_row;
  const uint32_t red = gradient_level_q16((colours.top >> 16) & 0xFF, (colours.bottom >> 16) & 0xFF, row, last_row, 31);
  const uint32_t green =
      gradient_level_q16((colours.top >> 8) & 0xFF, (colours.bottom >> 8) & 0xFF, row, last_row, 63);
  const uint32_t blue = gradient_level_q16(colours.top & 0xFF, colours.bottom & 0xFF, row, last_row, 31);
  for (size_t x = 0; x < width; ++x) {
    const uint32_t column = static_cast<uint32_t>(x);
    pixels[x] = static_cast<uint16_t>((dithered_level(red, column, row, 0, 31) << 11) |
                                      (dithered_level(green, column, row, 32, 63) << 5) |
                                      dithered_level(blue, column, row, 16, 31));
  }
}

}  // namespace espdesktop::sheets
