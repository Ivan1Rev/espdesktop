// Host tests for the timer sheet's pure logic
// (components/espdesktop/sheets/timer_logic.h): the countdown, the stopwatch,
// the 49-day wrap of the millisecond counter and the text helpers.

#include <cstdint>
#include <iostream>
#include <string>

#include "timer_logic.h"

using namespace espdesktop::sheets::timer;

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

static std::string clock_text(uint32_t seconds) {
  char buffer[16];
  format_clock(seconds, buffer, sizeof(buffer));
  return buffer;
}

static std::string duration_text(uint32_t duration_ms) {
  char buffer[24];
  format_duration(duration_ms, buffer, sizeof(buffer));
  return buffer;
}

static void test_countdown_basics() {
  Countdown countdown;
  CHECK(countdown.state() == CountdownState::IDLE);
  CHECK(countdown.duration_ms() == 5 * MINUTE_MS);
  CHECK(countdown.displayed_seconds() == 300);
  CHECK(!countdown.advance(1000));  // idle: time passing changes nothing
  CHECK(countdown.remaining_ms() == 5 * MINUTE_MS);

  CHECK(countdown.set_duration(MINUTE_MS));
  CHECK(countdown.duration_ms() == MINUTE_MS);
  CHECK(countdown.start(10000));
  CHECK(!countdown.start(10000));  // already running
  CHECK(countdown.state() == CountdownState::RUNNING);
  CHECK(countdown.displayed_seconds() == 60);
  CHECK(!countdown.advance(10001));
  CHECK(countdown.displayed_seconds() == 60);  // rounded up: still 01:00
  CHECK(countdown.ms_until_next_second() == 999);
  CHECK(!countdown.advance(11000));
  CHECK(countdown.displayed_seconds() == 59);
  CHECK(countdown.ms_until_next_second() == 1000);
  CHECK(!countdown.advance(69999));
  CHECK(countdown.displayed_seconds() == 1);
  CHECK(countdown.remaining_ms() == 1);
  // Reaching zero is reported exactly once.
  CHECK(countdown.advance(70000));
  CHECK(countdown.state() == CountdownState::FINISHED);
  CHECK(countdown.displayed_seconds() == 0);
  CHECK(!countdown.advance(70001));
  CHECK(!countdown.advance(999999));
  CHECK(!countdown.start(999999));  // must be dismissed first
  CHECK(!countdown.set_duration(10 * MINUTE_MS));
  CHECK(countdown.dismiss());
  CHECK(!countdown.dismiss());
  CHECK(countdown.state() == CountdownState::IDLE);
  CHECK(countdown.remaining_ms() == MINUTE_MS);  // same duration, ready again
}

static void test_countdown_late_poll() {
  // The loop was busy: the first poll comes long after zero.
  Countdown countdown;
  countdown.set_duration(MINUTE_MS);
  countdown.start(0);
  CHECK(countdown.advance(5 * MINUTE_MS));
  CHECK(countdown.state() == CountdownState::FINISHED);
  CHECK(countdown.remaining_ms() == 0);
}

static void test_countdown_pause_and_reset() {
  Countdown countdown;
  countdown.set_duration(10 * MINUTE_MS);
  countdown.start(0);
  CHECK(!countdown.advance(30000));
  CHECK(countdown.pause(60000));
  CHECK(!countdown.pause(60000));
  CHECK(countdown.state() == CountdownState::PAUSED);
  CHECK(countdown.remaining_ms() == 9 * MINUTE_MS);
  // Time does not pass while paused.
  CHECK(!countdown.advance(60000 + 3600000));
  CHECK(countdown.remaining_ms() == 9 * MINUTE_MS);
  CHECK(countdown.start(60000 + 3600000));  // resume
  CHECK(!countdown.advance(60000 + 3600000 + 1500));
  CHECK(countdown.remaining_ms() == 9 * MINUTE_MS - 1500);
  CHECK(countdown.displayed_seconds() == 539);
  CHECK(countdown.reset());
  CHECK(!countdown.reset());
  CHECK(countdown.state() == CountdownState::IDLE);
  CHECK(countdown.remaining_ms() == 10 * MINUTE_MS);

  // A pause that comes after zero finishes the countdown instead, and the
  // finish is still reported once.
  countdown.set_duration(MINUTE_MS);
  countdown.start(0);
  CHECK(!countdown.pause(MINUTE_MS + 5));
  CHECK(countdown.state() == CountdownState::FINISHED);
  CHECK(countdown.advance(MINUTE_MS + 6));
  CHECK(!countdown.advance(MINUTE_MS + 7));

  // A preset replaces a paused countdown.
  Countdown paused;
  paused.start(0);
  paused.pause(1000);
  CHECK(paused.set_duration(25 * MINUTE_MS));
  CHECK(paused.state() == CountdownState::IDLE);
  CHECK(paused.remaining_ms() == 25 * MINUTE_MS);
  // But not a running one.
  paused.start(2000);
  CHECK(!paused.set_duration(MINUTE_MS));
  CHECK(paused.duration_ms() == 25 * MINUTE_MS);
}

