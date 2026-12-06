#pragma once

// Rules of the Snake game on a 20 x 20 field. No LVGL here, so the host tests
// can drive it (tests/firmware/games_logic_test.cpp).
//
// - The snake moves one cell per step in its direction. A swipe queues a turn
//   (at most two, so two quick swipes inside one step make two turns on the
//   next two steps); a turn back onto itself or in the direction it already
//   goes is ignored.
// - Eating the food grows the snake by one, adds one point and puts new food
//   on a random free cell. Every fifth food makes the steps 10 ms shorter,
//   never below STEP_MS_MIN.
// - A step into a wall or into the body ends the game. Moving into the cell
//   the tail is leaving at the same time is allowed.
//
// Random numbers come from the caller.

#include <array>
#include <cstddef>
#include <cstdint>

namespace espdesktop::sheets::snake {

inline constexpr int WIDTH = 20;
inline constexpr int HEIGHT = 20;
inline constexpr int CELLS = WIDTH * HEIGHT;
inline constexpr int START_LENGTH = 3;
// Step length at the start. Slow the whole game down here if the panel shows
// the moves badly.
inline constexpr uint32_t STEP_MS_START = 180;
inline constexpr uint32_t STEP_MS_MIN = 90;
inline constexpr uint32_t STEP_MS_FASTER = 10;  // per FOODS_PER_SPEEDUP foods
inline constexpr uint32_t FOODS_PER_SPEEDUP = 5;
inline constexpr size_t MAX_QUEUED_TURNS = 2;

enum class Direction : uint8_t { UP, RIGHT, DOWN, LEFT };

inline Direction opposite(Direction d) {
  switch (d) {
    case Direction::UP: return Direction::DOWN;
    case Direction::DOWN: return Direction::UP;
    case Direction::LEFT: return Direction::RIGHT;
    case Direction::RIGHT:
    default: return Direction::LEFT;
  }
}

struct Cell {
  int8_t x{0};
  int8_t y{0};
  bool operator==(const Cell &o) const { return x == o.x && y == o.y; }
  bool operator!=(const Cell &o) const { return !(*this == o); }
};

inline int cell_index(Cell c) { return c.y * WIDTH + c.x; }

enum class Phase : uint8_t {
  READY,    // new game, waiting for the first swipe
  RUNNING,
  PAUSED,   // the sheet went away; a tap continues
  OVER,
};

struct StepResult {
  bool moved{false};
  bool died{false};
  bool ate{false};
  Cell head{};              // the new head (when moved)
  bool tail_cleared{false};
  Cell tail{};              // the cell the tail left (when tail_cleared)
  Cell food{};              // the new food (when ate and food placed)
  bool food_placed{false};
};

class Game {
 public:
  Game() { reset(0); }

  // A snake of START_LENGTH in the middle heading right, food on a random
  // free cell.
  void reset(uint32_t random) {
    occupied_.fill(0);
    length_ = 0;
    head_ = 0;
    const int8_t y = HEIGHT / 2;
    for (int i = 0; i < START_LENGTH; ++i) push_head({static_cast<int8_t>(WIDTH / 2 - START_LENGTH + 1 + i), y});
    direction_ = Direction::RIGHT;
    queued_ = 0;
    score_ = 0;
    foods_ = 0;
    phase_ = Phase::READY;
    place_food(random);
  }

  // A swipe. In READY it also starts the game (any direction but straight
  // back into the body). Returns true when the turn was taken.
  bool turn(Direction d) {
    if (phase_ == Phase::OVER || phase_ == Phase::PAUSED) return false;
    const Direction last = queued_ > 0 ? queue_[queued_ - 1] : direction_;
    if (d == last || d == opposite(last)) {
      if (phase_ == Phase::READY && d == last) {
        phase_ = Phase::RUNNING;
        return true;
      }
      return false;
    }
    if (queued_ >= MAX_QUEUED_TURNS) return false;
    queue_[queued_++] = d;
    if (phase_ == Phase::READY) phase_ = Phase::RUNNING;
    return true;
  }

  void pause() {
    if (phase_ == Phase::RUNNING) phase_ = Phase::PAUSED;
  }
  void resume() {
    if (phase_ == Phase::PAUSED) phase_ = Phase::RUNNING;
  }

