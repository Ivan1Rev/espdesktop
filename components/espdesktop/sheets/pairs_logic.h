#pragma once

// Rules of the "Pairs" memory game: 16 face-down tiles hide eight pairs of
// pictures. No LVGL here, so the host tests can drive it
// (tests/firmware/games_logic_test.cpp).
//
// - A tap turns a face-down tile over. The second tile of a turn counts one
//   move: a matching pair stays open, otherwise both turn back after
//   MISMATCH_MS (taps meanwhile are ignored).
// - All eight pairs open = solved in moves() moves.
//
// Random numbers come from the caller (the sheet uses the hardware random
// source).

#include <array>
#include <cstddef>
#include <cstdint>

namespace espdesktop::sheets::pairs {

inline constexpr int TILES = 16;
inline constexpr int KINDS = TILES / 2;
inline constexpr uint32_t MISMATCH_MS = 900;

enum class TileState : uint8_t { HIDDEN, OPEN, MATCHED };

using Deck = std::array<uint8_t, TILES>;  // picture 0..7 per tile

// Fisher-Yates shuffle of 0,0,1,1,...,7,7. `random(i)` must return any
// 32-bit number; it is called TILES - 1 times.
template <typename Random> Deck shuffled_deck(Random &&random) {
  Deck deck{};
  for (int i = 0; i < TILES; ++i) deck[i] = static_cast<uint8_t>(i / 2);
  for (int i = TILES - 1; i > 0; --i) {
    const int j = static_cast<int>(random() % static_cast<uint32_t>(i + 1));
    const uint8_t t = deck[i];
    deck[i] = deck[j];
    deck[j] = t;
  }
  return deck;
}

enum class TapResult : uint8_t {
  IGNORED,   // not a face-down tile, waiting for a mismatch, or solved
  OPENED,    // first tile of a turn
  MATCHED,   // second tile, a pair
  MISMATCH,  // second tile, no pair: both turn back after MISMATCH_MS
};

class Game {
 public:
  void reset(const Deck &deck) {
    deck_ = deck;
    state_.fill(TileState::HIDDEN);
    first_ = -1;
    second_ = -1;
    moves_ = 0;
    matched_ = 0;
    waiting_ = false;
  }

  TapResult tap(int tile, uint32_t now_ms) {
    if (tile < 0 || tile >= TILES || waiting_ || solved() || state_[tile] != TileState::HIDDEN)
      return TapResult::IGNORED;
    state_[tile] = TileState::OPEN;
    if (first_ < 0) {
      first_ = tile;
      return TapResult::OPENED;
    }
    ++moves_;
    if (deck_[first_] == deck_[tile]) {
      state_[first_] = TileState::MATCHED;
      state_[tile] = TileState::MATCHED;
      first_ = -1;
      ++matched_;
      return TapResult::MATCHED;
    }
    second_ = tile;
    waiting_ = true;
    since_ms_ = now_ms;
    return TapResult::MISMATCH;
  }

  // Turns a mismatched pair back once MISMATCH_MS have passed. Returns true
  // when it did (the two tiles are first_turned() / second_turned()).
  bool settle(uint32_t now_ms) {
    if (!waiting_ || now_ms - since_ms_ < MISMATCH_MS) return false;
    state_[first_] = TileState::HIDDEN;
    state_[second_] = TileState::HIDDEN;
    turned_[0] = first_;
    turned_[1] = second_;
    first_ = -1;
    second_ = -1;
    waiting_ = false;
    return true;
  }

  // Milliseconds until settle() turns the pair back (0 when not waiting).
  uint32_t settle_in(uint32_t now_ms) const {
    if (!waiting_) return 0;
    const uint32_t passed = now_ms - since_ms_;
    return passed >= MISMATCH_MS ? 0 : MISMATCH_MS - passed;
  }

  bool waiting() const { return waiting_; }
  bool solved() const { return matched_ == KINDS; }
  uint32_t moves() const { return moves_; }
  int matched_pairs() const { return matched_; }
  TileState state(int tile) const { return state_[tile]; }
  uint8_t picture(int tile) const { return deck_[tile]; }
  int turned(int k) const { return turned_[k]; }

 private:
  Deck deck_{};
  std::array<TileState, TILES> state_{};
  int first_{-1};
  int second_{-1};
  int turned_[2]{-1, -1};
  uint32_t moves_{0};
  int matched_{0};
  bool waiting_{false};
  uint32_t since_ms_{0};
};

}  // namespace espdesktop::sheets::pairs
