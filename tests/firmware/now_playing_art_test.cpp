// Host tests for the pixel work on the Spotify cover (thumbnail, average
// colour, blur, rounded glass shape, the baked panel).

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

#include "now_playing_art.h"

using namespace espdesktop::now_playing::art;

static int failures = 0;

#define CHECK(condition)                                                        \
  do {                                                                          \
    if (!(condition)) {                                                         \
      std::cerr << __FILE__ << ":" << __LINE__ << ": " #condition "\n";         \
      ++failures;                                                               \
    }                                                                           \
  } while (false)

static constexpr GlassShape PANEL = PANEL_SHAPE;
static constexpr uint8_t GUARD = 0xA5;
static constexpr size_t GUARD_BYTES = 64;

// A buffer with guard bytes on both sides, to catch writes outside it.
struct Guarded {
  explicit Guarded(size_t size) : bytes(size + 2 * GUARD_BYTES, GUARD), size(size) {}
  uint8_t *data() { return bytes.data() + GUARD_BYTES; }
  const uint8_t *data() const { return bytes.data() + GUARD_BYTES; }
  bool intact() const {
    for (size_t i = 0; i < GUARD_BYTES; ++i)
      if (bytes[i] != GUARD || bytes[GUARD_BYTES + size + i] != GUARD) return false;
    return true;
  }
  std::vector<uint8_t> bytes;
  size_t size;
};

static void fill_cover(uint8_t *cover, bool big_endian, Rgb (*colour)(int x, int y)) {
  for (int y = 0; y < COVER_SIDE; ++y)
    for (int x = 0; x < COVER_SIDE; ++x)
      store_pixel(cover + (static_cast<size_t>(y) * COVER_SIDE + x) * 2, pack(colour(x, y)), big_endian);
}

static Rgb cover_pixel(const uint8_t *cover, bool big_endian, int x, int y) {
  return expand(load_pixel(cover + (static_cast<size_t>(y) * COVER_SIDE + x) * 2, big_endian));
}

// Average of a block, which removes the dither pattern.
static Rgb block_average(const uint8_t *cover, bool big_endian, int x0, int y0, int side) {
  uint32_t r = 0, g = 0, b = 0;
  for (int y = y0; y < y0 + side; ++y) {
    for (int x = x0; x < x0 + side; ++x) {
      const Rgb colour = cover_pixel(cover, big_endian, x, y);
      r += colour.r;
      g += colour.g;
      b += colour.b;
    }
  }
  const uint32_t count = static_cast<uint32_t>(side * side);
  return Rgb{static_cast<uint8_t>((r + count / 2) / count), static_cast<uint8_t>((g + count / 2) / count),
             static_cast<uint8_t>((b + count / 2) / count)};
}

static bool near(Rgb a, Rgb b, int tolerance) {
  return std::abs(a.r - b.r) <= tolerance && std::abs(a.g - b.g) <= tolerance && std::abs(a.b - b.b) <= tolerance;
}

struct Baked {
  Baked() : cover(COVER_BYTES), thumb(THUMB_BYTES), small(SMALL_BYTES), lines(LINE_WORDS * sizeof(uint16_t)) {}
  // Runs the whole job and returns the number of steps it took.
  uint32_t run(bool big_endian, const GlassShape &shape, const GlassLook &look) {
    Workspace workspace;
    workspace.small = small.data();
    workspace.lines = reinterpret_cast<uint16_t *>(lines.data());
    CHECK(baker.begin(cover.data(), big_endian, thumb.data(), workspace, shape, look));
    uint32_t steps = 0;
    while (!baker.step()) {
      ++steps;
      if (steps > 1000) {
        CHECK(false);
        break;
      }
    }
    CHECK(baker.done());
    CHECK(baker.step());  // stays finished
    CHECK(cover.intact() && thumb.intact() && small.intact() && lines.intact());
    return steps + 1;
  }
  Guarded cover;
  Guarded thumb;
  Guarded small;
  Guarded lines;
  CoverBaker baker;
};

// ---------------------------------------------------------------------------

static void test_pixels() {
  uint8_t bytes[2];
  store_pixel(bytes, 0x1234, false);
  CHECK(bytes[0] == 0x34 && bytes[1] == 0x12);
  CHECK(load_pixel(bytes, false) == 0x1234);
  store_pixel(bytes, 0x1234, true);
  CHECK(bytes[0] == 0x12 && bytes[1] == 0x34);
  CHECK(load_pixel(bytes, true) == 0x1234);

  // 5-6-5 -> 8-8-8 -> 5-6-5 loses nothing.
  bool round_trip = true;
  for (uint32_t value = 0; value <= 0xFFFF; ++value)
    if (pack(expand(static_cast<uint16_t>(value))) != value) round_trip = false;
  CHECK(round_trip);
  CHECK(expand(0xFFFF) == (Rgb{255, 255, 255}));
  CHECK(expand(0x0000) == (Rgb{0, 0, 0}));
  CHECK(expand(0xF800) == (Rgb{255, 0, 0}));
  CHECK(expand(0x07E0) == (Rgb{0, 255, 0}));
  CHECK(to_hex(Rgb{0x12, 0x34, 0x56}) == 0x123456);
  CHECK(from_hex(0x123456) == (Rgb{0x12, 0x34, 0x56}));

  CHECK(luma(Rgb{255, 255, 255}) == 255);
  CHECK(luma(Rgb{0, 0, 0}) == 0);
  CHECK(luma(Rgb{0, 255, 0}) > luma(Rgb{255, 0, 0}));
  CHECK(mix(Rgb{0, 0, 0}, Rgb{255, 255, 255}, 0) == (Rgb{0, 0, 0}));
  CHECK(mix(Rgb{0, 0, 0}, Rgb{255, 255, 255}, 256) == (Rgb{255, 255, 255}));
  CHECK(mix(Rgb{0, 0, 0}, Rgb{200, 100, 50}, 128) == (Rgb{100, 50, 25}));
  CHECK(mix(Rgb{10, 20, 30}, Rgb{200, 100, 50}, 9999) == (Rgb{200, 100, 50}));
}

