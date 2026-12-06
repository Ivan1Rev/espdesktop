#pragma once

// Pixel work on the Spotify cover (fork add-on), kept free of LVGL and ESPHome
// so the host tests can check it (tests/firmware/now_playing_art_test.cpp).
//
// The now-playing sheet shows the 480 x 480 cover as its background, with a
// frosted-glass panel over the lower part. This panel cannot blur or blend
// anything while it draws (a full-screen blend is far too slow), so the glass
// is painted INTO the cover once, right after the JPEG is decoded:
//   1. a 120 x 120 thumbnail of the clean cover (4 x 4 box average), kept for
//      the now-playing widget and the headers of the other views;
//   2. the cover's average colour (background of the up-next / lyrics views);
//   3. inside the panel's rounded rectangle the pixels are replaced by a
//      blurred, darkened copy of what was there, with a one-pixel lighter
//      border. The blur is done on the small copy and scaled back up with
//      bilinear interpolation: a wide blur has no detail a quarter-size image
//      cannot hold, and it costs a sixteenth of the work. The result is
//      ordered-dithered, because a smooth dark area shows hard bands in
//      5-6-5 bit colour otherwise.
// After that the sheet draws text and buttons straight onto the picture.
//
// CoverBaker cuts the work into small steps so the main loop never stalls.
// Pixels are RGB565, two bytes each, in the byte order the caller names.

#include <cstddef>
#include <cstdint>

#include "sheet_gradient.h"