  // One step (only while RUNNING). `random` places new food when eaten.
  StepResult step(uint32_t random) {
    StepResult r;
    if (phase_ != Phase::RUNNING) return r;
    if (queued_ > 0) {
      direction_ = queue_[0];
      for (size_t i = 1; i < queued_; ++i) queue_[i - 1] = queue_[i];
      --queued_;
    }
    const Cell from = head();
    Cell next = from;
    switch (direction_) {
      case Direction::UP: --next.y; break;
      case Direction::DOWN: ++next.y; break;
      case Direction::LEFT: --next.x; break;
      case Direction::RIGHT: ++next.x; break;
    }
    if (next.x < 0 || next.x >= WIDTH || next.y < 0 || next.y >= HEIGHT) {
      phase_ = Phase::OVER;
      r.died = true;
      return r;
    }
    const bool eats = next == food_ && has_food_;
    const Cell old_tail = tail();
    // The tail moves away in this step unless the snake grows.
    const bool hits = occupied_[cell_index(next)] && (eats || next != old_tail);
    if (hits) {
      phase_ = Phase::OVER;
      r.died = true;
      return r;
    }
    if (!eats) {
      pop_tail();
      r.tail_cleared = true;
      r.tail = old_tail;
    }
    push_head(next);
    r.moved = true;
    r.head = next;
    if (eats) {
      r.ate = true;
      ++score_;
      ++foods_;
      has_food_ = false;
      if (place_food(random)) {
        r.food_placed = true;
        r.food = food_;
      }
    }
    return r;
  }

  uint32_t step_ms() const {
    const uint32_t faster = (foods_ / FOODS_PER_SPEEDUP) * STEP_MS_FASTER;
    return faster >= STEP_MS_START - STEP_MS_MIN ? STEP_MS_MIN : STEP_MS_START - faster;
  }

  Phase phase() const { return phase_; }
  uint32_t score() const { return score_; }
  size_t length() const { return length_; }
  Direction direction() const { return direction_; }
  size_t queued_turns() const { return queued_; }
  bool has_food() const { return has_food_; }
  Cell food() const { return food_; }
  Cell head() const { return body_[(head_ + CELLS - 1) % CELLS]; }
  Cell tail() const { return body_[(head_ + CELLS - length_) % CELLS]; }
  // i = 0 is the tail, length() - 1 the head.
  Cell segment(size_t i) const { return body_[(head_ + CELLS - length_ + i) % CELLS]; }
  bool occupied(int x, int y) const {
    return x >= 0 && x < WIDTH && y >= 0 && y < HEIGHT && occupied_[y * WIDTH + x] != 0;
  }

  // For tests: put the food on a cell.
  void set_food(Cell c) {
    food_ = c;
    has_food_ = true;
  }

 private:
  void push_head(Cell c) {
    body_[head_] = c;
    head_ = (head_ + 1) % CELLS;
    ++length_;
    occupied_[cell_index(c)] = 1;
  }
  void pop_tail() {
    occupied_[cell_index(tail())] = 0;
    --length_;
  }
  // False when the snake fills the field.
  bool place_food(uint32_t random) {
    const int free_cells = CELLS - static_cast<int>(length_);
    if (free_cells <= 0) {
      has_food_ = false;
      return false;
    }
    int target = static_cast<int>(random % static_cast<uint32_t>(free_cells));
    for (int i = 0; i < CELLS; ++i) {
      if (occupied_[i]) continue;
      if (target-- == 0) {
        food_ = {static_cast<int8_t>(i % WIDTH), static_cast<int8_t>(i / WIDTH)};
        has_food_ = true;
        return true;
      }
    }
    has_food_ = false;
    return false;
  }

  std::array<Cell, CELLS> body_{};  // ring buffer, head_ = one past the head
  std::array<uint8_t, CELLS> occupied_{};
  size_t head_{0};
  size_t length_{0};
  Direction direction_{Direction::RIGHT};
  std::array<Direction, MAX_QUEUED_TURNS> queue_{};
  size_t queued_{0};
  Cell food_{};
  bool has_food_{false};
  uint32_t score_{0};
  uint32_t foods_{0};
  Phase phase_{Phase::READY};
};

}  // namespace espdesktop::sheets::snake