static void test_tone() {
  GlassLook look;  // 40 % towards #121218
  const Rgb white = toned(Rgb{255, 255, 255}, look);
  CHECK(near(white, Rgb{160, 160, 163}, 2));
  CHECK(toned(Rgb{0x12, 0x12, 0x18}, look) == (Rgb{0x12, 0x12, 0x18}));

  // The brightness limit presses bright areas down and keeps the hue.
  look.max_luma = 100;
  const Rgb pressed = toned(Rgb{255, 255, 255}, look);
  CHECK(luma(pressed) < luma(white));
  CHECK(luma(pressed) >= 100 && luma(pressed) <= 120);
  const Rgb red = toned(Rgb{255, 40, 40}, look);
  CHECK(red.r > 2 * red.g && red.r > 2 * red.b);
  // Dark areas are below the limit and are not touched by it.
  GlassLook plain;
  CHECK(toned(Rgb{60, 50, 40}, look) == toned(Rgb{60, 50, 40}, plain));

  // Saturation moves channels away from grey; grey stays grey.
  GlassLook rich;
  rich.tint_mix_q8 = 0;
  rich.saturation_q8 = 384;
  CHECK(toned(Rgb{100, 100, 100}, rich) == (Rgb{100, 100, 100}));
  const Rgb vivid = toned(Rgb{160, 100, 100}, rich);
  CHECK(vivid.r > 160 && vivid.g < 100);
  CHECK(toned(Rgb{255, 0, 0}, rich).r == 255);  // clamps

  // The flat background of the other views is dark whatever the cover.
  CHECK(luma(backdrop(Rgb{255, 255, 255})) <= 110);
  CHECK(luma(backdrop(Rgb{255, 230, 90})) <= 110);
  CHECK(luma(backdrop(Rgb{10, 10, 10})) <= 20);
  const Rgb warm = backdrop(Rgb{220, 120, 60});
  CHECK(warm.r > warm.g && warm.g > warm.b);  // keeps the cover's hue
}

static void test_thumbnail() {
  for (const bool big_endian : {false, true}) {
    Guarded cover(COVER_BYTES);
    Guarded thumb(THUMB_BYTES);
    Guarded small(SMALL_BYTES);
    // Left half one colour, right half another; one block is a checkerboard.
    fill_cover(cover.data(), big_endian, [](int x, int y) {
      if (x >= 8 && x < 12 && y >= 4 && y < 8) return ((x + y) & 1) ? Rgb{255, 255, 255} : Rgb{0, 0, 0};
      return x < 240 ? Rgb{255, 0, 0} : Rgb{0, 0, 255};
    });
    // In two parts, as the baker does.
    thumbnail_rows(cover.data(), big_endian, 0, 50, thumb.data(), small.data());
    thumbnail_rows(cover.data(), big_endian, 50, THUMB_SIDE, thumb.data(), small.data());
    CHECK(cover.intact() && thumb.intact() && small.intact());
    const auto thumb_at = [&](int x, int y) {
      return expand(load_pixel(thumb.data() + (static_cast<size_t>(y) * THUMB_SIDE + x) * 2, big_endian));
    };
    const auto small_at = [&](int x, int y) {
      const uint8_t *p = small.data() + (static_cast<size_t>(y) * THUMB_SIDE + x) * 3;
      return Rgb{p[0], p[1], p[2]};
    };
    CHECK(thumb_at(0, 0) == (Rgb{255, 0, 0}));
    CHECK(thumb_at(59, 119) == (Rgb{255, 0, 0}));
    CHECK(thumb_at(60, 0) == (Rgb{0, 0, 255}));
    CHECK(thumb_at(119, 119) == (Rgb{0, 0, 255}));
    CHECK(small_at(0, 0) == (Rgb{255, 0, 0}));
    CHECK(small_at(119, 119) == (Rgb{0, 0, 255}));
    // Half black, half white: mid grey.
    CHECK(near(small_at(2, 1), Rgb{128, 128, 128}, 1));
    CHECK(near(thumb_at(2, 1), Rgb{128, 128, 128}, 6));
    // Half the cover is red, half blue (one block aside).
    const Rgb average = average_colour(small.data(), static_cast<size_t>(THUMB_SIDE) * THUMB_SIDE);
    CHECK(near(average, Rgb{128, 0, 128}, 1));
  }
  CHECK(average_colour(nullptr, 10) == (Rgb{0, 0, 0}));
  // Missing buffers are skipped, not written.
  Guarded cover(COVER_BYTES);
  thumbnail_rows(cover.data(), false, 0, THUMB_SIDE, nullptr, nullptr);
  thumbnail_rows(nullptr, false, 0, THUMB_SIDE, nullptr, nullptr);
  CHECK(cover.intact());
}

