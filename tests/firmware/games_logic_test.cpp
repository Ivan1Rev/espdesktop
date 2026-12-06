// Host tests for the game sheets' pure rules
// (components/espdesktop/sheets/merge_logic.h, snake_logic.h,
// tictactoe_logic.h, pairs_logic.h, games_text.h).

#include <cstdint>
#include <iostream>
#include <set>
#include <string>

#include "games_text.h"
#include "merge_logic.h"
#include "pairs_logic.h"
#include "snake_logic.h"
#include "tictactoe_logic.h"

using namespace espdesktop::sheets;

static int failures = 0;
static int checks = 0;

#define CHECK(condition)                                                        \
  do {                                                                          \
    ++checks;                                                                   \
    if (!(condition)) {                                                         \
      std::cerr << __FILE__ << ":" << __LINE__ << ": " #condition "\n";         \
      ++failures;                                                               \
    }                                                                           \
  } while (false)

#define CHECK_TEXT(actual, expected)                                            \
  do {                                                                          \
    ++checks;                                                                   \
    const std::string actual_text = (actual);                                   \
    const std::string expected_text = (expected);                               \
    if (actual_text != expected_text) {                                         \
      std::cerr << __FILE__ << ":" << __LINE__ << ": got \"" << actual_text     \
                << "\", expected \"" << expected_text << "\"\n";                \
      ++failures;                                                               \
    }                                                                           \
  } while (false)

// Small deterministic generator for replayable games.
struct Lcg {
  uint32_t state;
  uint32_t operator()() {
    state = state * 1664525u + 1013904223u;
    return state >> 8;
  }
};

// ---------------------------------------------------------------------------
// Merge
// ---------------------------------------------------------------------------

static merge::Board row_board(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
  merge::Board board{};
  board[0] = a;
  board[1] = b;
  board[2] = c;
  board[3] = d;
  return board;
}

static std::string row_text(const merge::Board &board, int row) {
  std::string out;
  for (int c = 0; c < merge::SIDE; ++c) {
    if (c) out += ' ';
    out += std::to_string(board[row * merge::SIDE + c]);
  }
  return out;
}

static std::string column_text(const merge::Board &board, int column) {
  std::string out;
  for (int r = 0; r < merge::SIDE; ++r) {
    if (r) out += ' ';
    out += std::to_string(board[r * merge::SIDE + column]);
  }
  return out;
}

static merge::Board column_board(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
  merge::Board board{};
  board[0] = a;
  board[4] = b;
  board[8] = c;
  board[12] = d;
  return board;
}

static void test_merge_rows() {
  using merge::Direction;
  struct Case {
    uint32_t in[4];
    const char *left;
    uint32_t left_gain;
    const char *right;
    uint32_t right_gain;
  };
  const Case cases[] = {
      {{2, 2, 2, 2}, "4 4 0 0", 8, "0 0 4 4", 8},
      {{4, 4, 8, 8}, "8 16 0 0", 24, "0 0 8 16", 24},
      {{2, 0, 2, 4}, "4 4 0 0", 4, "0 0 4 4", 4},
      {{2, 2, 4, 0}, "4 4 0 0", 4, "0 0 4 4", 4},
      {{4, 2, 2, 0}, "4 4 0 0", 4, "0 0 4 4", 4},
      {{2, 2, 2, 0}, "4 2 0 0", 4, "0 0 2 4", 4},
      {{8, 0, 0, 8}, "16 0 0 0", 16, "0 0 0 16", 16},
      {{2, 4, 8, 16}, "2 4 8 16", 0, "2 4 8 16", 0},
      {{0, 0, 0, 2}, "2 0 0 0", 0, "0 0 0 2", 0},
  };
  for (const Case &c : cases) {
    merge::Board b = row_board(c.in[0], c.in[1], c.in[2], c.in[3]);
    const auto r = merge::slide(b, Direction::LEFT);
    CHECK_TEXT(row_text(b, 0), c.left);
    CHECK(r.gained == c.left_gain);
    merge::Board b2 = row_board(c.in[0], c.in[1], c.in[2], c.in[3]);
    const auto r2 = merge::slide(b2, Direction::RIGHT);
    CHECK_TEXT(row_text(b2, 0), c.right);
    CHECK(r2.gained == c.right_gain);
    // The same line as a column: up behaves like left, down like right.
    merge::Board b3 = column_board(c.in[0], c.in[1], c.in[2], c.in[3]);
    const auto r3 = merge::slide(b3, Direction::UP);
    CHECK_TEXT(column_text(b3, 0), c.left);
    CHECK(r3.gained == c.left_gain);
    merge::Board b4 = column_board(c.in[0], c.in[1], c.in[2], c.in[3]);
    const auto r4 = merge::slide(b4, Direction::DOWN);
    CHECK_TEXT(column_text(b4, 0), c.right);
    CHECK(r4.gained == c.right_gain);
  }
  // No-change moves.
  merge::Board b = row_board(2, 4, 8, 16);
  CHECK(!merge::slide(b, Direction::LEFT).changed);
  CHECK(!merge::slide(b, Direction::RIGHT).changed);
  CHECK(merge::slide(b, Direction::DOWN).changed);  // the row falls to the bottom
  merge::Board empty{};
  for (auto d : {Direction::UP, Direction::DOWN, Direction::LEFT, Direction::RIGHT})
    CHECK(!merge::slide(empty, d).changed);
  merge::Board left_packed = row_board(2, 0, 0, 0);
  CHECK(!merge::slide(left_packed, Direction::LEFT).changed);
  CHECK(!merge::slide(left_packed, Direction::UP).changed);
  CHECK(merge::slide(left_packed, Direction::RIGHT).changed);
}