static void test_countdown_adjust() {
  Countdown countdown;  // 5 minutes
  CHECK(countdown.add_minutes(1, 0));
  CHECK(countdown.duration_ms() == 6 * MINUTE_MS);
  CHECK(countdown.remaining_ms() == 6 * MINUTE_MS);
  CHECK(countdown.add_minutes(-1, 0));
  CHECK(countdown.add_minutes(-1, 0));
  CHECK(countdown.duration_ms() == 4 * MINUTE_MS);
  CHECK(!countdown.add_minutes(0, 0));
  // Limits while idle: one minute to 9:59:00.
  countdown.set_duration(MINUTE_MS);
  CHECK(!countdown.can_remove_minute());
  CHECK(!countdown.add_minutes(-1, 0));
  CHECK(countdown.duration_ms() == MINUTE_MS);
  countdown.set_duration(MAX_DURATION_MS);
  CHECK(countdown.duration_ms() == MAX_DURATION_MS);
  CHECK(!countdown.can_add_minute());
  CHECK(!countdown.add_minutes(1, 0));
  countdown.set_duration(0);
  CHECK(countdown.duration_ms() == MIN_DURATION_MS);
  countdown.set_duration(UINT32_MAX);
  CHECK(countdown.duration_ms() == MAX_DURATION_MS);
  countdown.set_duration(5 * MINUTE_MS + 12345);
  CHECK(countdown.duration_ms() == 5 * MINUTE_MS);  // whole minutes only

  // While running, +/- changes the time left and keeps the duration.
  countdown.set_duration(5 * MINUTE_MS);
  countdown.start(0);
  CHECK(countdown.add_minutes(1, 30000));
  CHECK(countdown.remaining_ms() == 5 * MINUTE_MS + 30000);
  CHECK(countdown.duration_ms() == 5 * MINUTE_MS);
  CHECK(countdown.add_minutes(-1, 30000));
  CHECK(countdown.add_minutes(-1, 30000));
  CHECK(countdown.remaining_ms() == 3 * MINUTE_MS + 30000);
  CHECK(countdown.state() == CountdownState::RUNNING);
  // "-" never ends the countdown: it does nothing in the last minute.
  CHECK(!countdown.advance(30000 + 3 * MINUTE_MS));
  CHECK(countdown.remaining_ms() == 30000);
  CHECK(!countdown.can_remove_minute());
  CHECK(!countdown.add_minutes(-1, 30000 + 3 * MINUTE_MS));
  CHECK(countdown.remaining_ms() == 30000);
  // "+" stops at the maximum.
  countdown.reset();
  countdown.set_duration(MAX_DURATION_MS);
  countdown.start(0);
  CHECK(!countdown.advance(20000));
  CHECK(countdown.add_minutes(1, 20000));
  CHECK(countdown.remaining_ms() == MAX_DURATION_MS);
  CHECK(!countdown.add_minutes(1, 20000));
  // Reset returns to the set duration, not the adjusted time.
  countdown.reset();
  countdown.set_duration(5 * MINUTE_MS);
  countdown.start(0);
  countdown.add_minutes(1, 1000);
  countdown.pause(2000);
  CHECK(countdown.add_minutes(1, 2000));  // also while paused
  CHECK(countdown.remaining_ms() == 7 * MINUTE_MS - 2000);
  countdown.reset();
  CHECK(countdown.remaining_ms() == 5 * MINUTE_MS);
  // An adjustment that comes after zero finishes the countdown.
  countdown.set_duration(MINUTE_MS);
  countdown.start(0);
  CHECK(countdown.add_minutes(1, MINUTE_MS));
  CHECK(countdown.state() == CountdownState::FINISHED);
  CHECK(countdown.advance(MINUTE_MS));
  CHECK(!countdown.add_minutes(1, MINUTE_MS));  // nothing to adjust until dismissed
  CHECK(!countdown.can_add_minute() && !countdown.can_remove_minute());
}

static void test_countdown_wrap() {
  // Started 30 s before the counter wraps, polled on both sides of it.
  const uint32_t start = UINT32_MAX - 30000 + 1;  // 30 000 ms before zero
  Countdown countdown;
  countdown.set_duration(MINUTE_MS);
  countdown.start(start);
  CHECK(!countdown.advance(UINT32_MAX));
  CHECK(countdown.remaining_ms() == 30001);
  CHECK(!countdown.advance(0));  // wrapped
  CHECK(countdown.remaining_ms() == 30000);
  CHECK(!countdown.advance(29999));
  CHECK(countdown.remaining_ms() == 1);
  CHECK(countdown.advance(30000));
  CHECK(countdown.state() == CountdownState::FINISHED);

  // The longest countdown, started just before the wrap, in 250 ms polls.
  Countdown longest;
  longest.set_duration(MAX_DURATION_MS);
  uint32_t now = UINT32_MAX - 1000;
  longest.start(now);
  uint64_t elapsed = 0;
  bool finished = false;
  while (!finished && elapsed < MAX_DURATION_MS + 10000ull) {
    now += 250;
    elapsed += 250;
    finished = longest.advance(now);
  }
  CHECK(finished);
  CHECK(elapsed == MAX_DURATION_MS);

  // Paused across the wrap: nothing is lost or gained.
  Countdown paused;
  paused.set_duration(MINUTE_MS);
  paused.start(UINT32_MAX - 5000);
  paused.pause(UINT32_MAX - 4000);
  CHECK(paused.remaining_ms() == 59000);
  CHECK(!paused.advance(123456));
  paused.start(200000);
  CHECK(!paused.advance(258999));
  CHECK(paused.advance(259000));
}