static void test_blur() {
  Guarded small(SMALL_BYTES);
  const auto at = [&](int x, int y, int channel) -> uint8_t & {
    return small.data()[(static_cast<size_t>(y) * THUMB_SIDE + x) * 3 + channel];
  };

  // A flat picture stays flat.
  std::memset(small.data(), 77, SMALL_BYTES);
  for (int pass = 0; pass < 3; ++pass) box_blur_horizontal(small.data(), 0, THUMB_SIDE, 3);
  for (int pass = 0; pass < 3; ++pass) box_blur_vertical(small.data(), 0, THUMB_SIDE, 3);
  bool flat = true;
  for (size_t i = 0; i < SMALL_BYTES; ++i)
    if (small.data()[i] != 77) flat = false;
  CHECK(flat);
  CHECK(small.intact());

  // One bright pixel spreads evenly: one pass makes a 7 x 7 box.
  std::memset(small.data(), 0, SMALL_BYTES);
  at(60, 60, 1) = 245;
  box_blur_horizontal(small.data(), 0, THUMB_SIDE, 3);
  CHECK(at(57, 60, 1) == 35 && at(63, 60, 1) == 35 && at(56, 60, 1) == 0 && at(64, 60, 1) == 0);
  CHECK(at(60, 59, 1) == 0 && at(60, 60, 0) == 0 && at(60, 60, 2) == 0);  // other rows and channels untouched
  box_blur_vertical(small.data(), 0, THUMB_SIDE, 3);
  CHECK(at(57, 57, 1) == 5 && at(63, 63, 1) == 5 && at(60, 60, 1) == 5);
  CHECK(at(56, 60, 1) == 0 && at(60, 64, 1) == 0);

  // A hard edge becomes a ramp that never goes back down, and stays in range.
  for (int y = 0; y < THUMB_SIDE; ++y)
    for (int x = 0; x < THUMB_SIDE; ++x)
      for (int channel = 0; channel < 3; ++channel) at(x, y, channel) = x < 60 ? 20 : 220;
  for (int pass = 0; pass < 3; ++pass) box_blur_horizontal(small.data(), 0, THUMB_SIDE, 3);
  bool monotonic = true;
  for (int x = 1; x < THUMB_SIDE; ++x)
    if (at(x, 30, 0) < at(x - 1, 30, 0)) monotonic = false;
  CHECK(monotonic);
  CHECK(at(0, 30, 0) == 20 && at(119, 30, 0) == 220);
  CHECK(at(50, 30, 0) == 20 && at(69, 30, 0) == 220);  // three passes of radius 3 reach nine pixels
  CHECK(at(51, 30, 0) > 20 && at(68, 30, 0) < 220);
  CHECK(std::abs(at(59, 30, 0) + at(60, 30, 0) - 240) <= 2);  // symmetric around the edge

  // A band leaves the rows outside it alone.
  for (int y = 0; y < THUMB_SIDE; ++y)
    for (int x = 0; x < THUMB_SIDE; ++x)
      for (int channel = 0; channel < 3; ++channel) at(x, y, channel) = static_cast<uint8_t>((x * 7 + y * 13) & 0xFF);
  std::vector<uint8_t> before(small.data(), small.data() + SMALL_BYTES);
  box_blur_horizontal(small.data(), 40, 80, 3);
  box_blur_vertical(small.data(), 40, 80, 3);
  const size_t row_bytes = static_cast<size_t>(THUMB_SIDE) * 3;
  CHECK(std::memcmp(small.data(), before.data(), 40 * row_bytes) == 0);
  CHECK(std::memcmp(small.data() + 80 * row_bytes, before.data() + 80 * row_bytes, 40 * row_bytes) == 0);
  CHECK(std::memcmp(small.data() + 40 * row_bytes, before.data() + 40 * row_bytes, 40 * row_bytes) != 0);
  // Out-of-range bands are clipped; radius 0 and missing buffers do nothing.
  box_blur_horizontal(small.data(), -5, 500, 0);
  box_blur_vertical(small.data(), 90, 20, 3);
  // A vertical pass done in pieces of columns is the same pass.
  std::vector<uint8_t> whole(before);
  std::vector<uint8_t> pieces(before);
  box_blur_vertical(whole.data(), 10, 110, 3);
  for (int column = -40; column < THUMB_SIDE * 3 + 40; column += 50)
    box_blur_vertical(pieces.data(), 10, 110, 3, column, column + 50);
  CHECK(whole == pieces);
  CHECK(whole != before);
  box_blur_horizontal(nullptr, 0, THUMB_SIDE, 3);
  box_blur_vertical(nullptr, 0, THUMB_SIDE, 3);
  CHECK(small.intact());
}