static void test_merge_game() {
  merge::Game g;
  g.reset(0, 1, 0, 1);
  int tiles = 0;
  for (uint32_t v : g.board())
    if (v) ++tiles;
  CHECK(tiles == 2);
  CHECK(g.score() == 0);

  // Spawn only on change.
  merge::Board start{};
  start[0] = 2;  // top-left
  g.set_board(start);
  CHECK(!g.move(merge::Direction::LEFT, 0, 1));
  CHECK(!g.move(merge::Direction::UP, 0, 1));
  int count = 0;
  for (uint32_t v : g.board())
    if (v) ++count;
  CHECK(count == 1);
  CHECK(g.move(merge::Direction::RIGHT, 0, 1));
  count = 0;
  for (uint32_t v : g.board())
    if (v) ++count;
  CHECK(count == 2);
  CHECK(g.board()[3] == 2);
  CHECK(g.board()[0] == 2);  // pick 0 = first empty cell, kind 1 = a 2
  CHECK(g.moves() == 1);

  // 2 or 4.
  merge::Board one{};
  CHECK(merge::spawn(one, 5, 10) == 5 && one[5] == 4);
  CHECK(merge::spawn(one, 0, 3) == 0 && one[0] == 2);

  // Score.
  merge::Board scoring{};
  scoring[0] = 4;
  scoring[1] = 4;
  scoring[2] = 8;
  scoring[3] = 8;
  g.set_board(scoring, 100);
  CHECK(g.move(merge::Direction::LEFT, 0, 1));
  CHECK(g.score() == 124);

  // Win.
  merge::Board winning{};
  winning[0] = 1024;
  winning[1] = 1024;
  g.set_board(winning);
  CHECK(g.phase() == merge::Phase::PLAYING);
  CHECK(g.move(merge::Direction::LEFT, 0, 1));
  CHECK(g.phase() == merge::Phase::WON);
  CHECK(!g.move(merge::Direction::RIGHT, 0, 1));  // banner up: no moves
  g.keep_going();
  CHECK(g.phase() == merge::Phase::PLAYING);
  CHECK(g.move(merge::Direction::RIGHT, 0, 1));
  CHECK(g.phase() == merge::Phase::PLAYING);  // wins only once

  // Loss: a full board without equal neighbours, after the last move.
  merge::Board almost{2, 4, 2, 4,  //
                      4, 2, 4, 2,  //
                      2, 4, 2, 4,  //
                      8, 4, 8, 0};
  g.set_board(almost);
  CHECK(g.phase() == merge::Phase::PLAYING);
  // Sliding right moves the bottom row to "_ 8 4 8"; the new tile (kind 0 ->
  // a 4) fills the only empty cell, between a 2 above and an 8 on the right.
  CHECK(g.move(merge::Direction::RIGHT, 0, 0));
  CHECK(g.board()[12] == 4);
  CHECK(g.phase() == merge::Phase::OVER);
  CHECK(!merge::can_move(g.board()));
  merge::Board full_with_pair = almost;
  full_with_pair[15] = 4;  // under a 4
  CHECK(merge::can_move(full_with_pair));
  merge::Board full_without{2, 4, 2, 4, 4, 2, 4, 2, 2, 4, 2, 4, 4, 2, 4, 2};
  CHECK(!merge::can_move(full_without));

  CHECK(merge::digit_count(2) == 1 && merge::digit_count(64) == 2 && merge::digit_count(128) == 3 &&
        merge::digit_count(2048) == 4 && merge::digit_count(131072) == 6);

  // A long random game never breaks the rules: tile sum grows by 2 or 4 per
  // changing move, the score only grows.
  Lcg rng{7};
  merge::Game r;
  r.reset(rng(), rng(), rng(), rng());
  uint32_t last_score = 0;
  for (int i = 0; i < 2000 && r.phase() != merge::Phase::OVER; ++i) {
    if (r.phase() == merge::Phase::WON) r.keep_going();
    uint32_t before = 0;
    for (uint32_t v : r.board()) before += v;
    const bool changed = r.move(static_cast<merge::Direction>(rng() % 4), rng(), rng());
    uint32_t after = 0;
    for (uint32_t v : r.board()) after += v;
    if (changed) {
      CHECK(after == before + 2 || after == before + 4);
    } else {
      CHECK(after == before);
    }
    CHECK(r.score() >= last_score);
    last_score = r.score();
  }
  CHECK(r.phase() == merge::Phase::OVER);
}

