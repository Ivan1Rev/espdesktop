// Warm light (phase P8): the tables, the byte order of the frame buffer and
// the copy into FrameBufferPair.
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../../components/mipi_rgb/frame_buffer_pair.h"

using esphome::mipi_rgb::FrameBufferPair;
using esphome::mipi_rgb::WarmFilter;

namespace {

// RGB565 as the frame buffer stores it: big-endian, read as little-endian.
uint16_t stored(uint32_t r, uint32_t g, uint32_t b) {
  const uint16_t c = static_cast<uint16_t>((r << 11) | (g << 5) | b);
  return static_cast<uint16_t>((c >> 8) | (c << 8));
}

void unpack(uint16_t value, uint32_t &r, uint32_t &g, uint32_t &b) {
  const uint16_t c = static_cast<uint16_t>((value >> 8) | (value << 8));
  r = c >> 11;
  g = (c >> 5) & 63;
  b = c & 31;
}

}  // namespace

int main() {
  WarmFilter filter;
  // Off by default: identity tables, nothing active.
  assert(!filter.active() && filter.level() == 0);
  for (uint32_t v = 0; v < 64; ++v) assert(filter.green(v) == v);
  for (uint32_t v = 0; v < 32; ++v) assert(filter.blue(v) == v && filter.red(v) == v);
  assert(!filter.set_level(0));  // no change

  // 100: green x0.80, blue x0.45, red untouched.
  assert(filter.set_level(100) && filter.active());
  assert(filter.green(63) == 50);  // 63 * 0.80 = 50.4
  assert(filter.blue(31) == 14);   // 31 * 0.45 = 13.95
  assert(filter.red(31) == 31 && filter.red(0) == 0);
  assert(filter.green(0) == 0 && filter.blue(0) == 0);
  // Levels above 100 count as 100.
  assert(!filter.set_level(250) && filter.level() == 100);

  // 40: green x0.92, blue x0.78.
  assert(filter.set_level(40));
  assert(filter.green(63) == 58);  // 57.96
  assert(filter.blue(31) == 24);   // 24.18
  // Tables never grow a channel and keep the order of values.
  for (uint32_t level = 0; level <= 100; level += 5) {
    filter.set_level(level);
    for (uint32_t v = 1; v < 64; ++v) assert(filter.green(v) <= v && filter.green(v) >= filter.green(v - 1));
    for (uint32_t v = 1; v < 32; ++v) assert(filter.blue(v) <= v && filter.blue(v) >= filter.blue(v - 1));
  }

  // Byte order: white at 100 keeps red, drops green and blue as the tables say.
  filter.set_level(100);
  uint32_t r, g, b;
  unpack(filter.apply(stored(31, 63, 31)), r, g, b);
  assert(r == 31 && g == 50 && b == 14);
  unpack(filter.apply(stored(0, 0, 0)), r, g, b);
  assert(r == 0 && g == 0 && b == 0);
  // Every pixel value: red bits unchanged, green / blue from the tables.
  for (uint32_t value = 0; value < 65536; ++value) {
    const uint16_t pixel = static_cast<uint16_t>(value);
    uint32_t r0, g0, b0, r1, g1, b1;
    unpack(pixel, r0, g0, b0);
    unpack(filter.apply(pixel), r1, g1, b1);
    assert(r1 == r0 && g1 == filter.green(g0) && b1 == filter.blue(b0));
  }

  // copy(): aligned and unaligned sources give the same result.
  std::array<uint16_t, 5> source{stored(31, 63, 31), stored(10, 20, 30), stored(0, 63, 0), stored(31, 0, 0),
                                 stored(1, 2, 3)};
  std::array<uint16_t, 5> aligned{}, unaligned{};
  filter.copy(aligned.data(), reinterpret_cast<const uint8_t *>(source.data()), source.size());
  std::vector<uint8_t> shifted(source.size() * 2 + 1);
  std::memcpy(shifted.data() + 1, source.data(), source.size() * 2);
  filter.copy(unaligned.data(), shifted.data() + 1, source.size());
  for (size_t i = 0; i < source.size(); ++i) {
    assert(aligned[i] == filter.apply(source[i]));
    assert(unaligned[i] == aligned[i]);
  }

  // Every start alignment of the destination and odd / even lengths (the
  // copy writes pixel pairs with 32-bit stores).
  {
    std::array<uint16_t, 16> src{};
    for (size_t i = 0; i < src.size(); ++i) src[i] = static_cast<uint16_t>(0x1234u * (i + 1));
    for (size_t start = 0; start < 4; ++start) {
      for (size_t count = 0; count <= 11; ++count) {
        std::array<uint16_t, 20> dst{};
        dst.fill(0xBEEF);
        filter.copy(dst.data() + start, reinterpret_cast<const uint8_t *>(src.data()), count);
        for (size_t i = 0; i < dst.size(); ++i) {
          if (i >= start && i < start + count) assert(dst[i] == filter.apply(src[i - start]));
          else assert(dst[i] == 0xBEEF);
        }
      }
    }
  }

  // FrameBufferPair: level 0 copies the bytes unchanged; a level tints them.
  auto &shared = esphome::mipi_rgb::warm_filter();
  std::array<uint16_t, 8> front{}, back{};
  FrameBufferPair frames;
  frames.reset(front.data(), back.data(), 4, 2);
  std::array<uint16_t, 4> strip{stored(31, 63, 31), stored(31, 63, 31), stored(5, 6, 7), stored(0, 0, 31)};
  shared.set_level(0);
  assert(frames.write(0, 0, 4, 1, reinterpret_cast<const uint8_t *>(strip.data()), 0, 0, 0));
  for (int i = 0; i < 4; ++i) assert(back[i] == strip[i]);
  shared.set_level(100);
  assert(frames.write(0, 1, 4, 1, reinterpret_cast<const uint8_t *>(strip.data()), 0, 0, 0));
  for (int i = 0; i < 4; ++i) assert(back[4 + i] == shared.apply(strip[i]));
  unpack(back[4], r, g, b);
  assert(r == 31 && g == 50 && b == 14);
  // A source rectangle inside a wider buffer (x_offset / x_pad) is tinted too.
  std::array<uint16_t, 6> wide{0, stored(31, 63, 31), stored(31, 63, 31), 0, 0, 0};
  assert(frames.write(1, 0, 2, 1, reinterpret_cast<const uint8_t *>(wide.data()), 1, 0, 3));
  assert(back[1] == shared.apply(stored(31, 63, 31)) && back[2] == back[1]);
  shared.set_level(0);

  std::puts("warm_filter_test OK");
  return 0;
}