static void test_shape() {
  uint32_t outer = 99, inner = 99;
  // Outside.
  coverage(PANEL, 11, 300, outer, inner);
  CHECK(outer == 0 && inner == 0);
  coverage(PANEL, 468, 300, outer, inner);
  CHECK(outer == 0 && inner == 0);
  coverage(PANEL, 200, 259, outer, inner);
  CHECK(outer == 0 && inner == 0);
  coverage(PANEL, 200, 468, outer, inner);
  CHECK(outer == 0 && inner == 0);
  // The middle.
  coverage(PANEL, 240, 360, outer, inner);
  CHECK(outer == FULL_COVERAGE && inner == FULL_COVERAGE);
  // Straight edges: the outermost pixel line is the border.
  for (const auto &point : {std::pair<int, int>{12, 360}, {467, 360}, {240, 260}, {240, 467}}) {
    coverage(PANEL, point.first, point.second, outer, inner);
    CHECK(outer == FULL_COVERAGE && inner == 0);
  }
  for (const auto &point : {std::pair<int, int>{13, 360}, {466, 360}, {240, 261}, {240, 466}}) {
    coverage(PANEL, point.first, point.second, outer, inner);
    CHECK(outer == FULL_COVERAGE && inner == FULL_COVERAGE);
  }
  // The very corners are cut away.
  for (const auto &point : {std::pair<int, int>{12, 260}, {467, 260}, {12, 467}, {467, 467}}) {
    coverage(PANEL, point.first, point.second, outer, inner);
    CHECK(outer == 0 && inner == 0);
  }
  // The four corners mirror each other exactly.
  bool mirrored = true;
  for (int dy = 0; dy < 30; ++dy) {
    for (int dx = 0; dx < 30; ++dx) {
      uint32_t o[4], i[4];
      coverage(PANEL, PANEL.x0 + dx, PANEL.y0 + dy, o[0], i[0]);
      coverage(PANEL, PANEL.x1 - dx, PANEL.y0 + dy, o[1], i[1]);
      coverage(PANEL, PANEL.x0 + dx, PANEL.y1 - dy, o[2], i[2]);
      coverage(PANEL, PANEL.x1 - dx, PANEL.y1 - dy, o[3], i[3]);
      for (int k = 1; k < 4; ++k)
        if (o[k] != o[0] || i[k] != i[0]) mirrored = false;
      if (i[0] > o[0]) mirrored = false;  // the inside is never larger than the shape
    }
  }
  CHECK(mirrored);
  // Along the corner's diagonal the coverage only grows, and there is a soft
  // step and a border on the way in.
  uint32_t previous_outer = 0, previous_inner = 0;
  bool grows = true, soft = false, ring = false;
  for (int d = 0; d < 28; ++d) {
    coverage(PANEL, PANEL.x0 + d, PANEL.y0 + d, outer, inner);
    if (outer < previous_outer || inner < previous_inner) grows = false;
    if (outer > 0 && outer < FULL_COVERAGE) soft = true;
    if (outer > inner) ring = true;
    previous_outer = outer;
    previous_inner = inner;
  }
  CHECK(grows && soft && ring);
  CHECK(previous_outer == FULL_COVERAGE && previous_inner == FULL_COVERAGE);
  // The covered area of one corner square is close to a quarter disc.
  uint32_t area = 0;
  for (int dy = 0; dy < 28; ++dy)
    for (int dx = 0; dx < 28; ++dx) {
      coverage(PANEL, PANEL.x0 + dx, PANEL.y0 + dy, outer, inner);
      area += outer;
    }
  const double quarter_disc = 3.14159265 * 28.0 * 28.0 / 4.0;
  CHECK(std::abs(static_cast<double>(area) / FULL_COVERAGE - quarter_disc) < 4.0);

  // Without a radius the corner pixel is plain border.
  const GlassShape square{10, 10, 20, 20, 0};
  coverage(square, 10, 10, outer, inner);
  CHECK(outer == FULL_COVERAGE && inner == 0);
  coverage(square, 15, 15, outer, inner);
  CHECK(outer == FULL_COVERAGE && inner == FULL_COVERAGE);
  // A disc: radius is half the side.
  const GlassShape disc{100, 100, 143, 143, 22};
  coverage(disc, 121, 121, outer, inner);
  CHECK(outer == FULL_COVERAGE && inner == FULL_COVERAGE);
  coverage(disc, 100, 100, outer, inner);
  CHECK(outer == 0);
  coverage(disc, 100, 121, outer, inner);
  CHECK(outer > 0 && inner == 0);

  CHECK(integer_sqrt(0) == 0 && integer_sqrt(1) == 1 && integer_sqrt(15) == 3 && integer_sqrt(16) == 4);
  CHECK(integer_sqrt(1000000) == 1000 && integer_sqrt(0xFFFFFFFFu) == 65535);
}

