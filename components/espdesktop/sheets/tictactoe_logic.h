#pragma once

// Rules of tic-tac-toe and the panel's player. No LVGL here, so the host
// tests can drive it (tests/firmware/games_logic_test.cpp).
//
// - X and O take turns on a 3 x 3 board; three in a row (8 lines) wins, a full
//   board without a line is a draw.
// - The panel plays a perfect game (minimax with alpha-beta: it never loses),
//   except that in about one move in four (when the caller's random number
//   says so) it plays a random free cell, so it can be beaten.
// - Who starts alternates from game to game; X always moves first.

#include <array>
#include <cstddef>
#include <cstdint>

namespace espdesktop::sheets::tictactoe {

enum class Mark : uint8_t { NONE, X, O };

using Board = std::array<Mark, 9>;  // index = row * 3 + column

inline constexpr int LINES[8][3] = {
    {0, 1, 2}, {3, 4, 5}, {6, 7, 8},  // rows
    {0, 3, 6}, {1, 4, 7}, {2, 5, 8},  // columns
    {0, 4, 8}, {2, 4, 6},             // diagonals
};

inline Mark other(Mark m) { return m == Mark::X ? Mark::O : Mark::X; }

struct Outcome {
  Mark winner{Mark::NONE};
  int line{-1};       // index into LINES when there is a winner
  bool draw{false};
  bool finished() const { return winner != Mark::NONE || draw; }
};

inline Outcome outcome(const Board &b) {
  Outcome o;
  for (int i = 0; i < 8; ++i) {
    const Mark m = b[LINES[i][0]];
    if (m != Mark::NONE && b[LINES[i][1]] == m && b[LINES[i][2]] == m) {
      o.winner = m;
      o.line = i;
      return o;
    }
  }
  bool full = true;
  for (Mark m : b)
    if (m == Mark::NONE) full = false;
  o.draw = full;
  return o;
}

inline int free_cells(const Board &b) {
  int n = 0;
  for (Mark m : b)
    if (m == Mark::NONE) ++n;
  return n;
}

// Score of the position for `me` with `to_move` to play: +10 - depth for a
// win, -10 + depth for a loss, 0 for a draw.
inline int minimax(Board &b, Mark me, Mark to_move, int depth, int alpha, int beta) {
  const Outcome o = outcome(b);
  if (o.winner == me) return 10 - depth;
  if (o.winner != Mark::NONE) return depth - 10;
  if (o.draw) return 0;
  const bool maximising = to_move == me;
  int best = maximising ? -100 : 100;
  for (int i = 0; i < 9; ++i) {
    if (b[i] != Mark::NONE) continue;
    b[i] = to_move;
    const int score = minimax(b, me, other(to_move), depth + 1, alpha, beta);
    b[i] = Mark::NONE;
    if (maximising) {
      if (score > best) best = score;
      if (best > alpha) alpha = best;
    } else {
      if (score < best) best = score;
      if (best < beta) beta = best;
    }
    if (alpha >= beta) break;
  }
  return best;
}

// The best cell for `me` (the first of equal ones, after `tie_break` rotates
// the starting cell so the panel does not always open the same way). -1 when
// the game is over.
inline int best_move(const Board &board, Mark me, uint32_t tie_break = 0) {
  if (outcome(board).finished()) return -1;
  Board b = board;
  int best_cell = -1;
  int best_score = -1000;
  const int start = static_cast<int>(tie_break % 9);
  for (int k = 0; k < 9; ++k) {
    const int i = (start + k) % 9;
    if (b[i] != Mark::NONE) continue;
    b[i] = me;
    const int score = minimax(b, me, other(me), 1, -1000, 1000);
    b[i] = Mark::NONE;
    if (score > best_score) {
      best_score = score;
      best_cell = i;
    }
  }
  return best_cell;
}

// A free cell chosen by `random`; -1 on a full board.
inline int random_move(const Board &b, uint32_t random) {
  const int n = free_cells(b);
  if (n == 0) return -1;
  int target = static_cast<int>(random % static_cast<uint32_t>(n));
  for (int i = 0; i < 9; ++i) {
    if (b[i] != Mark::NONE) continue;
    if (target-- == 0) return i;
  }
  return -1;
}

// One in MISTAKE_ONE_IN moves (random % MISTAKE_ONE_IN == 0) is a random cell.
inline constexpr uint32_t MISTAKE_ONE_IN = 4;

// The panel's move. `mistake_one_in` 0 = never a mistake (the tests).
inline int panel_move(const Board &b, Mark me, uint32_t random_a, uint32_t random_b,
                      uint32_t mistake_one_in = MISTAKE_ONE_IN) {
  if (outcome(b).finished()) return -1;
  if (mistake_one_in != 0 && random_a % mistake_one_in == 0) return random_move(b, random_b);
  return best_move(b, me, random_b);
}

enum class Mode : uint8_t { VS_PANEL, TWO_PLAYERS };

// Running score, kept until reboot. Against the panel, whoever starts plays X
// (X always moves first) and the starter alternates from game to game.
struct Tally {
  uint16_t first{0};   // you (vs panel) / X (two players)
  uint16_t second{0};  // the panel / O
  uint16_t draws{0};
};

class Game {
 public:
  // A new game. The starter alternates with every call.
  void reset(Mode mode) {
    mode_ = mode;
    board_.fill(Mark::NONE);
    x_starts_ = !x_starts_;
    // X always moves first on the board; against the panel, "who starts"
    // decides which side is X.
    player_mark_ = x_starts_ ? Mark::X : Mark::O;
    to_move_ = Mark::X;
    counted_ = false;
  }

