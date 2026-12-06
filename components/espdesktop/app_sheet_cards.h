#pragma once

// App pop-ups (fork add-on, phase P6): pure helpers the card code uses to
// build the default app sheet's request (button_grid_basic_action_driver.h).
// No LVGL: host tested by tests/firmware/app_popup_logic_test.cpp.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace espdesktop::app_sheet {

// Average colour of an RGB565A8 picture (side x side RGB565 little-endian,
// then side x side alpha bytes), weighted by alpha. Returns false when the
// picture is (nearly) transparent.
inline bool average_colour(const uint8_t *pixels, int side, uint32_t &rgb) {
  if (!pixels || side <= 0) return false;
  const size_t count = static_cast<size_t>(side) * static_cast<size_t>(side);
  const uint8_t *alpha = pixels + count * 2;
  uint64_t r = 0, g = 0, b = 0, weight = 0;
  for (size_t i = 0; i < count; ++i) {
    const uint32_t a = alpha[i];
    if (a < 16) continue;
    const uint16_t packed = static_cast<uint16_t>(pixels[i * 2] | (pixels[i * 2 + 1] << 8));
    const uint32_t r5 = (packed >> 11) & 0x1F, g6 = (packed >> 5) & 0x3F, b5 = packed & 0x1F;
    r += static_cast<uint64_t>((r5 << 3) | (r5 >> 2)) * a;
    g += static_cast<uint64_t>((g6 << 2) | (g6 >> 4)) * a;
    b += static_cast<uint64_t>((b5 << 3) | (b5 >> 2)) * a;
    weight += a;
  }
  if (weight < 255u) return false;
  rgb = static_cast<uint32_t>((r / weight) << 16 | (g / weight) << 8 | (b / weight));
  return true;
}

// Card indices of a folder page in the order they show: the page's order
// string ("B,1,2w,,3" : B = the Back cell, a number = card number from 1 with
// an optional size letter, empty = a cell covered by a wide card), then any
// card the string does not mention. `count` cards exist.
inline std::vector<size_t> ordered_cards(const std::string &order, size_t count) {
  std::vector<size_t> out;
  std::vector<bool> seen(count, false);
  size_t start = 0;
  while (start <= order.size()) {
    size_t end = order.find(',', start);
    if (end == std::string::npos) end = order.size();
    size_t number = 0;
    bool digits = false;
    for (size_t i = start; i < end && order[i] >= '0' && order[i] <= '9'; ++i) {
      number = number * 10 + static_cast<size_t>(order[i] - '0');
      digits = true;
      if (number > 1000) break;
    }
    if (digits && number >= 1 && number <= count && !seen[number - 1]) {
      seen[number - 1] = true;
      out.push_back(number - 1);
    }
    if (end == order.size()) break;
    start = end + 1;
  }
  for (size_t i = 0; i < count; ++i)
    if (!seen[i]) out.push_back(i);
  return out;
}

}  // namespace espdesktop::app_sheet