// ---------------------------------------------------------------------------
// Snake
// ---------------------------------------------------------------------------

static void test_snake() {
  using snake::Direction;
  snake::Game g;
  g.reset(0);
  CHECK(g.length() == 3);
  CHECK(g.phase() == snake::Phase::READY);
  CHECK(g.head().x == 10 && g.head().y == 10);
  CHECK(g.tail().x == 8 && g.tail().y == 10);
  CHECK(!g.occupied(g.food().x, g.food().y));
  // Waiting: no step.
  CHECK(!g.step(0).moved);
  // Straight back is not a start; the current direction is.
  CHECK(!g.turn(Direction::LEFT));
  CHECK(g.phase() == snake::Phase::READY);
  CHECK(g.turn(Direction::RIGHT));
  CHECK(g.phase() == snake::Phase::RUNNING);

  // Movement: head moves, tail cell cleared.
  g.set_food({0, 0});
  auto r = g.step(0);
  CHECK(r.moved && !r.ate && r.tail_cleared);
  CHECK(r.head.x == 11 && r.head.y == 10);
  CHECK(r.tail.x == 8 && r.tail.y == 10);
  CHECK(!g.occupied(8, 10) && g.occupied(11, 10));
  CHECK(g.length() == 3);

  // Turning rules: same direction and reverse ignored.
  CHECK(!g.turn(Direction::RIGHT));
  CHECK(!g.turn(Direction::LEFT));
  // Two quick turns inside one step: up now, then left on the next step.
  CHECK(g.turn(Direction::UP));
  CHECK(!g.turn(Direction::DOWN));  // reverse of the queued turn
  CHECK(g.turn(Direction::LEFT));
  CHECK(!g.turn(Direction::DOWN));  // queue full (and would be reverse-of-reverse)
  CHECK(g.queued_turns() == 2);
  r = g.step(0);
  CHECK(r.head.x == 11 && r.head.y == 9);
  r = g.step(0);
  CHECK(r.head.x == 10 && r.head.y == 9);
  CHECK(g.direction() == Direction::LEFT);
  CHECK(g.queued_turns() == 0);

  // Growth: food straight ahead.
  g.set_food({9, 9});
  r = g.step(5);
  CHECK(r.moved && r.ate && !r.tail_cleared && r.food_placed);
  CHECK(g.length() == 4);
  CHECK(g.score() == 1);
  CHECK(!g.occupied(r.food.x, r.food.y));

  // Wall: keep going left until it dies.
  g.set_food({19, 19});
  int steps = 0;
  while (g.phase() == snake::Phase::RUNNING && steps < 30) {
    r = g.step(0);
    ++steps;
  }
  CHECK(r.died && !r.moved);
  CHECK(g.phase() == snake::Phase::OVER);
  CHECK(steps == 10);  // head x 9 -> 0 is 9 steps, the 10th hits the wall
  CHECK(!g.turn(Direction::UP));

  // Self collision: a snake of 5 turning into itself.
  snake::Game s;
  s.reset(0);
  s.turn(Direction::RIGHT);
  for (int i = 0; i < 2; ++i) {
    s.set_food({static_cast<int8_t>(11 + i), 10});
    CHECK(s.step(0).ate);
  }
  CHECK(s.length() == 5);  // x 8..12
  s.set_food({0, 0});
  s.turn(Direction::DOWN);
  s.turn(Direction::LEFT);
  CHECK(s.step(0).moved);  // (12,11)
  CHECK(s.step(0).moved);  // (11,11)
  s.turn(Direction::UP);
  r = s.step(0);  // (11,10) is body
  CHECK(r.died);
  CHECK(s.phase() == snake::Phase::OVER);

  // Following the tail is allowed (the tail leaves the cell in that step).
  snake::Game t;
  t.reset(0);
  t.turn(Direction::RIGHT);
  t.set_food({11, 10});
  CHECK(t.step(0).ate);  // length 4: (8,10)..(11,10)
  t.set_food({0, 0});
  t.turn(Direction::DOWN);
  CHECK(t.step(0).moved);  // (11,11)
  t.turn(Direction::LEFT);
  CHECK(t.step(0).moved);  // (10,11); tail now (10,10)
  t.turn(Direction::UP);
  r = t.step(0);  // into (10,10), which the tail leaves now
  CHECK(r.moved && !r.died);

  // Pause / resume.
  t.pause();
  CHECK(t.phase() == snake::Phase::PAUSED);
  CHECK(!t.step(0).moved);
  CHECK(!t.turn(Direction::LEFT));
  t.resume();
  CHECK(t.phase() == snake::Phase::RUNNING);

  // Speed.
  snake::Game v;
  v.reset(0);
  CHECK(v.step_ms() == snake::STEP_MS_START);
  v.turn(Direction::UP);
  int eaten = 0;
  // Walk a column, feeding it food straight ahead.
  for (int i = 0; i < 5; ++i) {
    const auto h = v.head();
    v.set_food({h.x, static_cast<int8_t>(h.y - 1)});
    if (v.step(0).ate) ++eaten;
  }
  CHECK(eaten == 5);
  CHECK(v.step_ms() == snake::STEP_MS_START - snake::STEP_MS_FASTER);
  // Never below the minimum.
  snake::Game w;
  w.reset(0);
  CHECK(w.step_ms() >= snake::STEP_MS_MIN);
}