static void test_sampling() {
  int index = -1;
  uint32_t weight = 99;
  detail::sample_position(0, index, weight);
  CHECK(index == 0 && weight == 0);  // before the first sample: it repeats
  detail::sample_position(1, index, weight);
  CHECK(index == 0 && weight == 0);
  detail::sample_position(2, index, weight);
  CHECK(index == 0 && weight == 1);
  detail::sample_position(5, index, weight);
  CHECK(index == 0 && weight == 7);
  detail::sample_position(6, index, weight);
  CHECK(index == 1 && weight == 1);
  detail::sample_position(477, index, weight);
  CHECK(index == 118 && weight == 7);
  detail::sample_position(478, index, weight);
  CHECK(index == 119 && weight == 0);  // past the last sample: it repeats
  detail::sample_position(479, index, weight);
  CHECK(index == 119 && weight == 0);
}

static void test_bake_flat() {
  for (const bool big_endian : {false, true}) {
    Baked baked;
    static constexpr Rgb COLOUR{200, 120, 40};
    fill_cover(baked.cover.data(), big_endian, [](int, int) { return COLOUR; });
    std::vector<uint8_t> original(baked.cover.data(), baked.cover.data() + COVER_BYTES);
    GlassLook look;
    const uint32_t steps = baked.run(big_endian, PANEL, look);
    CHECK(steps > 60 && steps < 400);  // many small pieces, none of them large
    CHECK(baked.baker.steps() == steps);

    // The thumbnail and the average are those of the clean cover.
    const Rgb packed = expand(pack(COLOUR));
    CHECK(expand(load_pixel(baked.thumb.data(), big_endian)) == packed);
    CHECK(expand(load_pixel(baked.thumb.data() + THUMB_BYTES - 2, big_endian)) == packed);
    CHECK(near(baked.baker.average(), packed, 1));

    // Nothing outside the shape changed, including the cut corners.
    bool outside_untouched = true;
    for (int y = 0; y < COVER_SIDE; ++y) {
      for (int x = 0; x < COVER_SIDE; ++x) {
        uint32_t outer = 0, inner = 0;
        coverage(PANEL, x, y, outer, inner);
        if (outer != 0) continue;
        const size_t offset = (static_cast<size_t>(y) * COVER_SIDE + x) * 2;
        if (baked.cover.data()[offset] != original[offset] || baked.cover.data()[offset + 1] != original[offset + 1])
          outside_untouched = false;
      }
    }
    CHECK(outside_untouched);

    // Inside it is the toned colour (the dither averages out over a block).
    const Rgb glass = toned(packed, look);
    CHECK(near(block_average(baked.cover.data(), big_endian, 232, 352, 16), glass, 2));
    CHECK(near(block_average(baked.cover.data(), big_endian, 40, 300, 16), glass, 2));
    CHECK(near(block_average(baked.cover.data(), big_endian, 424, 440, 16), glass, 2));
    // Every pixel is one of the two levels around the exact colour.
    bool two_levels = true;
    for (int y = 300; y < 420; ++y)
      for (int x = 60; x < 420; ++x)
        if (!near(cover_pixel(baked.cover.data(), big_endian, x, y), glass, 9)) two_levels = false;
    CHECK(two_levels);

    // The border line is lighter than the glass, on all four sides.
    const uint32_t inside = luma(block_average(baked.cover.data(), big_endian, 232, 352, 16));
    uint32_t line[4] = {0, 0, 0, 0};
    for (int i = 0; i < 64; ++i) {
      line[0] += luma(cover_pixel(baked.cover.data(), big_endian, 200 + i, 260));
      line[1] += luma(cover_pixel(baked.cover.data(), big_endian, 200 + i, 467));
      line[2] += luma(cover_pixel(baked.cover.data(), big_endian, 12, 320 + i));
      line[3] += luma(cover_pixel(baked.cover.data(), big_endian, 467, 320 + i));
    }
    const uint32_t expected = luma(mix(glass, Rgb{255, 255, 255}, look.border_mix_q8));
    for (const uint32_t sum : line) {
      CHECK(sum / 64 > inside + 10);
      CHECK(std::abs(static_cast<int>(sum / 64) - static_cast<int>(expected)) <= 3);
    }
    // One pixel further in it is glass again.
    uint32_t second = 0;
    for (int i = 0; i < 64; ++i) second += luma(cover_pixel(baked.cover.data(), big_endian, 200 + i, 261));
    CHECK(std::abs(static_cast<int>(second / 64) - static_cast<int>(inside)) <= 3);
  }
}

