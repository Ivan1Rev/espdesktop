#pragma once

// Rules of the "Merge" game (sliding number tiles on a 4 x 4 board). No LVGL
// here, so the host tests can drive it (tests/firmware/games_logic_test.cpp).
//
// - A move slides every tile as far as it goes in one direction. Two equal
//   neighbours in the direction of the move merge into one tile of twice the
//   value; a tile made by a merge does not merge again in the same move. The
//   merged value is added to the score.
// - Only a move that changed the board places a new tile: a 2 (nine times in
//   ten) or a 4, on a random empty cell.
// - Reaching 2048 wins once ("You win", the player may keep going); a board
//   with no empty cell and no equal neighbours is over.
//
// Random numbers come from the caller (the sheet uses the hardware random
// source), so the tests can replay a game.

#include <array>
#include <cstddef>
#include <cstdint>

namespace espdesktop::sheets::merge {

inline constexpr int SIDE = 4;
inline constexpr int CELLS = SIDE * SIDE;
inline constexpr uint32_t WIN_VALUE = 2048;

using Board = std::array<uint32_t, CELLS>;  // 0 = empty; index = row * SIDE + column

enum class Direction : uint8_t { UP, DOWN, LEFT, RIGHT };

// Index of the k-th cell of `line` (0..3) when walking against the direction
// of the move: k = 0 is the cell the tiles slide towards.
inline int line_cell(Direction direction, int line, int k) {
  switch (direction) {
    case Direction::LEFT:
      return line * SIDE + k;
    case Direction::RIGHT:
      return line * SIDE + (SIDE - 1 - k);
    case Direction::UP:
      return k * SIDE + line;
    case Direction::DOWN:
    default:
      return (SIDE - 1 - k) * SIDE + line;
  }
}

struct SlideResult {
  bool changed{false};
  uint32_t gained{0};  // sum of the merged tiles
};

// Slides and merges in place.
inline SlideResult slide(Board &board, Direction direction) {
  SlideResult result;
  for (int line = 0; line < SIDE; ++line) {
    uint32_t in[SIDE];
    uint32_t out[SIDE] = {0, 0, 0, 0};
    for (int k = 0; k < SIDE; ++k) in[k] = board[line_cell(direction, line, k)];
    int filled = 0;
    bool last_merged = false;
    for (int k = 0; k < SIDE; ++k) {
      if (in[k] == 0) continue;
      if (filled > 0 && !last_merged && out[filled - 1] == in[k]) {
        out[filled - 1] *= 2;
        result.gained += out[filled - 1];
        last_merged = true;
      } else {
        out[filled++] = in[k];
        last_merged = false;
      }
    }
    for (int k = 0; k < SIDE; ++k) {
      const int cell = line_cell(direction, line, k);
      if (board[cell] != out[k]) result.changed = true;
      board[cell] = out[k];
    }
  }
  return result;
}

inline int empty_cells(const Board &board) {
  int count = 0;
  for (uint32_t v : board)
    if (v == 0) ++count;
  return count;
}

// True when some move would change the board.
inline bool can_move(const Board &board) {
  for (int row = 0; row < SIDE; ++row) {
    for (int column = 0; column < SIDE; ++column) {
      const uint32_t v = board[row * SIDE + column];
      if (v == 0) return true;
      if (column + 1 < SIDE && board[row * SIDE + column + 1] == v) return true;
      if (row + 1 < SIDE && board[(row + 1) * SIDE + column] == v) return true;
    }
  }
  return false;
}

inline uint32_t highest(const Board &board) {
  uint32_t best = 0;
  for (uint32_t v : board)
    if (v > best) best = v;
  return best;
}

// Places a 2 or a 4 on an empty cell. `pick` chooses the cell among the empty
// ones, `kind` the value (kind % 10 == 0 -> 4). Returns the cell, or -1 when
// the board is full.
inline int spawn(Board &board, uint32_t pick, uint32_t kind) {
  const int empty = empty_cells(board);
  if (empty == 0) return -1;
  int target = static_cast<int>(pick % static_cast<uint32_t>(empty));
  for (int i = 0; i < CELLS; ++i) {
    if (board[i] != 0) continue;
    if (target-- == 0) {
      board[i] = kind % 10 == 0 ? 4 : 2;
      return i;
    }
  }
  return -1;
}

enum class Phase : uint8_t {
  PLAYING,
  WON,   // 2048 reached: the "You win" banner shows until keep_going()
  OVER,  // no move left
};

class Game {
 public:
  // Clears the board and places two tiles. Each placement takes two random
  // numbers.
  void reset(uint32_t r1, uint32_t r2, uint32_t r3, uint32_t r4) {
    board_.fill(0);
    score_ = 0;
    moves_ = 0;
    phase_ = Phase::PLAYING;
    won_once_ = false;
    spawn(board_, r1, r2);
    spawn(board_, r3, r4);
  }

  // Only while PLAYING. Returns true when the board changed (then one tile
  // was placed with `pick` / `kind`).
  bool move(Direction direction, uint32_t pick, uint32_t kind) {
    if (phase_ != Phase::PLAYING) return false;
    const SlideResult slid = slide(board_, direction);
    if (!slid.changed) return false;
    score_ += slid.gained;
    ++moves_;
    spawn(board_, pick, kind);
    if (!won_once_ && highest(board_) >= WIN_VALUE) {
      won_once_ = true;
      phase_ = Phase::WON;
    } else if (!can_move(board_)) {
      phase_ = Phase::OVER;
    }
    return true;
  }

  // Leaves the "You win" banner; the game goes on (or is over at once when
  // the winning move also filled the board).
  void keep_going() {
    if (phase_ != Phase::WON) return;
    phase_ = can_move(board_) ? Phase::PLAYING : Phase::OVER;
  }

  const Board &board() const { return board_; }
  uint32_t score() const { return score_; }
  uint32_t moves() const { return moves_; }
  Phase phase() const { return phase_; }
  bool started() const { return highest(board_) != 0; }

  // For tests.
  void set_board(const Board &board, uint32_t score = 0) {
    board_ = board;
    score_ = score;
    won_once_ = highest(board_) >= WIN_VALUE;
    phase_ = can_move(board_) ? Phase::PLAYING : Phase::OVER;
  }

 private:
  Board board_{};
  uint32_t score_{0};
  uint32_t moves_{0};
  Phase phase_{Phase::PLAYING};
  bool won_once_{false};
};

// Number of digits of a tile value (for the font size).
inline int digit_count(uint32_t value) {
  int digits = 1;
  while (value >= 10) {
    value /= 10;
    ++digits;
  }
  return digits;
}

}  // namespace espdesktop::sheets::merge