// ---------------------------------------------------------------------------
// Tic-tac-toe
// ---------------------------------------------------------------------------

using tictactoe::Mark;

static void test_ttt_lines() {
  for (int line = 0; line < 8; ++line) {
    for (Mark m : {Mark::X, Mark::O}) {
      tictactoe::Board b{};
      for (int k = 0; k < 3; ++k) b[tictactoe::LINES[line][k]] = m;
      const auto o = tictactoe::outcome(b);
      CHECK(o.winner == m);
      CHECK(o.line == line);
      CHECK(!o.draw);
    }
  }
  // Draw.
  const tictactoe::Board draw{Mark::X, Mark::O, Mark::X,  //
                              Mark::X, Mark::O, Mark::O,  //
                              Mark::O, Mark::X, Mark::X};
  const auto o = tictactoe::outcome(draw);
  CHECK(o.draw && o.winner == Mark::NONE);
  tictactoe::Board empty{};
  CHECK(!tictactoe::outcome(empty).finished());
}

// Plays every possible sequence of the opponent against the perfect panel;
// returns the number of games the panel lost.
static int losses_against_every_line(tictactoe::Board b, Mark panel, Mark to_move, int &games) {
  const auto o = tictactoe::outcome(b);
  if (o.finished()) {
    ++games;
    return o.winner == tictactoe::other(panel) ? 1 : 0;
  }
  if (to_move == panel) {
    const int cell = tictactoe::panel_move(b, panel, 1, 0, 0);
    if (cell < 0) return 1000;
    b[cell] = panel;
    return losses_against_every_line(b, panel, tictactoe::other(panel), games);
  }
  int lost = 0;
  for (int i = 0; i < 9; ++i) {
    if (b[i] != Mark::NONE) continue;
    tictactoe::Board next = b;
    next[i] = to_move;
    lost += losses_against_every_line(next, panel, panel, games);
  }
  return lost;
}

