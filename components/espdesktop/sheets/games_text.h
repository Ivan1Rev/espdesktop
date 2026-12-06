#pragma once

// Small pure helpers shared by the game sheets: the subtitle text and the
// swipe direction. No LVGL here (tests/firmware/games_logic_test.cpp).

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace espdesktop::sheets::games {

// "3,412". `out` needs 14 bytes for any uint32_t.
inline void format_count(char *out, size_t size, uint32_t value) {
  char digits[12];
  const int n = std::snprintf(digits, sizeof(digits), "%u", static_cast<unsigned>(value));
  size_t o = 0;
  for (int i = 0; i < n && o + 1 < size; ++i) {
    if (i > 0 && (n - i) % 3 == 0 && o + 2 < size) out[o++] = ',';
    out[o++] = digits[i];
  }
  if (size > 0) out[o < size ? o : size - 1] = '\0';
}

// "Score 3,412 · Best 9,880". `have_best` false -> "Best –" (no game yet).
inline void stat_line(char *out, size_t size, const char *first_name, uint32_t first, const char *second_name,
                      uint32_t second, bool have_second = true) {
  char a[16];
  char b[16];
  format_count(a, sizeof(a), first);
  if (have_second) {
    format_count(b, sizeof(b), second);
  } else {
    std::snprintf(b, sizeof(b), "\xE2\x80\x93");  // en dash
  }
  std::snprintf(out, size, "%s %s \xC2\xB7 %s %s", first_name, a, second_name, b);
}

enum class Swipe : uint8_t { NONE, UP, DOWN, LEFT, RIGHT };

// A finger that moved at least `min_distance` pixels, clearly more along one
// axis than the other, is a swipe in that direction.
inline Swipe classify_swipe(int32_t dx, int32_t dy, int32_t min_distance) {
  const int32_t ax = dx < 0 ? -dx : dx;
  const int32_t ay = dy < 0 ? -dy : dy;
  if (ax < min_distance && ay < min_distance) return Swipe::NONE;
  // Diagonal drags (within about 34 degrees of 45) are not a direction.
  if (ax * 2 < ay * 3 && ay * 2 < ax * 3) return Swipe::NONE;
  if (ax > ay) return dx > 0 ? Swipe::RIGHT : Swipe::LEFT;
  return dy > 0 ? Swipe::DOWN : Swipe::UP;
}

}  // namespace espdesktop::sheets::games
