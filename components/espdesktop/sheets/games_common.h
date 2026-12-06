#pragma once

// What the four game sheets (merge, snake, tic-tac-toe, pairs) share: their
// fonts, the best scores kept in NVS, a swipe / tap surface for a board, and
// the hardware random source. The rules of each game live in its pure
// *_logic.h header.

#include <cstdint>
#include <string>

#include "sheet.h"
#include "games_text.h"

namespace espdesktop::sheets::games {

// Bold digit fonts for the Merge tiles (common/device/sheets.yaml), largest
// first: 1-2 digits, 3-4 digits, 5-6 digits.
struct GameFonts {
  const lv_font_t *digits_large{nullptr};   // Roboto Bold 34, "0123456789"
  const lv_font_t *digits_medium{nullptr};  // Roboto Bold 28
  const lv_font_t *digits_small{nullptr};   // Roboto Bold 22
};
void bind_fonts(const GameFonts &fonts);
const GameFonts &game_fonts();

// Best scores, one small NVS value each ("espdesktop_game" / key). Read once,
// written only when a new value is stored.
enum class BestKey : uint8_t { MERGE, SNAKE, PAIRS, COUNT };
// 0 when nothing was stored yet.
uint32_t best(BestKey key);
void store_best(BestKey key, uint32_t value);
// P11: forgets every best score (the "Best scores" sheet). Returns false when
// the panel could not write.
bool reset_bests();

// Hardware random number.
uint32_t random32();

// Makes `obj` a board that takes swipes: a finger that moves 24 px or more,
// mostly along one axis, calls `on_swipe` once per press (while the finger is
// still down, so the game answers at once); a press that ends without moving
// calls `on_tap` with the point. A swipe that starts on the board is never the
// sheet's left-edge back gesture. Press guards as bind_tap().
using SwipeHandler = void (*)(Swipe swipe);
using PointHandler = void (*)(int32_t x, int32_t y);
void bind_swipes(lv_obj_t *obj, SwipeHandler on_swipe, PointHandler on_tap = nullptr);

// Debug state (builds with the debug remote): `ext.games.<name>` is what
// `describe` appends (one JSON value). Up to four games.
void register_debug(const char *name, void (*describe)(std::string &json));

// Colours of the games (mock-up 15 and the sheet palette).
inline constexpr uint32_t COLOR_MINT = 0x5FD6A3;

}  // namespace espdesktop::sheets::games