static void test_bake_picture() {
  Baked baked;
  // Left half dark, right half bright: a hard edge under the glass.
  fill_cover(baked.cover.data(), false, [](int x, int) { return x < 240 ? Rgb{16, 16, 16} : Rgb{240, 240, 240}; });
  GlassLook look;
  look.tint_mix_q8 = 0;  // only the blur
  look.border_mix_q8 = 0;
  baked.run(false, PANEL, look);
  // Above the glass the edge is still hard.
  CHECK(cover_pixel(baked.cover.data(), false, 239, 200).r < 40);
  CHECK(cover_pixel(baked.cover.data(), false, 240, 200).r > 220);
  // Under the glass it is a wide, smooth ramp.
  int previous = -1;
  bool monotonic = true;
  int ramp_columns = 0;
  for (int x = 16; x + 8 <= 464; x += 8) {
    const int value = block_average(baked.cover.data(), false, x, 352, 8).r;
    if (value < previous - 1) monotonic = false;
    if (value > 30 && value < 226) ++ramp_columns;
    previous = value;
  }
  CHECK(monotonic);
  CHECK(ramp_columns >= 4);  // at least 32 pixels wide
  CHECK(near(block_average(baked.cover.data(), false, 32, 352, 8), Rgb{16, 16, 16}, 3));
  CHECK(near(block_average(baked.cover.data(), false, 432, 352, 8), Rgb{240, 240, 240}, 3));
  // The middle of the ramp sits on the old edge.
  CHECK(std::abs(block_average(baked.cover.data(), false, 236, 352, 8).r - 128) <= 8);

  // A value between two 5-bit levels is shown as a mix of both.
  Baked grey;
  fill_cover(grey.cover.data(), false, [](int, int) { return Rgb{255, 255, 255}; });
  GlassLook dim;
  dim.tint = Rgb{0, 0, 0};
  dim.tint_mix_q8 = 141;  // white becomes 115: between the levels 107 and 115 / 111 and 115
  dim.border_mix_q8 = 0;
  grey.run(false, PANEL, dim);
  const Rgb target = toned(Rgb{255, 255, 255}, dim);
  int levels[256] = {};
  for (int y = 320; y < 400; ++y)
    for (int x = 100; x < 380; ++x) ++levels[cover_pixel(grey.cover.data(), false, x, y).r];
  int distinct = 0;
  for (const int count : levels)
    if (count > 0) ++distinct;
  CHECK(distinct >= 1 && distinct <= 2);
  CHECK(near(block_average(grey.cover.data(), false, 200, 340, 32), target, 1));
}

// The look the sheet really uses: white text must stay readable on any cover.
static void test_panel_look() {
  CHECK(PANEL_SHAPE.x0 == 12 && PANEL_SHAPE.x1 == 467 && PANEL_SHAPE.y0 == 260 && PANEL_SHAPE.y1 == 467);
  CHECK(PANEL_SHAPE.radius == 28);
  struct Case {
    Rgb cover;
    uint32_t darkest;
    uint32_t brightest;
  };
  // White text needs a panel no brighter than about 115 (contrast 4.5 : 1).
  const Case cases[] = {
      {Rgb{255, 255, 255}, 80, 115}, {Rgb{255, 235, 80}, 70, 115}, {Rgb{0, 0, 0}, 5, 20},
      {Rgb{200, 30, 30}, 30, 80},    {Rgb{40, 60, 160}, 25, 70},
  };
  for (const Case &item : cases) {
    Baked baked;
    static Rgb colour;
    colour = item.cover;
    fill_cover(baked.cover.data(), false, [](int, int) { return colour; });
    baked.run(false, PANEL_SHAPE, PANEL_LOOK);
    const uint32_t brightness = luma(block_average(baked.cover.data(), false, 224, 340, 32));
    CHECK(brightness >= item.darkest && brightness <= item.brightest);
    // The cover above the panel is the clean picture.
    CHECK(cover_pixel(baked.cover.data(), false, 240, 120) == expand(pack(item.cover)));
  }
  // The glass keeps the cover's hue (richer, not greyer).
  const Rgb red = toned(Rgb{200, 30, 30}, PANEL_LOOK);
  CHECK(red.r > 2 * red.g && red.r > 2 * red.b);
  // A wide blur: a hard edge under the panel spreads over more than 60 pixels.
  Baked edge;
  fill_cover(edge.cover.data(), false, [](int x, int) { return x < 240 ? Rgb{0, 0, 0} : Rgb{120, 120, 120}; });
  GlassLook only_blur = PANEL_LOOK;
  only_blur.tint_mix_q8 = 0;
  only_blur.border_mix_q8 = 0;
  edge.run(false, PANEL_SHAPE, only_blur);
  int ramp_columns = 0;
  for (int x = 16; x + 8 <= 464; x += 8) {
    const int value = block_average(edge.cover.data(), false, x, 352, 8).r;
    if (value > 6 && value < 114) ++ramp_columns;
  }
  CHECK(ramp_columns >= 8);
}