namespace espdesktop::now_playing::art {

struct Rgb {
  uint8_t r{0};
  uint8_t g{0};
  uint8_t b{0};
};

constexpr bool operator==(const Rgb &a, const Rgb &b) { return a.r == b.r && a.g == b.g && a.b == b.b; }

inline constexpr int COVER_SIDE = 480;
inline constexpr int THUMB_SCALE = 4;
inline constexpr int THUMB_SIDE = COVER_SIDE / THUMB_SCALE;
inline constexpr size_t COVER_BYTES = static_cast<size_t>(COVER_SIDE) * COVER_SIDE * 2;
inline constexpr size_t THUMB_BYTES = static_cast<size_t>(THUMB_SIDE) * THUMB_SIDE * 2;
// The working copy the blur runs on: the thumbnail with 8 bits per channel.
inline constexpr size_t SMALL_BYTES = static_cast<size_t>(THUMB_SIDE) * THUMB_SIDE * 3;
// Two rows of the small copy, stretched to the cover's width (3 channels).
inline constexpr size_t LINE_WORDS = static_cast<size_t>(COVER_SIDE) * 3 * 2;

// ---------------------------------------------------------------------------
// Pixels and colours
// ---------------------------------------------------------------------------

constexpr uint16_t load_pixel(const uint8_t *p, bool big_endian) {
  return big_endian ? static_cast<uint16_t>((p[0] << 8) | p[1]) : static_cast<uint16_t>((p[1] << 8) | p[0]);
}

constexpr void store_pixel(uint8_t *p, uint16_t value, bool big_endian) {
  if (big_endian) {
    p[0] = static_cast<uint8_t>(value >> 8);
    p[1] = static_cast<uint8_t>(value);
  } else {
    p[0] = static_cast<uint8_t>(value);
    p[1] = static_cast<uint8_t>(value >> 8);
  }
}

// 5-6-5 to 8 bits per channel, exactly rounded.
constexpr Rgb expand(uint16_t value) {
  return Rgb{static_cast<uint8_t>((((value >> 11) & 31u) * 527u + 23u) >> 6),
             static_cast<uint8_t>((((value >> 5) & 63u) * 259u + 33u) >> 6),
             static_cast<uint8_t>(((value & 31u) * 527u + 23u) >> 6)};
}

constexpr uint16_t pack(Rgb colour) {
  return static_cast<uint16_t>((((colour.r * 249u + 1014u) >> 11) << 11) | (((colour.g * 253u + 505u) >> 10) << 5) |
                               ((colour.b * 249u + 1014u) >> 11));
}

constexpr uint32_t to_hex(Rgb colour) {
  return (static_cast<uint32_t>(colour.r) << 16) | (static_cast<uint32_t>(colour.g) << 8) | colour.b;
}

constexpr Rgb from_hex(uint32_t rgb) {
  return Rgb{static_cast<uint8_t>(rgb >> 16), static_cast<uint8_t>(rgb >> 8), static_cast<uint8_t>(rgb)};
}

// Perceived brightness, 0..255.
constexpr uint32_t luma(Rgb colour) { return (colour.r * 77u + colour.g * 150u + colour.b * 29u + 128u) >> 8; }

// `amount_q8` of 0 gives a, 256 gives b.
constexpr Rgb mix(Rgb a, Rgb b, uint32_t amount_q8) {
  if (amount_q8 > 256u) amount_q8 = 256u;
  const uint32_t keep = 256u - amount_q8;
  return Rgb{static_cast<uint8_t>((a.r * keep + b.r * amount_q8 + 128u) >> 8),
             static_cast<uint8_t>((a.g * keep + b.g * amount_q8 + 128u) >> 8),
             static_cast<uint8_t>((a.b * keep + b.b * amount_q8 + 128u) >> 8)};
}

// How the glass treats the blurred picture under it.
struct GlassLook {
  uint8_t blur_radius{3};      // box radius in thumbnail pixels (four times that on screen)
  uint8_t blur_passes{3};      // three box passes are close to a Gaussian
  uint16_t saturation_q8{256};  // 256 keeps the colours, more makes them richer
  Rgb tint{0x12, 0x12, 0x18};
  uint16_t tint_mix_q8{102};   // how far towards the tint: 102 is 40 %
  uint8_t max_luma{255};       // brighter areas are pressed down to this (soft knee), 255 = off
  uint16_t border_mix_q8{61};  // the border line: this far towards white (61 is 24 %)
};

// One pixel of the blurred copy as the glass shows it.
constexpr Rgb toned(Rgb colour, const GlassLook &look) {
  int32_t channels[3] = {colour.r, colour.g, colour.b};
  if (look.saturation_q8 != 256u) {
    const int32_t grey = static_cast<int32_t>(luma(colour));
    for (int32_t &channel : channels) {
      channel = grey + (((channel - grey) * static_cast<int32_t>(look.saturation_q8)) >> 8);
      if (channel < 0) channel = 0;
      if (channel > 255) channel = 255;
    }
  }
  Rgb result = mix(Rgb{static_cast<uint8_t>(channels[0]), static_cast<uint8_t>(channels[1]),
                       static_cast<uint8_t>(channels[2])},
                   look.tint, look.tint_mix_q8);
  const uint32_t brightness = luma(result);
  if (look.max_luma < 255u && brightness > look.max_luma) {
    // Soft knee: brightness above the limit counts for a quarter.
    const uint32_t target = look.max_luma + (brightness - look.max_luma) / 4u;
    result = Rgb{static_cast<uint8_t>((result.r * target + brightness / 2u) / brightness),
                 static_cast<uint8_t>((result.g * target + brightness / 2u) / brightness),
                 static_cast<uint8_t>((result.b * target + brightness / 2u) / brightness)};
  }
  return result;
}

// Flat background of the up-next and lyrics views: the cover's average colour,
// dark enough for white text whatever the cover.
constexpr Rgb backdrop(Rgb average) {
  GlassLook look;
  look.tint_mix_q8 = 128;
  look.max_luma = 56;
  return toned(average, look);
}

// ---------------------------------------------------------------------------
// Thumbnail and average colour
// ---------------------------------------------------------------------------

// Rows [row_begin, row_end) of the thumbnail from the 480 x 480 cover: every
// thumbnail pixel is the average of a 4 x 4 block. Writes the RGB565 thumbnail
// (same byte order as the cover) and the 8-bit working copy.
inline void thumbnail_rows(const uint8_t *cover, bool big_endian, int row_begin, int row_end, uint8_t *thumb,
                           uint8_t *small) {
  if (cover == nullptr) return;
  if (row_begin < 0) row_begin = 0;
  if (row_end > THUMB_SIDE) row_end = THUMB_SIDE;
  uint16_t red[THUMB_SIDE];
  uint16_t green[THUMB_SIDE];
  uint16_t blue[THUMB_SIDE];
  for (int ty = row_begin; ty < row_end; ++ty) {
    for (int tx = 0; tx < THUMB_SIDE; ++tx) red[tx] = green[tx] = blue[tx] = 0;
    for (int k = 0; k < THUMB_SCALE; ++k) {
      const uint8_t *p = cover + static_cast<size_t>(ty * THUMB_SCALE + k) * COVER_SIDE * 2;
      for (int tx = 0; tx < THUMB_SIDE; ++tx) {
        uint32_t r = 0, g = 0, b = 0;
        for (int j = 0; j < THUMB_SCALE; ++j, p += 2) {
          const uint32_t value = load_pixel(p, big_endian);
          r += value >> 11;
          g += (value >> 5) & 63u;
          b += value & 31u;
        }
        red[tx] = static_cast<uint16_t>(red[tx] + r);
        green[tx] = static_cast<uint16_t>(green[tx] + g);
        blue[tx] = static_cast<uint16_t>(blue[tx] + b);
      }
    }
    // Sixteen samples per block: the sums run to 16 * 31 and 16 * 63.
    for (int tx = 0; tx < THUMB_SIDE; ++tx) {
      const size_t index = static_cast<size_t>(ty) * THUMB_SIDE + tx;
      if (thumb != nullptr) {
        const uint16_t value = static_cast<uint16_t>((((red[tx] + 8u) >> 4) << 11) | (((green[tx] + 8u) >> 4) << 5) |
                                                     ((blue[tx] + 8u) >> 4));
        store_pixel(thumb + index * 2, value, big_endian);
      }
      if (small != nullptr) {
        small[index * 3] = static_cast<uint8_t>((red[tx] * 255u + 248u) / 496u);
        small[index * 3 + 1] = static_cast<uint8_t>((green[tx] * 255u + 504u) / 1008u);
        small[index * 3 + 2] = static_cast<uint8_t>((blue[tx] * 255u + 248u) / 496u);
      }
    }
  }
}

// Average of `pixels` RGB888 pixels.
inline Rgb average_colour(const uint8_t *small, size_t pixels) {
  if (small == nullptr || pixels == 0) return Rgb{};
  uint64_t r = 0, g = 0, b = 0;
  for (size_t i = 0; i < pixels; ++i) {
    r += small[i * 3];
    g += small[i * 3 + 1];
    b += small[i * 3 + 2];
  }
  return Rgb{static_cast<uint8_t>((r + pixels / 2) / pixels), static_cast<uint8_t>((g + pixels / 2) / pixels),
             static_cast<uint8_t>((b + pixels / 2) / pixels)};
}

// ---------------------------------------------------------------------------
// Box blur on the working copy (RGB888, THUMB_SIDE pixels wide)
// ---------------------------------------------------------------------------

namespace detail {

// One line of `count` samples, `stride` bytes apart: every sample becomes the
// average of the 2 * radius + 1 samples around it; the ends repeat.
inline void box_blur_line(uint8_t *line, int count, int stride, int radius, uint8_t *scratch) {
  if (count <= 1 || radius <= 0) return;
  const uint32_t window = static_cast<uint32_t>(2 * radius + 1);
  const int last = count - 1;
  uint32_t sum = static_cast<uint32_t>(radius + 1) * line[0];
  for (int j = 1; j <= radius; ++j) sum += line[static_cast<size_t>(j < last ? j : last) * stride];
  for (int i = 0; i < count; ++i) {
    scratch[i] = static_cast<uint8_t>((sum + window / 2) / window);
    const int entering = i + radius + 1;
    const int leaving = i - radius;
    sum += line[static_cast<size_t>(entering < last ? entering : last) * stride];
    sum -= line[static_cast<size_t>(leaving > 0 ? leaving : 0) * stride];
  }
  for (int i = 0; i < count; ++i) line[static_cast<size_t>(i) * stride] = scratch[i];
}

}  // namespace detail

// One horizontal pass over rows [row_begin, row_end).
inline void box_blur_horizontal(uint8_t *small, int row_begin, int row_end, int radius) {
  if (small == nullptr) return;
  if (row_begin < 0) row_begin = 0;
  if (row_end > THUMB_SIDE) row_end = THUMB_SIDE;
  uint8_t scratch[THUMB_SIDE];
  for (int y = row_begin; y < row_end; ++y) {
    uint8_t *row = small + static_cast<size_t>(y) * THUMB_SIDE * 3;
    for (int channel = 0; channel < 3; ++channel)
      detail::box_blur_line(row + channel, THUMB_SIDE, 3, radius, scratch);
  }
}

// One vertical pass over the same rows: the band's first and last row repeat,
// so the rows within `radius` of the band's ends are not exact. A row of the
// working copy is THUMB_SIDE * 3 bytes; [column_begin, column_end) picks which
// of those byte columns to do, so a pass can be cut into pieces.
inline void box_blur_vertical(uint8_t *small, int row_begin, int row_end, int radius, int column_begin = 0,
                              int column_end = THUMB_SIDE * 3) {
  if (small == nullptr) return;
  if (row_begin < 0) row_begin = 0;
  if (row_end > THUMB_SIDE) row_end = THUMB_SIDE;
  if (row_end <= row_begin) return;
  if (column_begin < 0) column_begin = 0;
  if (column_end > THUMB_SIDE * 3) column_end = THUMB_SIDE * 3;
  uint8_t scratch[THUMB_SIDE];
  uint8_t *band = small + static_cast<size_t>(row_begin) * THUMB_SIDE * 3;
  for (int x = column_begin; x < column_end; ++x)
    detail::box_blur_line(band + x, row_end - row_begin, THUMB_SIDE * 3, radius, scratch);
}

// The glass tone on rows [row_begin, row_end).
inline void tone_rows(uint8_t *small, int row_begin, int row_end, const GlassLook &look) {
  if (small == nullptr) return;
  if (row_begin < 0) row_begin = 0;
  if (row_end > THUMB_SIDE) row_end = THUMB_SIDE;
  for (int y = row_begin; y < row_end; ++y) {
    uint8_t *p = small + static_cast<size_t>(y) * THUMB_SIDE * 3;
    for (int x = 0; x < THUMB_SIDE; ++x, p += 3) {
      const Rgb colour = toned(Rgb{p[0], p[1], p[2]}, look);
      p[0] = colour.r;
      p[1] = colour.g;
      p[2] = colour.b;
    }
  }
}

// ---------------------------------------------------------------------------
// The glass shape
// ---------------------------------------------------------------------------

// A rounded rectangle in cover pixels; the corners named are inside it.
struct GlassShape {
  int16_t x0{0};
  int16_t y0{0};
  int16_t x1{0};
  int16_t y1{0};
  int16_t radius{0};
};

// The now-playing sheet's panel (mock-up 03): 12 px from the sides and the
// bottom, 208 px tall, corner radius 28.
inline constexpr GlassShape PANEL_SHAPE{12, 260, 467, 467, 28};
// Its look, tuned on real covers. The mock-up's CSS says "#121218 at 40 % over
// blur(26px) saturate(1.5)"; on a bright cover that leaves white text on light
// grey, so the tint is 50 % and bright areas are pressed down to keep the
// title, the times and the round buttons readable on any cover. Three passes
// of radius 5 are a blur of about 22 screen pixels.
inline constexpr GlassLook PANEL_LOOK{5, 3, 384, Rgb{0x12, 0x12, 0x18}, 128, 80, 61};

inline constexpr uint32_t FULL_COVERAGE = 32;

constexpr uint32_t integer_sqrt(uint32_t value) {
  uint32_t result = 0;
  uint32_t bit = 1u << 30;
  while (bit > value) bit >>= 2;
  while (bit != 0) {
    if (value >= result + bit) {
      value -= result + bit;
      result = (result >> 1) + bit;
    } else {
      result >>= 1;
    }
    bit >>= 2;
  }
  return result;
}

// How much of pixel (x, y) the shape covers (`outer`) and how much of it lies
// more than one pixel inside the edge (`inner`), both 0..FULL_COVERAGE. The
// ring between the two is the border line.
constexpr void coverage(const GlassShape &shape, int x, int y, uint32_t &outer, uint32_t &inner) {
  outer = inner = 0;
  if (x < shape.x0 || x > shape.x1 || y < shape.y0 || y > shape.y1) return;
  // Twice the distance from the pixel's centre to the centre of the nearest
  // corner circle, per axis; not positive when the pixel is past that centre.
  const int radius = shape.radius > 0 ? shape.radius : 0;
  const int left = 2 * (shape.x0 + radius) - (2 * x + 1);
  const int right = (2 * x + 1) - 2 * (shape.x1 + 1 - radius);
  const int top = 2 * (shape.y0 + radius) - (2 * y + 1);
  const int bottom = (2 * y + 1) - 2 * (shape.y1 + 1 - radius);
  const int dx = left > right ? left : right;
  const int dy = top > bottom ? top : bottom;
  int32_t inside = 0;  // distance from the pixel's centre to the edge, in 1/32 pixel
  if (dx > 0 && dy > 0) {
    // 16 * sqrt(dx^2 + dy^2) is 32 times the distance to the circle's centre.
    inside = 32 * radius - static_cast<int32_t>(integer_sqrt(static_cast<uint32_t>(dx * dx + dy * dy) << 8));
  } else {
    const int from_x = (x - shape.x0) < (shape.x1 - x) ? (x - shape.x0) : (shape.x1 - x);
    const int from_y = (y - shape.y0) < (shape.y1 - y) ? (y - shape.y0) : (shape.y1 - y);
    inside = 32 * (from_x < from_y ? from_x : from_y) + 16;
  }
  const int32_t outer_value = inside + 16;
  const int32_t inner_value = inside - 16;
  outer = outer_value <= 0 ? 0u : outer_value >= 32 ? FULL_COVERAGE : static_cast<uint32_t>(outer_value);
  inner = inner_value <= 0 ? 0u : inner_value >= 32 ? FULL_COVERAGE : static_cast<uint32_t>(inner_value);
}

// ---------------------------------------------------------------------------
// Painting the glass into the cover
// ---------------------------------------------------------------------------

// Keeps two rows of the working copy stretched to the shape's width.
struct StretchedLines {
  uint16_t *words{nullptr};  // LINE_WORDS
  int row[2]{-1, -1};
};

namespace detail {

// Position of cover pixel `v` in the working copy: index of the sample at or
// before it and the weight (0..7, of 8) of the next one.
constexpr void sample_position(int v, int &index, uint32_t &weight) {
  const int position = 2 * v - 3;  // in eighths of a thumbnail pixel
  int base = position >= 0 ? position / 8 : -((7 - position) / 8);
  weight = static_cast<uint32_t>(position - 8 * base);
  if (base < 0) {
    base = 0;
    weight = 0;
  }
  if (base >= THUMB_SIDE - 1) {
    base = THUMB_SIDE - 1;
    weight = 0;
  }
  index = base;
}

// Row `small_row` of the working copy stretched over columns x0..x1, each
// channel times 8.
inline void stretch_row(const uint8_t *small, int small_row, int x0, int x1, uint16_t *out) {
  const uint8_t *row = small + static_cast<size_t>(small_row) * THUMB_SIDE * 3;
  for (int x = x0; x <= x1; ++x, out += 3) {
    int index = 0;
    uint32_t weight = 0;
    sample_position(x, index, weight);
    const uint8_t *a = row + static_cast<size_t>(index) * 3;
    const uint8_t *b = weight != 0 ? a + 3 : a;
    out[0] = static_cast<uint16_t>(a[0] * (8u - weight) + b[0] * weight);
    out[1] = static_cast<uint16_t>(a[1] * (8u - weight) + b[1] * weight);
    out[2] = static_cast<uint16_t>(a[2] * (8u - weight) + b[2] * weight);
  }
}

inline const uint16_t *stretched(StretchedLines &lines, const uint8_t *small, int small_row, int other_row, int x0,
                                 int x1) {
  for (int slot = 0; slot < 2; ++slot)
    if (lines.row[slot] == small_row) return lines.words + static_cast<size_t>(slot) * COVER_SIDE * 3;
  const int slot = lines.row[0] == other_row ? 1 : 0;
  uint16_t *out = lines.words + static_cast<size_t>(slot) * COVER_SIDE * 3;
  stretch_row(small, small_row, x0, x1, out);
  lines.row[slot] = small_row;
  return out;
}

// A channel value with 6 fraction bits (0..255 * 64) as the dithered 5- or
// 6-bit level the panel shows.
constexpr uint32_t dithered(uint32_t value_q6, uint32_t x, uint32_t y, uint32_t offset, uint32_t max_level) {
  return sheets::dithered_level(value_q6 * max_level * 4096u / 1020u, x, y, offset, max_level);
}

constexpr uint16_t dithered_pixel(uint32_t r_q6, uint32_t g_q6, uint32_t b_q6, uint32_t x, uint32_t y) {
  return static_cast<uint16_t>((dithered(r_q6, x, y, 0, 31) << 11) | (dithered(g_q6, x, y, 32, 63) << 5) |
                               dithered(b_q6, x, y, 16, 31));
}

}  // namespace detail

// Rows [row_begin, row_end) of the glass: inside `shape` the cover's pixels
// are replaced by the working copy (already blurred and toned), scaled up,
// with the lighter border line and soft rounded corners.
inline void bake_rows(uint8_t *cover, bool big_endian, const uint8_t *small, const GlassShape &shape,
                      const GlassLook &look, StretchedLines &lines, int row_begin, int row_end) {
  if (cover == nullptr || small == nullptr || lines.words == nullptr) return;
  const int x0 = shape.x0 < 0 ? 0 : shape.x0;
  const int x1 = shape.x1 >= COVER_SIDE ? COVER_SIDE - 1 : shape.x1;
  if (row_begin < shape.y0) row_begin = shape.y0;
  if (row_begin < 0) row_begin = 0;
  if (row_end > shape.y1 + 1) row_end = shape.y1 + 1;
  if (row_end > COVER_SIDE) row_end = COVER_SIDE;
  if (x1 < x0) return;
  const int radius = shape.radius > 0 ? shape.radius : 0;
  const uint32_t border = look.border_mix_q8 > 256u ? 256u : look.border_mix_q8;
  for (int y = row_begin; y < row_end; ++y) {
    int upper = 0;
    uint32_t weight = 0;
    detail::sample_position(y, upper, weight);
    const int lower = weight != 0 ? upper + 1 : upper;
    const uint16_t *a = detail::stretched(lines, small, upper, lower, x0, x1);
    const uint16_t *b = lower == upper ? a : detail::stretched(lines, small, lower, upper, x0, x1);
    const bool corner_row = y - shape.y0 < radius || shape.y1 - y < radius;
    const bool edge_row = y == shape.y0 || y == shape.y1;
    uint8_t *p = cover + (static_cast<size_t>(y) * COVER_SIDE + x0) * 2;
    for (int x = x0; x <= x1; ++x, a += 3, b += 3, p += 2) {
      // The glass colour here, 6 fraction bits.
      uint32_t r = a[0] * (8u - weight) + b[0] * weight;
      uint32_t g = a[1] * (8u - weight) + b[1] * weight;
      uint32_t bl = a[2] * (8u - weight) + b[2] * weight;
      uint32_t outer = FULL_COVERAGE;
      uint32_t inner = FULL_COVERAGE;
      const bool edge_column = x == shape.x0 || x == shape.x1;
      if (corner_row && (x - shape.x0 < radius || shape.x1 - x < radius)) {
        coverage(shape, x, y, outer, inner);
        if (outer == 0) continue;
      } else if (edge_row || edge_column) {
        inner = 0;
      }
      if (inner != FULL_COVERAGE) {
        // The border line: the glass colour moved towards white.
        const uint32_t line_r = r + (((255u * 64u - r) * border) >> 8);
        const uint32_t line_g = g + (((255u * 64u - g) * border) >> 8);
        const uint32_t line_b = bl + (((255u * 64u - bl) * border) >> 8);
        const uint32_t ring = outer - inner;
        uint32_t under_r = 0, under_g = 0, under_b = 0;
        if (outer != FULL_COVERAGE) {
          const Rgb under = expand(load_pixel(p, big_endian));
          under_r = under.r * 64u;
          under_g = under.g * 64u;
          under_b = under.b * 64u;
        }
        const uint32_t outside = FULL_COVERAGE - outer;
        r = (r * inner + line_r * ring + under_r * outside + FULL_COVERAGE / 2) / FULL_COVERAGE;
        g = (g * inner + line_g * ring + under_g * outside + FULL_COVERAGE / 2) / FULL_COVERAGE;
        bl = (bl * inner + line_b * ring + under_b * outside + FULL_COVERAGE / 2) / FULL_COVERAGE;
      }
      store_pixel(p, detail::dithered_pixel(r, g, bl, static_cast<uint32_t>(x), static_cast<uint32_t>(y)), big_endian);
    }
  }
}

// ---------------------------------------------------------------------------
// The whole job in small steps
// ---------------------------------------------------------------------------

// Memory the caller lends for one bake.
struct Workspace {
  uint8_t *small{nullptr};   // SMALL_BYTES
  uint16_t *lines{nullptr};  // LINE_WORDS
};

class CoverBaker {
 public:
  // How much one step does. The pieces are small (2.5 to 3 ms each on the
  // panel, measured) so the caller can stop close to its time budget.
  static constexpr int THUMB_ROWS_PER_STEP = 3;
  static constexpr int BLUR_ROWS_PER_STEP = 12;
  static constexpr int BLUR_COLUMNS_PER_STEP = 60;  // of THUMB_SIDE * 3 byte columns
  static constexpr int TONE_ROWS_PER_STEP = 12;
  static constexpr int BAKE_ROWS_PER_STEP = 4;