static void test_ttt_minimax() {
  int games = 0;
  // Panel moves second (O) and first (X).
  CHECK(losses_against_every_line({}, Mark::O, Mark::X, games) == 0);
  CHECK(losses_against_every_line({}, Mark::X, Mark::X, games) == 0);
  CHECK(games > 100);
  // Takes a win, blocks a loss.
  tictactoe::Board b{};
  b[0] = Mark::O;
  b[1] = Mark::O;
  b[3] = Mark::X;
  b[4] = Mark::X;
  CHECK(tictactoe::best_move(b, Mark::O) == 2);
  CHECK(tictactoe::best_move(b, Mark::X) == 5);
  // Mistakes: one in four answers is random (random_a % 4 == 0).
  tictactoe::Board e{};
  e[4] = Mark::X;
  CHECK(tictactoe::panel_move(e, Mark::O, 4, 1) == 1);   // random: second free cell
  const int best = tictactoe::panel_move(e, Mark::O, 1, 0);
  CHECK(best == 0 || best == 2 || best == 6 || best == 8);  // a corner against a centre opening

  // Game flow and tally.
  tictactoe::Game g;
  g.reset(tictactoe::Mode::VS_PANEL);
  CHECK(g.player_mark() == Mark::X);  // the player starts the first game
  CHECK(!g.panel_to_move());
  CHECK(g.play(4));
  CHECK(!g.play(4));
  CHECK(!g.play(0));  // panel's turn
  CHECK(g.panel_to_move());
  CHECK(g.play_panel(1, 0, 0) >= 0);
  // Play it out with the perfect panel against a simple human.
  while (!g.result().finished()) {
    if (g.panel_to_move()) {
      g.play_panel(1, 0, 0);
    } else {
      for (int i = 0; i < 9; ++i)
        if (g.play(i)) break;
    }
  }
  const auto &t = g.tally(tictactoe::Mode::VS_PANEL);
  CHECK(t.first + t.second + t.draws == 1);
  CHECK(t.first == 0);  // the perfect panel never loses
  g.reset(tictactoe::Mode::VS_PANEL);
  CHECK(g.player_mark() == Mark::O);  // the panel starts the second game
  CHECK(g.panel_to_move());

  // Two players.
  tictactoe::Game two;
  two.reset(tictactoe::Mode::TWO_PLAYERS);
  CHECK(two.play(0));  // X
  CHECK(two.play(3));  // O
  CHECK(two.play(1));
  CHECK(two.play(4));
  CHECK(two.play(2));  // X wins the top row
  CHECK(two.result().winner == Mark::X && two.result().line == 0);
  CHECK(!two.play(8));
  CHECK(two.tally(tictactoe::Mode::TWO_PLAYERS).first == 1);
  CHECK(two.tally(tictactoe::Mode::VS_PANEL).first == 0);
}

// ---------------------------------------------------------------------------
// Pairs
// ---------------------------------------------------------------------------