  // The human's tap (vs panel: only on their turn). Returns true when placed.
  bool play(int cell) {
    if (cell < 0 || cell > 8 || board_[cell] != Mark::NONE || outcome(board_).finished()) return false;
    if (mode_ == Mode::VS_PANEL && to_move_ != player_mark_) return false;
    place(cell);
    return true;
  }

  // True when the panel has to move now.
  bool panel_to_move() const {
    return mode_ == Mode::VS_PANEL && to_move_ != player_mark_ && !outcome(board_).finished();
  }

  // Places the panel's move. Returns the cell or -1.
  int play_panel(uint32_t random_a, uint32_t random_b, uint32_t mistake_one_in = MISTAKE_ONE_IN) {
    if (!panel_to_move()) return -1;
    const int cell = panel_move(board_, to_move_, random_a, random_b, mistake_one_in);
    if (cell >= 0) place(cell);
    return cell;
  }

  Outcome result() const { return outcome(board_); }
  const Board &board() const { return board_; }
  Mark to_move() const { return to_move_; }
  Mark player_mark() const { return player_mark_; }
  Mode mode() const { return mode_; }
  const Tally &tally(Mode mode) const { return mode == Mode::VS_PANEL ? vs_panel_ : two_players_; }

 private:
  void place(int cell) {
    board_[cell] = to_move_;
    to_move_ = other(to_move_);
    const Outcome o = outcome(board_);
    if (!o.finished() || counted_) return;
    counted_ = true;
    Tally &t = mode_ == Mode::VS_PANEL ? vs_panel_ : two_players_;
    if (o.draw) {
      ++t.draws;
    } else if (mode_ == Mode::VS_PANEL) {
      if (o.winner == player_mark_) ++t.first; else ++t.second;
    } else {
      if (o.winner == Mark::X) ++t.first; else ++t.second;
    }
  }

  Board board_{};
  Mode mode_{Mode::VS_PANEL};
  Mark to_move_{Mark::X};
  Mark player_mark_{Mark::X};
  bool x_starts_{false};  // flipped by the first reset(): the player starts game 1
  bool counted_{false};
  Tally vs_panel_{};
  Tally two_players_{};
};

}  // namespace espdesktop::sheets::tictactoe
