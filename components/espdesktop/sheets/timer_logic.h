#pragma once

// Countdown timer and stopwatch behind the timer sheet. No LVGL here, so the
// host tests can drive them (tests/firmware/timer_logic_test.cpp).
//
// Time base: the firmware's monotonic millisecond counter (uint32_t, wraps
// after 49.7 days). Both models only ever look at the difference between two
// readings, so they stay correct across the wrap as long as advance() runs at
// least once every 49 days (the sheet host calls it four times a second).
//
// Countdown:
// - IDLE shows the set duration (whole minutes, 1 minute to 9:59:00).
// - A preset or +/- one minute changes the duration while idle. While running
//   or paused, +/- changes the time that is left instead ("-" does nothing in
//   the last minute, "+" stops at the maximum); presets are refused while it
//   runs, and replace a paused countdown.
// - RUNNING reaches zero -> FINISHED, reported once by advance(); dismiss()
//   returns to IDLE with the same duration.
//
// Stopwatch: start / pause / reset; stops by itself at 99:59:59.

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace espdesktop::sheets::timer {

inline constexpr uint32_t SECOND_MS = 1000;
inline constexpr uint32_t MINUTE_MS = 60 * SECOND_MS;
inline constexpr uint32_t DEFAULT_DURATION_MS = 5 * MINUTE_MS;
inline constexpr uint32_t MIN_DURATION_MS = MINUTE_MS;
inline constexpr uint32_t MAX_DURATION_MS = (9 * 60 + 59) * MINUTE_MS;  // 9:59:00
inline constexpr uint64_t STOPWATCH_MAX_MS = (99ull * 3600 + 59 * 60 + 59) * SECOND_MS;  // 99:59:59

inline constexpr uint32_t PRESET_MINUTES[] = {1, 5, 10, 25};
inline constexpr size_t PRESET_COUNT = sizeof(PRESET_MINUTES) / sizeof(PRESET_MINUTES[0]);

enum class CountdownState : uint8_t { IDLE, RUNNING, PAUSED, FINISHED };

class Countdown {
 public:
  CountdownState state() const { return state_; }
  uint32_t duration_ms() const { return duration_ms_; }
  // Time left as of the last advance().
  uint32_t remaining_ms() const { return remaining_ms_; }

  // Brings the countdown up to `now_ms`. Returns true exactly once: when a
  // running countdown has reached zero (also when pause() or add_minutes()
  // was the call that noticed it).
  bool advance(uint32_t now_ms) {
    step_(now_ms);
    const bool finished = finish_pending_;
    finish_pending_ = false;
    return finished;
  }

  // Start from idle, or continue a paused countdown.
  bool start(uint32_t now_ms) {
    if (state_ != CountdownState::IDLE && state_ != CountdownState::PAUSED) return false;
    if (state_ == CountdownState::IDLE) remaining_ms_ = duration_ms_;
    state_ = CountdownState::RUNNING;
    last_ms_ = now_ms;
    return true;
  }

  // Returns true when the countdown is paused now. A countdown that turns out
  // to have reached zero finishes instead; the next advance() reports it.
  bool pause(uint32_t now_ms) {
    if (state_ != CountdownState::RUNNING) return false;
    step_(now_ms);
    if (state_ != CountdownState::RUNNING) return false;
    state_ = CountdownState::PAUSED;
    return true;
  }

  // Back to idle with the set duration.
  bool reset() {
    if (state_ == CountdownState::IDLE) return false;
    state_ = CountdownState::IDLE;
    remaining_ms_ = duration_ms_;
    finish_pending_ = false;
    return true;
  }

  bool dismiss() { return state_ == CountdownState::FINISHED && reset(); }

  // A preset. Refused while the countdown runs or waits to be dismissed.
  bool set_duration(uint32_t duration_ms) {
    if (state_ == CountdownState::RUNNING || state_ == CountdownState::FINISHED) return false;
    duration_ms_ = clamp_duration_(duration_ms);
    remaining_ms_ = duration_ms_;
    state_ = CountdownState::IDLE;
    return true;
  }

  // "+" (minutes = 1) and "-" (minutes = -1). Returns true when something
  // changed.
  bool add_minutes(int minutes, uint32_t now_ms) {
    if (minutes == 0) return false;
    const uint32_t step = static_cast<uint32_t>(minutes < 0 ? -minutes : minutes) * MINUTE_MS;
    switch (state_) {
      case CountdownState::IDLE: {
        const uint32_t before = duration_ms_;
        if (minutes > 0) duration_ms_ = clamp_duration_(duration_ms_ + step);
        else duration_ms_ = duration_ms_ > step ? clamp_duration_(duration_ms_ - step) : MIN_DURATION_MS;
        remaining_ms_ = duration_ms_;
        return duration_ms_ != before;
      }
      case CountdownState::RUNNING:
        step_(now_ms);
        if (state_ != CountdownState::RUNNING) return true;  // it just finished
        [[fallthrough]];
      case CountdownState::PAUSED: {
        const uint32_t before = remaining_ms_;
        if (minutes > 0) {
          remaining_ms_ = remaining_ms_ + step > MAX_DURATION_MS ? MAX_DURATION_MS : remaining_ms_ + step;
        } else if (remaining_ms_ > step) {
          remaining_ms_ -= step;
        }
        return remaining_ms_ != before;
      }
      case CountdownState::FINISHED:
        break;
    }
    return false;
  }

  bool can_add_minute() const {
    if (state_ == CountdownState::IDLE) return duration_ms_ < MAX_DURATION_MS;
    return state_ != CountdownState::FINISHED && remaining_ms_ < MAX_DURATION_MS;
  }

  bool can_remove_minute() const {
    if (state_ == CountdownState::IDLE) return duration_ms_ > MIN_DURATION_MS;
    return state_ != CountdownState::FINISHED && remaining_ms_ > MINUTE_MS;
  }

  // What the display shows: whole seconds, rounded up, so a fresh five-minute
  // countdown reads 05:00 for its first second and 00:01 for its last.
  uint32_t displayed_seconds() const { return (remaining_ms_ + SECOND_MS - 1) / SECOND_MS; }

  // Milliseconds until displayed_seconds() next changes while running.
  uint32_t ms_until_next_second() const {
    const uint32_t into = remaining_ms_ % SECOND_MS;
    return into == 0 ? SECOND_MS : into;
  }

 private:
  void step_(uint32_t now_ms) {
    const uint32_t delta = now_ms - last_ms_;  // modulo 2^32
    last_ms_ = now_ms;
    if (state_ != CountdownState::RUNNING) return;
    if (delta >= remaining_ms_) {
      remaining_ms_ = 0;
      state_ = CountdownState::FINISHED;
      finish_pending_ = true;
      return;
    }
    remaining_ms_ -= delta;
  }

  static uint32_t clamp_duration_(uint32_t duration_ms) {
    if (duration_ms < MIN_DURATION_MS) return MIN_DURATION_MS;
    if (duration_ms > MAX_DURATION_MS) return MAX_DURATION_MS;
    return duration_ms - duration_ms % MINUTE_MS;
  }

  CountdownState state_{CountdownState::IDLE};
  bool finish_pending_{false};
  uint32_t duration_ms_{DEFAULT_DURATION_MS};
  uint32_t remaining_ms_{DEFAULT_DURATION_MS};
  uint32_t last_ms_{0};
};

class Stopwatch {
 public:
  bool running() const { return running_; }
  // Elapsed time as of the last advance().
  uint64_t elapsed_ms() const { return elapsed_ms_; }

  void advance(uint32_t now_ms) {
    const uint32_t delta = now_ms - last_ms_;  // modulo 2^32
    last_ms_ = now_ms;
    if (!running_) return;
    elapsed_ms_ += delta;
    if (elapsed_ms_ >= STOPWATCH_MAX_MS) {
      elapsed_ms_ = STOPWATCH_MAX_MS;
      running_ = false;
    }
  }

  bool start(uint32_t now_ms) {
    if (running_ || elapsed_ms_ >= STOPWATCH_MAX_MS) return false;
    running_ = true;
    last_ms_ = now_ms;
    return true;
  }

  bool pause(uint32_t now_ms) {
    if (!running_) return false;
    advance(now_ms);
    running_ = false;
    return true;
  }

  bool reset() {
    if (!running_ && elapsed_ms_ == 0) return false;
    running_ = false;
    elapsed_ms_ = 0;
    return true;
  }

  uint32_t displayed_seconds() const { return static_cast<uint32_t>(elapsed_ms_ / SECOND_MS); }

  // Milliseconds until displayed_seconds() next changes while running.
  uint32_t ms_until_next_second() const { return SECOND_MS - static_cast<uint32_t>(elapsed_ms_ % SECOND_MS); }

 private:
  bool running_{false};
  uint64_t elapsed_ms_{0};
  uint32_t last_ms_{0};
};

// "05:00", "59:59", "1:00:00", "99:59:59": minutes always two digits, hours
// only when there are any. Returns the number of characters written.
inline size_t format_clock(uint32_t total_seconds, char *buffer, size_t size) {
  if (buffer == nullptr || size == 0) return 0;
  const unsigned hours = total_seconds / 3600u;
  const unsigned minutes = (total_seconds / 60u) % 60u;
  const unsigned seconds = total_seconds % 60u;
  const int written = hours > 0 ? std::snprintf(buffer, size, "%u:%02u:%02u", hours, minutes, seconds)
                                : std::snprintf(buffer, size, "%02u:%02u", minutes, seconds);
  if (written < 0) {
    buffer[0] = '\0';
    return 0;
  }
  return static_cast<size_t>(written) < size ? static_cast<size_t>(written) : size - 1;
}

// "5 min", "1 h", "1 h 30 min" for a whole number of minutes.
inline size_t format_duration(uint32_t duration_ms, char *buffer, size_t size) {
  if (buffer == nullptr || size == 0) return 0;
  const unsigned total_minutes = duration_ms / MINUTE_MS;
  const unsigned hours = total_minutes / 60u;
  const unsigned minutes = total_minutes % 60u;
  int written;
  if (hours == 0) written = std::snprintf(buffer, size, "%u min", minutes);
  else if (minutes == 0) written = std::snprintf(buffer, size, "%u h", hours);
  else written = std::snprintf(buffer, size, "%u h %u min", hours, minutes);
  if (written < 0) {
    buffer[0] = '\0';
    return 0;
  }
  return static_cast<size_t>(written) < size ? static_cast<size_t>(written) : size - 1;
}

// Index of the preset that equals the duration, or -1.
inline int preset_index(uint32_t duration_ms) {
  for (size_t i = 0; i < PRESET_COUNT; ++i)
    if (PRESET_MINUTES[i] * MINUTE_MS == duration_ms) return static_cast<int>(i);
  return -1;
}

}  // namespace espdesktop::sheets::timer