static void test_pairs() {
  for (uint32_t seed = 1; seed < 50; ++seed) {
    Lcg rng{seed};
    const auto deck = pairs::shuffled_deck(rng);
    int seen[pairs::KINDS] = {};
    for (uint8_t v : deck) {
      CHECK(v < pairs::KINDS);
      if (v < pairs::KINDS) ++seen[v];
    }
    for (int k = 0; k < pairs::KINDS; ++k) CHECK(seen[k] == 2);
  }
  // Shuffles differ.
  Lcg a{1}, b{2};
  CHECK(pairs::shuffled_deck(a) != pairs::shuffled_deck(b));

  pairs::Deck deck{};
  for (int i = 0; i < pairs::TILES; ++i) deck[i] = static_cast<uint8_t>(i % pairs::KINDS);  // tile i pairs with i+8
  pairs::Game g;
  g.reset(deck);
  CHECK(g.tap(0, 1000) == pairs::TapResult::OPENED);
  CHECK(g.tap(0, 1000) == pairs::TapResult::IGNORED);  // already open
  CHECK(g.moves() == 0);
  CHECK(g.tap(1, 1100) == pairs::TapResult::MISMATCH);
  CHECK(g.moves() == 1);
  CHECK(g.waiting());
  CHECK(g.tap(2, 1200) == pairs::TapResult::IGNORED);  // during the 900 ms
  CHECK(g.state(2) == pairs::TileState::HIDDEN);
  CHECK(!g.settle(1100 + pairs::MISMATCH_MS - 1));
  CHECK(g.settle_in(1100 + 400) == pairs::MISMATCH_MS - 400);
  CHECK(g.settle(1100 + pairs::MISMATCH_MS));
  CHECK(g.state(0) == pairs::TileState::HIDDEN && g.state(1) == pairs::TileState::HIDDEN);
  CHECK(g.turned(0) == 0 && g.turned(1) == 1);
  CHECK(g.tap(0, 3000) == pairs::TapResult::OPENED);
  CHECK(g.tap(8, 3100) == pairs::TapResult::MATCHED);
  CHECK(g.state(0) == pairs::TileState::MATCHED && g.state(8) == pairs::TileState::MATCHED);
  CHECK(g.moves() == 2);
  CHECK(g.tap(8, 3200) == pairs::TapResult::IGNORED);
  for (int i = 1; i < pairs::KINDS; ++i) {
    CHECK(g.tap(i, 4000) == pairs::TapResult::OPENED);
    CHECK(g.tap(i + 8, 4000) == pairs::TapResult::MATCHED);
  }
  CHECK(g.solved());
  CHECK(g.moves() == 9);
  CHECK(g.tap(1, 5000) == pairs::TapResult::IGNORED);
}

// ---------------------------------------------------------------------------
// Text and swipes
// ---------------------------------------------------------------------------

static void test_text() {
  char out[48];
  games::format_count(out, sizeof(out), 0);
  CHECK_TEXT(out, "0");
  games::format_count(out, sizeof(out), 999);
  CHECK_TEXT(out, "999");
  games::format_count(out, sizeof(out), 3412);
  CHECK_TEXT(out, "3,412");
  games::format_count(out, sizeof(out), 1234567);
  CHECK_TEXT(out, "1,234,567");
  games::stat_line(out, sizeof(out), "Score", 3412, "Best", 9880);
  CHECK_TEXT(out, "Score 3,412 \xC2\xB7 Best 9,880");
  games::stat_line(out, sizeof(out), "Moves", 4, "Best", 0, false);
  CHECK_TEXT(out, "Moves 4 \xC2\xB7 Best \xE2\x80\x93");

  using games::Swipe;
  CHECK(games::classify_swipe(5, 3, 24) == Swipe::NONE);
  CHECK(games::classify_swipe(30, 2, 24) == Swipe::RIGHT);
  CHECK(games::classify_swipe(-30, 5, 24) == Swipe::LEFT);
  CHECK(games::classify_swipe(3, 40, 24) == Swipe::DOWN);
  CHECK(games::classify_swipe(-8, -40, 24) == Swipe::UP);
  CHECK(games::classify_swipe(30, 30, 24) == Swipe::NONE);  // diagonal
  CHECK(games::classify_swipe(40, 20, 24) == Swipe::RIGHT);
}

int main() {
  test_merge_rows();
  test_merge_game();
  test_snake();
  test_ttt_lines();
  test_ttt_minimax();
  test_pairs();
  test_text();
  if (failures) {
    std::cerr << failures << " of " << checks << " checks failed\n";
    return 1;
  }
  std::cout << "games_logic_test: " << checks << " checks passed\n";
  return 0;
}