  // `cover` is COVER_BYTES and is changed in place; `thumb` (THUMB_BYTES) may
  // be nullptr. Returns false, and stays idle, when something is missing.
  bool begin(uint8_t *cover, bool big_endian, uint8_t *thumb, const Workspace &workspace, const GlassShape &shape,
             const GlassLook &look) {
    phase_ = Phase::IDLE;
    if (cover == nullptr || workspace.small == nullptr || workspace.lines == nullptr) return false;
    cover_ = cover;
    big_endian_ = big_endian;
    thumb_ = thumb;
    workspace_ = workspace;
    shape_ = shape;
    look_ = look;
    lines_ = StretchedLines{};
    lines_.words = workspace.lines;
    // Rows of the working copy the glass reads, widened by how far the blur
    // reaches (plus the rows the band's ends make inexact).
    int first = 0;
    int last = 0;
    uint32_t weight = 0;
    detail::sample_position(shape.y0 < 0 ? 0 : shape.y0, first, weight);
    detail::sample_position(shape.y1 >= COVER_SIDE ? COVER_SIDE - 1 : shape.y1, last, weight);
    const int reach = look.blur_radius * look.blur_passes + look.blur_radius;
    band_begin_ = first - reach < 0 ? 0 : first - reach;
    band_end_ = last + 2 + reach > THUMB_SIDE ? THUMB_SIDE : last + 2 + reach;
    cursor_ = 0;
    pass_ = 0;
    average_ = Rgb{};
    steps_ = 0;
    phase_ = Phase::THUMBNAIL;
    return true;
  }

