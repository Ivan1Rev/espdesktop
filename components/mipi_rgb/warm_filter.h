#pragma once

// Warm light ("yellow light", fork add-on, phase P8): makes every pixel warmer
// on its way into the frame buffer. Green and blue are scaled down, red is
// left alone. Level 0 is off: FrameBufferPair::write() then copies rows with
// memcpy exactly as before (one branch).
//
// The frame buffer holds RGB565 big-endian (LVGL swaps the bytes for this
// panel): in memory the first byte is RRRRRGGG and the second GGGBBBBB. Read
// as a little-endian uint16_t that is v = (second << 8) | first; swapping the
// two bytes gives the ordinary RGB565 value.
//
// Pure C++ (no ESPHome, no LVGL): the host tests include it directly.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace esphome::mipi_rgb {

class WarmFilter {
 public:
  static constexpr uint8_t MAX_LEVEL = 100;
  // At level 100 (about a 2700 K lamp): green x0.80, blue x0.45. In between the
  // factors move in a straight line, so 40 is a mild evening tint.
  static constexpr uint32_t GREEN_DROP_AT_MAX = 20;  // percent
  static constexpr uint32_t BLUE_DROP_AT_MAX = 55;   // percent

  WarmFilter() { this->set_level(0); }

  // 0..100 (larger values count as 100). Rebuilds the tables. Returns true
  // when the level changed (the caller then redraws the whole screen).
  bool set_level(uint32_t level) {
    if (level > MAX_LEVEL) level = MAX_LEVEL;
    const bool changed = level != this->level_;
    this->level_ = static_cast<uint8_t>(level);
    const uint32_t green_keep = 10000 - GREEN_DROP_AT_MAX * level;  // in 1/10000
    const uint32_t blue_keep = 10000 - BLUE_DROP_AT_MAX * level;
    for (uint32_t r = 0; r < 32; ++r) this->red_[r] = static_cast<uint8_t>(r);
    for (uint32_t g = 0; g < 64; ++g) this->green_[g] = static_cast<uint8_t>((g * green_keep + 5000) / 10000);
    for (uint32_t b = 0; b < 32; ++b) this->blue_[b] = static_cast<uint8_t>((b * blue_keep + 5000) / 10000);
    return changed;
  }

  uint8_t level() const { return this->level_; }
  bool active() const { return this->level_ != 0; }

  // True when this display draws through FrameBufferPair (set by the driver at
  // setup); without it the level is kept but nothing is tinted.
  bool supported() const { return this->supported_; }
  void set_supported(bool supported) { this->supported_ = supported; }

  // One pixel as it sits in the frame buffer (big-endian RGB565 read as a
  // little-endian uint16_t), tinted.
  uint16_t apply(uint16_t stored) const {
    const uint32_t c = static_cast<uint32_t>(((stored & 0xFFu) << 8) | (stored >> 8));
    const uint32_t out = (static_cast<uint32_t>(this->red_[c >> 11]) << 11) |
                         (static_cast<uint32_t>(this->green_[(c >> 5) & 0x3Fu]) << 5) | this->blue_[c & 0x1Fu];
    return static_cast<uint16_t>(((out & 0xFFu) << 8) | (out >> 8));
  }

  // Copies `count` pixels, tinted. `src` may be unaligned (LVGL's draw buffer
  // is 2-byte aligned, but the source rectangle can start anywhere).
#if defined(__GNUC__) && !defined(__clang__)
  __attribute__((optimize("O2")))
#endif
  void copy(uint16_t *dst, const uint8_t *src, size_t count) const {
    if ((reinterpret_cast<uintptr_t>(src) & 1u) == 0) {
      // The usual case: plain 16-bit loads, and two pixels per 32-bit store
      // into the frame buffer (PSRAM: half the write transactions).
      const auto *pixels = reinterpret_cast<const uint16_t *>(src);
      size_t i = 0;
      if (count > 0 && (reinterpret_cast<uintptr_t>(dst) & 2u) != 0) {
        dst[0] = this->apply(pixels[0]);
        i = 1;
      }
      using Pair = uint32_t __attribute__((may_alias));
      for (; i + 1 < count; i += 2) {
        const uint32_t first = this->apply(pixels[i]);
        const uint32_t second = this->apply(pixels[i + 1]);
        *reinterpret_cast<Pair *>(dst + i) = first | (second << 16);  // little-endian: dst[i] first
      }
      if (i < count) dst[i] = this->apply(pixels[i]);
      return;
    }
    for (size_t i = 0; i < count; ++i) {
      uint16_t pixel;
      std::memcpy(&pixel, src + i * 2, sizeof(pixel));
      dst[i] = this->apply(pixel);
    }
  }

  // The tables, for the tests.
  uint8_t red(uint32_t r) const { return this->red_[r & 31]; }
  uint8_t green(uint32_t g) const { return this->green_[g & 63]; }
  uint8_t blue(uint32_t b) const { return this->blue_[b & 31]; }

 protected:
  uint8_t level_{0xFF};  // set_level(0) in the constructor reports a change once
  bool supported_{false};
  uint8_t red_[32]{};
  uint8_t green_[64]{};
  uint8_t blue_[32]{};
};

// The panel's one filter. A function-local static: zero-initialised tables in
// internal RAM (.bss), shared by the driver and the settings code.
inline WarmFilter &warm_filter() {
  static WarmFilter filter;
  return filter;
}

}  // namespace esphome::mipi_rgb