// The job cut into steps gives exactly the picture the whole job gives.
static void test_steps_match_one_pass() {
  const auto picture = [](int x, int y) {
    // Hard edges, a gradient and some fine texture.
    const uint8_t stripe = ((x / 37) + (y / 23)) & 1 ? 230 : 25;
    return Rgb{stripe, static_cast<uint8_t>((x * 255) / 479), static_cast<uint8_t>((x * 7 + y * 13) & 0xFF)};
  };
  for (const GlassLook &look : {PANEL_LOOK, GlassLook{}}) {
    Baked stepped;
    fill_cover(stepped.cover.data(), false, picture);
    stepped.run(false, PANEL_SHAPE, look);

    Guarded cover(COVER_BYTES), thumb(THUMB_BYTES), small(SMALL_BYTES);
    std::vector<uint16_t> words(LINE_WORDS);
    fill_cover(cover.data(), false, picture);
    thumbnail_rows(cover.data(), false, 0, THUMB_SIDE, thumb.data(), small.data());
    const Rgb average = average_colour(small.data(), static_cast<size_t>(THUMB_SIDE) * THUMB_SIDE);
    // The same band the baker works on.
    int first = 0, last = 0;
    uint32_t weight = 0;
    detail::sample_position(PANEL_SHAPE.y0, first, weight);
    detail::sample_position(PANEL_SHAPE.y1, last, weight);
    const int reach = look.blur_radius * look.blur_passes + look.blur_radius;
    const int band_begin = first - reach < 0 ? 0 : first - reach;
    const int band_end = last + 2 + reach > THUMB_SIDE ? THUMB_SIDE : last + 2 + reach;
    for (int pass = 0; pass < look.blur_passes; ++pass)
      box_blur_horizontal(small.data(), band_begin, band_end, look.blur_radius);
    for (int pass = 0; pass < look.blur_passes; ++pass)
      box_blur_vertical(small.data(), band_begin, band_end, look.blur_radius);
    tone_rows(small.data(), band_begin, band_end, look);
    StretchedLines lines;
    lines.words = words.data();
    bake_rows(cover.data(), false, small.data(), PANEL_SHAPE, look, lines, 0, COVER_SIDE);

    CHECK(std::memcmp(stepped.cover.data(), cover.data(), COVER_BYTES) == 0);
    CHECK(std::memcmp(stepped.thumb.data(), thumb.data(), THUMB_BYTES) == 0);
    CHECK(stepped.baker.average() == average);
    CHECK(cover.intact() && thumb.intact() && small.intact());
  }
}

static void test_baker_guards() {
  CoverBaker baker;
  CHECK(baker.step());  // nothing to do
  CHECK(!baker.busy() && !baker.done());
  Guarded cover(COVER_BYTES);
  Workspace empty;
  CHECK(!baker.begin(cover.data(), false, nullptr, empty, PANEL, GlassLook{}));
  CHECK(!baker.busy());
  CHECK(!baker.begin(nullptr, false, nullptr, empty, PANEL, GlassLook{}));

  // Without a thumbnail buffer, and with a look that does not blur.
  Baked baked;
  fill_cover(baked.cover.data(), false, [](int x, int y) {
    return Rgb{static_cast<uint8_t>(x / 2), static_cast<uint8_t>(y / 2), 90};
  });
  Workspace workspace;
  workspace.small = baked.small.data();
  workspace.lines = reinterpret_cast<uint16_t *>(baked.lines.data());
  GlassLook sharp;
  sharp.blur_passes = 0;
  CHECK(baked.baker.begin(baked.cover.data(), false, nullptr, workspace, PANEL, sharp));
  CHECK(baked.baker.busy());
  int steps = 0;
  while (!baked.baker.step() && steps < 1000) ++steps;
  CHECK(baked.baker.done() && !baked.baker.busy());
  CHECK(baked.cover.intact() && baked.small.intact() && baked.lines.intact());
  // A new job can start on the same baker; reset() abandons one.
  CHECK(baked.baker.begin(baked.cover.data(), false, nullptr, workspace, PANEL, GlassLook{}));
  CHECK(baked.baker.busy());
  baked.baker.reset();
  CHECK(!baked.baker.busy() && baked.baker.step());

  // A shape that hangs over the picture is clipped.
  const GlassShape over{-20, 400, 600, 600, 28};
  Baked clipped;
  fill_cover(clipped.cover.data(), false, [](int, int) { return Rgb{90, 90, 90}; });
  clipped.run(false, over, GlassLook{});
  CHECK(cover_pixel(clipped.cover.data(), false, 240, 399) == expand(pack(Rgb{90, 90, 90})));
  CHECK(luma(block_average(clipped.cover.data(), false, 232, 440, 16)) < 80);
}