  // One bounded piece of work. Returns true when everything is finished (and
  // on every later call).
  bool step() {
    switch (phase_) {
      case Phase::IDLE:
      case Phase::DONE:
        return true;
      case Phase::THUMBNAIL: {
        const int end = cursor_ + THUMB_ROWS_PER_STEP > THUMB_SIDE ? THUMB_SIDE : cursor_ + THUMB_ROWS_PER_STEP;
        thumbnail_rows(cover_, big_endian_, cursor_, end, thumb_, workspace_.small);
        cursor_ = end;
        if (cursor_ >= THUMB_SIDE) phase_ = Phase::AVERAGE;
        break;
      }
      case Phase::AVERAGE:
        average_ = average_colour(workspace_.small, static_cast<size_t>(THUMB_SIDE) * THUMB_SIDE);
        pass_ = 0;
        cursor_ = band_begin_;
        phase_ = look_.blur_radius > 0 && look_.blur_passes > 0 ? Phase::BLUR_HORIZONTAL : Phase::TONE;
        break;
      case Phase::BLUR_HORIZONTAL: {
        const int end = cursor_ + BLUR_ROWS_PER_STEP > band_end_ ? band_end_ : cursor_ + BLUR_ROWS_PER_STEP;
        box_blur_horizontal(workspace_.small, cursor_, end, look_.blur_radius);
        cursor_ = end;
        if (cursor_ >= band_end_) {
          cursor_ = band_begin_;
          if (++pass_ >= look_.blur_passes) {
            pass_ = 0;
            cursor_ = 0;
            phase_ = Phase::BLUR_VERTICAL;
          }
        }
        break;
      }
      case Phase::BLUR_VERTICAL: {
        const int columns = THUMB_SIDE * 3;
        const int end = cursor_ + BLUR_COLUMNS_PER_STEP > columns ? columns : cursor_ + BLUR_COLUMNS_PER_STEP;
        box_blur_vertical(workspace_.small, band_begin_, band_end_, look_.blur_radius, cursor_, end);
        cursor_ = end;
        if (cursor_ >= columns) {
          cursor_ = 0;
          if (++pass_ >= look_.blur_passes) {
            cursor_ = band_begin_;
            phase_ = Phase::TONE;
          }
        }
        break;
      }
      case Phase::TONE: {
        const int end = cursor_ + TONE_ROWS_PER_STEP > band_end_ ? band_end_ : cursor_ + TONE_ROWS_PER_STEP;
        tone_rows(workspace_.small, cursor_, end, look_);
        cursor_ = end;
        if (cursor_ >= band_end_) {
          cursor_ = shape_.y0 < 0 ? 0 : shape_.y0;
          phase_ = Phase::BAKE;
        }
        break;
      }
      case Phase::BAKE: {
        const int end = cursor_ + BAKE_ROWS_PER_STEP;
        bake_rows(cover_, big_endian_, workspace_.small, shape_, look_, lines_, cursor_, end);
        cursor_ = end;
        if (cursor_ > shape_.y1 || cursor_ >= COVER_SIDE) phase_ = Phase::DONE;
        break;
      }
    }
    ++steps_;
    return phase_ == Phase::DONE;
  }