static void test_stopwatch() {
  Stopwatch stopwatch;
  CHECK(!stopwatch.running());
  CHECK(stopwatch.elapsed_ms() == 0);
  CHECK(!stopwatch.reset());  // nothing to reset
  CHECK(!stopwatch.pause(100));
  stopwatch.advance(5000);  // stopped: time passing changes nothing
  CHECK(stopwatch.elapsed_ms() == 0);
  CHECK(stopwatch.start(5000));
  CHECK(!stopwatch.start(5000));
  stopwatch.advance(5999);
  CHECK(stopwatch.displayed_seconds() == 0);
  CHECK(stopwatch.ms_until_next_second() == 1);
  stopwatch.advance(6000);
  CHECK(stopwatch.displayed_seconds() == 1);
  CHECK(stopwatch.ms_until_next_second() == 1000);
  CHECK(stopwatch.pause(8500));
  CHECK(stopwatch.elapsed_ms() == 3500);
  stopwatch.advance(100000);
  CHECK(stopwatch.elapsed_ms() == 3500);
  CHECK(stopwatch.start(100000));  // resume
  stopwatch.advance(101500);
  CHECK(stopwatch.elapsed_ms() == 5000);
  CHECK(stopwatch.reset());
  CHECK(!stopwatch.running() && stopwatch.elapsed_ms() == 0);

  // Across the wrap of the millisecond counter.
  Stopwatch wrapping;
  wrapping.start(UINT32_MAX - 999);
  wrapping.advance(UINT32_MAX);
  CHECK(wrapping.elapsed_ms() == 999);
  wrapping.advance(0);
  CHECK(wrapping.elapsed_ms() == 1000);
  wrapping.advance(4000);
  CHECK(wrapping.elapsed_ms() == 5000);

  // Longer than one wrap (49.7 days) when polled regularly: more than a
  // uint32_t of milliseconds would hold, so the total is kept in 64 bits. It
  // stops by itself at 99:59:59.
  Stopwatch longest;
  uint32_t now = 4000000000u;
  longest.start(now);
  uint64_t total = 0;
  while (longest.running()) {
    now += 3600000;  // hourly polls
    total += 3600000;
    longest.advance(now);
    if (total > STOPWATCH_MAX_MS + 7200000ull) break;
  }
  CHECK(!longest.running());
  CHECK(longest.elapsed_ms() == STOPWATCH_MAX_MS);
  CHECK(longest.displayed_seconds() == 99 * 3600 + 59 * 60 + 59);
  CHECK(!longest.start(now));  // full: reset first
  CHECK(longest.reset());
  CHECK(longest.start(now));
}

static void test_text() {
  CHECK(clock_text(0) == "00:00");
  CHECK(clock_text(1) == "00:01");
  CHECK(clock_text(59) == "00:59");
  CHECK(clock_text(60) == "01:00");
  CHECK(clock_text(300) == "05:00");
  CHECK(clock_text(1500) == "25:00");
  CHECK(clock_text(3599) == "59:59");
  CHECK(clock_text(3600) == "1:00:00");
  CHECK(clock_text(MAX_DURATION_MS / 1000) == "9:59:00");
  CHECK(clock_text(99 * 3600 + 59 * 60 + 59) == "99:59:59");
  // Never more than fits the buffer.
  char small[4];
  CHECK(format_clock(3600, small, sizeof(small)) == 3);
  CHECK(std::string(small) == "1:0");
  CHECK(format_clock(1, nullptr, 8) == 0);

  CHECK(duration_text(MINUTE_MS) == "1 min");
  CHECK(duration_text(25 * MINUTE_MS) == "25 min");
  CHECK(duration_text(60 * MINUTE_MS) == "1 h");
  CHECK(duration_text(90 * MINUTE_MS) == "1 h 30 min");
  CHECK(duration_text(MAX_DURATION_MS) == "9 h 59 min");

  CHECK(preset_index(MINUTE_MS) == 0);
  CHECK(preset_index(5 * MINUTE_MS) == 1);
  CHECK(preset_index(10 * MINUTE_MS) == 2);
  CHECK(preset_index(25 * MINUTE_MS) == 3);
  CHECK(preset_index(7 * MINUTE_MS) == -1);
  CHECK(preset_index(DEFAULT_DURATION_MS) == 1);
}

int main() {
  test_countdown_basics();
  test_countdown_late_poll();
  test_countdown_pause_and_reset();
  test_countdown_adjust();
  test_countdown_wrap();
  test_stopwatch();
  test_text();
  if (failures != 0) {
    std::cerr << failures << " of " << checks << " timer checks failed\n";
    return 1;
  }
  std::cout << checks << " timer checks passed\n";
  return 0;
}