static void test_header_picture() {
  Guarded thumb(THUMB_BYTES);
  for (int y = 0; y < THUMB_SIDE; ++y)
    for (int x = 0; x < THUMB_SIDE; ++x)
      store_pixel(thumb.data() + (static_cast<size_t>(y) * THUMB_SIDE + x) * 2,
                  pack(x < 60 ? Rgb{255, 0, 0} : Rgb{0, 255, 0}), false);
  Guarded out(40 * 40 * 2);
  const Rgb background{10, 20, 30};
  header_picture(thumb.data(), false, 3, 8, background, out.data(), 80, false);
  CHECK(out.intact());
  const auto at = [&](int x, int y) {
    return expand(load_pixel(out.data() + (static_cast<size_t>(y) * 40 + x) * 2, false));
  };
  CHECK(at(10, 20) == (Rgb{255, 0, 0}));
  CHECK(at(30, 20) == (Rgb{0, 255, 0}));
  // The corners are the background, so the picture needs no mask.
  CHECK(at(0, 0) == expand(pack(background)));
  CHECK(at(39, 0) == expand(pack(background)));
  CHECK(at(0, 39) == expand(pack(background)));
  CHECK(at(39, 39) == expand(pack(background)));
  CHECK(at(0, 20) == (Rgb{255, 0, 0}));  // straight edges are picture
  // Rows further apart (a draw buffer with padding) and the other byte order.
  Guarded wide(40 * 96);
  header_picture(thumb.data(), false, 3, 8, background, wide.data(), 96, true);
  CHECK(wide.intact());
  CHECK(expand(load_pixel(wide.data() + 20 * 96 + 10 * 2, true)) == (Rgb{255, 0, 0}));
  CHECK(expand(load_pixel(wide.data() + 20 * 96 + 30 * 2, true)) == (Rgb{0, 255, 0}));
  CHECK(wide.data()[20 * 96 + 80] == GUARD);  // the padding is left alone
  // Unusable arguments write nothing.
  Guarded untouched(40 * 40 * 2);
  header_picture(thumb.data(), false, 7, 8, background, untouched.data(), 80, false);
  header_picture(nullptr, false, 3, 8, background, untouched.data(), 80, false);
  header_picture(thumb.data(), false, 3, 8, background, untouched.data(), 79, false);  // rows would overlap
  bool clean = true;
  for (size_t i = 0; i < untouched.size; ++i)
    if (untouched.data()[i] != GUARD) clean = false;
  CHECK(clean);
}

// The lyrics background: fills all 480 x 480 pixels and nothing past them, a
// flat thumbnail stays flat (no border line, no rounded corners) and comes out
// darker, a bright one is pressed down far enough for white text, and a hard
// edge in the thumbnail turns into a soft ramp.
static void test_lyrics_backdrop() {
  std::vector<uint8_t> thumb(THUMB_BYTES);
  std::vector<uint8_t> small(SMALL_BYTES);
  std::vector<uint16_t> words(LINE_WORDS);
  Guarded out(COVER_BYTES);

  const Rgb mid{120, 90, 200};
  for (size_t i = 0; i < THUMB_BYTES; i += 2) store_pixel(thumb.data() + i, pack(mid), true);
  lyrics_backdrop(thumb.data(), true, small.data(), words.data(), out.data(), false);
  CHECK(out.intact());
  Rgb first = expand(load_pixel(out.data(), false));
  uint32_t lo = 255, hi = 0;
  for (size_t i = 0; i < COVER_BYTES; i += 2) {
    const uint32_t l = luma(expand(load_pixel(out.data() + i, false)));
    lo = l < lo ? l : lo;
    hi = l > hi ? l : hi;
  }
  CHECK(hi - lo <= 8);  // flat but for the dithering
  CHECK(luma(first) < luma(mid));

  const Rgb white{255, 255, 255};
  for (size_t i = 0; i < THUMB_BYTES; i += 2) store_pixel(thumb.data() + i, pack(white), false);
  lyrics_backdrop(thumb.data(), false, small.data(), words.data(), out.data(), false);
  CHECK(out.intact());
  for (size_t i = 0; i < COVER_BYTES; i += 2) {
    if (luma(expand(load_pixel(out.data() + i, false))) > 150) {
      CHECK(false);
      break;
    }
  }

  // Left half black, right half white: the middle of the row is a ramp.
  for (int y = 0; y < THUMB_SIDE; ++y)
    for (int x = 0; x < THUMB_SIDE; ++x)
      store_pixel(thumb.data() + (static_cast<size_t>(y) * THUMB_SIDE + x) * 2,
                  pack(x < THUMB_SIDE / 2 ? Rgb{0, 0, 0} : white), false);
  lyrics_backdrop(thumb.data(), false, small.data(), words.data(), out.data(), false);
  const uint8_t *row = out.data() + static_cast<size_t>(COVER_SIDE / 2) * COVER_SIDE * 2;
  // The edge is softened over a few pixels only (the light blur keeps the
  // cover's outline): a ramp right at the edge, flat a little further out.
  const uint32_t left = luma(expand(load_pixel(row + 232 * 2, false)));
  const uint32_t centre = luma(expand(load_pixel(row + 240 * 2, false)));
  const uint32_t right = luma(expand(load_pixel(row + 248 * 2, false)));
  CHECK(left < centre && centre < right);
  const uint32_t far_left = luma(expand(load_pixel(row + 200 * 2, false)));
  const uint32_t far_right = luma(expand(load_pixel(row + 280 * 2, false)));
  CHECK(far_left <= 8);
  CHECK(far_right >= 60);
}

int main() {
  test_pixels();
  test_tone();
  test_thumbnail();
  test_blur();
  test_shape();
  test_sampling();
  test_bake_flat();
  test_bake_picture();
  test_panel_look();
  test_steps_match_one_pass();
  test_baker_guards();
  test_header_picture();
  test_lyrics_backdrop();
  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "now_playing_art_test: ok\n";
  return EXIT_SUCCESS;
}