  bool busy() const { return phase_ != Phase::IDLE && phase_ != Phase::DONE; }
  bool done() const { return phase_ == Phase::DONE; }
  // Valid once the thumbnail is complete (so always after the last step).
  Rgb average() const { return average_; }
  uint32_t steps() const { return steps_; }
  void reset() { phase_ = Phase::IDLE; }

 private:
  enum class Phase : uint8_t { IDLE, THUMBNAIL, AVERAGE, BLUR_HORIZONTAL, BLUR_VERTICAL, TONE, BAKE, DONE };

  Phase phase_{Phase::IDLE};
  uint8_t *cover_{nullptr};
  bool big_endian_{false};
  uint8_t *thumb_{nullptr};
  Workspace workspace_{};
  GlassShape shape_{};
  GlassLook look_{};
  StretchedLines lines_{};
  int band_begin_{0};
  int band_end_{0};
  int cursor_{0};
  uint8_t pass_{0};
  Rgb average_{};
  uint32_t steps_{0};
};

// ---------------------------------------------------------------------------
// The lyrics view's background (owner's request, 2026-12-05)
// ---------------------------------------------------------------------------

// The whole cover, blurred lightly, a little richer and darkened, so the
// lyrics read in white over any cover. Owner, 2026-12-05: less blur, the
// cover's shapes and outline must stay recognisable: two passes of radius 2
// (about +-16 screen pixels; was three passes of radius 6, about 26 px); 40 %
// towards black, brighter areas pressed down to 80.
inline constexpr GlassLook BACKDROP_LOOK{2, 2, 320, Rgb{0, 0, 0}, 102, 80, 0};
// Past every edge, so no border line is drawn and nothing is rounded.
inline constexpr GlassShape BACKDROP_SHAPE{-1, -1, COVER_SIDE, COVER_SIDE, 0};

// Makes the 480 x 480 RGB565 background in `out` from the thumbnail. `small`
// (SMALL_BYTES) and `line_words` (LINE_WORDS) are scratch the caller lends.
inline void lyrics_backdrop(const uint8_t *thumb, bool thumb_big_endian, uint8_t *small, uint16_t *line_words,
                            uint8_t *out, bool out_big_endian, const GlassLook &look = BACKDROP_LOOK) {
  if (thumb == nullptr || small == nullptr || line_words == nullptr || out == nullptr) return;
  const size_t pixels = static_cast<size_t>(THUMB_SIDE) * THUMB_SIDE;
  for (size_t i = 0; i < pixels; ++i) {
    const Rgb colour = expand(load_pixel(thumb + i * 2, thumb_big_endian));
    small[i * 3] = colour.r;
    small[i * 3 + 1] = colour.g;
    small[i * 3 + 2] = colour.b;
  }
  for (int pass = 0; pass < look.blur_passes; ++pass) {
    box_blur_horizontal(small, 0, THUMB_SIDE, look.blur_radius);
    box_blur_vertical(small, 0, THUMB_SIDE, look.blur_radius);
  }
  tone_rows(small, 0, THUMB_SIDE, look);
  StretchedLines lines{line_words};
  bake_rows(out, out_big_endian, small, BACKDROP_SHAPE, look, lines, 0, COVER_SIDE);
}

// ---------------------------------------------------------------------------
// Small rounded picture for a header (the lyrics / up-next top row)
// ---------------------------------------------------------------------------

// Shrinks the thumbnail by `factor` (a divisor of THUMB_SIDE) into `out`
// (side * side RGB565 pixels, side = THUMB_SIDE / factor, rows `out_stride`
// bytes apart), with corners of `radius` pixels blended into `background`. No
// mask is needed to draw it.
inline void header_picture(const uint8_t *thumb, bool thumb_big_endian, int factor, int radius, Rgb background,
                           uint8_t *out, size_t out_stride, bool out_big_endian) {
  if (thumb == nullptr || out == nullptr || factor <= 0 || THUMB_SIDE % factor != 0) return;
  const int side = THUMB_SIDE / factor;
  if (out_stride < static_cast<size_t>(side) * 2) return;
  const GlassShape shape{0, 0, static_cast<int16_t>(side - 1), static_cast<int16_t>(side - 1),
                         static_cast<int16_t>(radius)};
  const uint32_t samples = static_cast<uint32_t>(factor * factor);
  for (int y = 0; y < side; ++y) {
    for (int x = 0; x < side; ++x) {
      uint32_t r = 0, g = 0, b = 0;
      for (int j = 0; j < factor; ++j) {
        const uint8_t *p = thumb + (static_cast<size_t>(y * factor + j) * THUMB_SIDE + x * factor) * 2;
        for (int i = 0; i < factor; ++i, p += 2) {
          const Rgb colour = expand(load_pixel(p, thumb_big_endian));
          r += colour.r;
          g += colour.g;
          b += colour.b;
        }
      }
      Rgb colour{static_cast<uint8_t>((r + samples / 2) / samples), static_cast<uint8_t>((g + samples / 2) / samples),
                 static_cast<uint8_t>((b + samples / 2) / samples)};
      uint32_t outer = FULL_COVERAGE;
      uint32_t inner = FULL_COVERAGE;
      coverage(shape, x, y, outer, inner);
      if (outer != FULL_COVERAGE) colour = mix(background, colour, outer * 256u / FULL_COVERAGE);
      store_pixel(out + static_cast<size_t>(y) * out_stride + static_cast<size_t>(x) * 2, pack(colour), out_big_endian);
    }
  }
}

}  // namespace espdesktop::now_playing::art
