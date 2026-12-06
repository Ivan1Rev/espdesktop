#pragma once

// Lyrics for the Spotify sheet (fork feature, V2 phase P5).
//
// The panel asks the Companion for the lyrics of the song it shows
// (action.invoke "spotify.lyrics.<generation>"); the Companion answers with one
// or more now_playing.lyrics frames (at most 64 lines each, `offset` = index of
// the frame's first line). This store keeps the lines of ONE song:
//   - the Companion transport writes it from its HTTP task (apply()),
//   - the lyrics view reads it on the main loop (summary(), line(), line_at()).
// Everything is behind one mutex; the view never holds a pointer into it.
//
// Memory: the line texts and their start times live in PSRAM (at most 400
// lines, 38,800 bytes of text and 2,400 bytes of times), allocated to the exact size the frames need and
// freed when the song changes (request() for another generation) or the view
// closes (clear()).
//
// Also here, without LVGL so the host tests can run them: which line is "now"
// for a position, how long until the next one, and the paging of lyrics that
// have no times.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#if defined(ESP_PLATFORM)
#include <esp_heap_caps.h>
#endif

namespace espdesktop::now_playing::lyrics {

// auth.accepted.features entry: the Companion sends now_playing.lyrics only to a
// panel that lists it (and only after the panel asked for a song's lyrics).
inline constexpr const char *FEATURE = "now_playing_lyrics";

inline constexpr size_t MAX_LINES = 400;
inline constexpr size_t MAX_LINE_BYTES = 96;
// Every line's text plus its terminator: the largest legal song (400 lines of
// 96 bytes) fits, so the Companion never has to cut a song short.
inline constexpr size_t MAX_TEXT_BYTES = MAX_LINES * (MAX_LINE_BYTES + 1);
inline constexpr size_t MAX_FRAME_LINES = 64;
inline constexpr uint32_t MAX_TIME_MS = 86400000;
// "Loading lyrics..." stays at most this long, then the view says "No lyrics".
// Lyrics that arrive later are still shown.
inline constexpr uint32_t LOADING_TIMEOUT_MS = 8000;
inline constexpr size_t LINES_PER_PAGE = 5;  // unsynced lyrics: one screen

enum class State : uint8_t {
  IDLE,         // nothing asked for
  LOADING,      // asked, nothing complete yet
  OK,           // every line is here
  NONE,         // the song has no lyrics (or they could not be stored)
  UNSUPPORTED,  // lyrics exist but in a script the panel cannot draw
};

inline const char *state_name(State state) {
  switch (state) {
    case State::IDLE: return "idle";
    case State::LOADING: return "loading";
    case State::OK: return "ok";
    case State::NONE: return "none";
    case State::UNSUPPORTED: return "unsupported";
  }
  return "idle";
}

// The wire values of now_playing.lyrics "state".
inline bool parse_state(const std::string &text, State &out) {
  if (text == "ok") out = State::OK;
  else if (text == "none") out = State::NONE;
  else if (text == "loading") out = State::LOADING;
  else if (text == "unsupported") out = State::UNSUPPORTED;
  else return false;
  return true;
}

// One decoded now_playing.lyrics frame.
struct Line {
  bool timed{false};
  uint32_t t{0};
  std::string text;
};

struct Frame {
  uint32_t generation{0};
  State state{State::NONE};
  bool synced{false};
  uint32_t total{0};
  uint32_t offset{0};
  std::vector<Line> lines;
};

enum class Applied : uint8_t {
  PARTIAL,    // stored; more frames to come
  COMPLETE,   // the lyrics (or the answer "none" / "unsupported") are complete
  IGNORED,    // not the song asked for, or nothing asked for
  REJECTED,   // out of order or inconsistent: the song's lyrics become "none"
  NO_MEMORY,  // no PSRAM: "none"
};

struct Summary {
  uint32_t generation{0};
  State state{State::IDLE};
  bool synced{false};
  size_t total{0};
  size_t received{0};
  size_t text_bytes{0};
  uint32_t requested_at_ms{0};
  uint32_t revision{0};  // moves whenever anything a view shows changed
};

// The last line whose start time is at or before `position_ms` (times are in
// order; equal times: the last of them). -1 before the first line.
inline int32_t line_at(const uint32_t *times, size_t count, uint32_t position_ms) {
  if (times == nullptr || count == 0) return -1;
  size_t low = 0, high = count;  // first index whose time is after the position
  while (low < high) {
    const size_t middle = low + (high - low) / 2;
    if (times[middle] <= position_ms) low = middle + 1;
    else high = middle;
  }
  return static_cast<int32_t>(low) - 1;
}

// Milliseconds until the line after `index` starts; UINT32_MAX when there is
// none (the last line, or no lines).
inline uint32_t ms_until_next(const uint32_t *times, size_t count, int32_t index, uint32_t position_ms) {
  if (times == nullptr) return UINT32_MAX;
  // Skip lines that share the current start time: they are already "now".
  for (size_t next = static_cast<size_t>(index + 1); next < count; ++next)
    if (times[next] > position_ms) return times[next] - position_ms;
  return UINT32_MAX;
}

// Unsynced lyrics follow the song roughly: the line at the same share of the
// lyrics as the position is of the song sits third on the screen.
inline size_t page_start_for(uint32_t position_ms, uint32_t duration_ms, size_t total,
                             size_t per_page = LINES_PER_PAGE) {
  if (total <= per_page || duration_ms == 0) return 0;
  if (position_ms > duration_ms) position_ms = duration_ms;
  const size_t at = static_cast<size_t>((static_cast<uint64_t>(position_ms) * total) / duration_ms);
  const size_t last_start = total - per_page;
  const size_t start = at > per_page / 2 ? at - per_page / 2 : 0;
  return start > last_start ? last_start : start;
}

// A tap on the upper half (-1) or the lower half (+1) moves one screen.
inline size_t page_step(size_t start, int direction, size_t total, size_t per_page = LINES_PER_PAGE) {
  if (total <= per_page) return 0;
  const size_t last_start = total - per_page;
  if (direction < 0) return start > per_page ? start - per_page : 0;
  const size_t next = start + per_page;
  return next > last_start ? last_start : next;
}

// Copies at most MAX_LINE_BYTES of `text` without cutting a UTF-8 sequence and
// turns control characters into spaces (a newline would break the layout).
inline std::string clean_line(const std::string &text) {
  std::string out;
  out.reserve(text.size() < MAX_LINE_BYTES ? text.size() : MAX_LINE_BYTES);
  size_t i = 0;
  while (i < text.size()) {
    const auto lead = static_cast<unsigned char>(text[i]);
    size_t length = 1;
    if (lead >= 0xF0) length = 4;
    else if (lead >= 0xE0) length = 3;
    else if (lead >= 0xC0) length = 2;
    if (i + length > text.size() || out.size() + length > MAX_LINE_BYTES) break;
    if (length == 1) out.push_back(lead < 0x20 || lead == 0x7F ? ' ' : static_cast<char>(lead));
    else out.append(text, i, length);
    i += length;
  }
  return out;
}

class Store {
 public:
  Store() = default;
  Store(const Store &) = delete;
  Store &operator=(const Store &) = delete;
  ~Store() { release_locked_(); }

  // Main loop: from now on only lyrics for `generation` are kept; whatever was
  // stored before is freed.
  void request(uint32_t generation, uint32_t now_ms) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      release_locked_();
      generation_ = generation;
      state_ = generation != 0 ? State::LOADING : State::IDLE;
      requested_at_ms_ = now_ms;
      bump_locked_();
    }
    dirty_.store(true);
  }

  // Main loop: the view closed. Frees everything and wants nothing.
  void clear() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (state_ == State::IDLE && generation_ == 0 && block_ == nullptr && text_ == nullptr) return;
      release_locked_();
      generation_ = 0;
      state_ = State::IDLE;
      bump_locked_();
    }
    dirty_.store(true);
  }

  // Companion task: one decoded frame.
  Applied apply(const Frame &frame) {
    Applied result;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      result = apply_locked_(frame);
    }
    if (result != Applied::IGNORED) dirty_.store(true);
    return result;
  }

  Summary summary() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Summary out;
    out.generation = generation_;
    out.state = state_;
    out.synced = synced_;
    out.total = state_ == State::OK ? total_ : 0;
    out.received = received_;
    out.text_bytes = text_used_;
    out.requested_at_ms = requested_at_ms_;
    out.revision = revision_;
    return out;
  }

  // Copies line `index` of complete lyrics. False when there is no such line.
  bool line(size_t index, std::string &text, uint32_t *t = nullptr) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ != State::OK || index >= total_ || block_ == nullptr || text_ == nullptr) return false;
    text.assign(text_ + offsets_()[index]);
    if (t) *t = times_()[index];
    return true;
  }

  int32_t line_at(uint32_t position_ms) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ != State::OK || !synced_ || block_ == nullptr) return -1;
    return lyrics::line_at(times_(), total_, position_ms);
  }

  uint32_t ms_until_next(int32_t index, uint32_t position_ms) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ != State::OK || !synced_ || block_ == nullptr) return UINT32_MAX;
    return lyrics::ms_until_next(times_(), total_, index, position_ms);
  }

  bool consume_dirty() { return dirty_.exchange(false); }

  // Bytes of PSRAM held right now (debug state).
  size_t held_bytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return (block_ ? block_bytes_ : 0) + (text_ ? text_used_ : 0);
  }

 private:
  static void *allocate_(size_t bytes) {
#if defined(ESP_PLATFORM)
    return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return std::malloc(bytes);
#endif
  }
  static void *reallocate_(void *pointer, size_t bytes) {
#if defined(ESP_PLATFORM)
    return heap_caps_realloc(pointer, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return std::realloc(pointer, bytes);
#endif
  }
  static void free_(void *pointer) {
#if defined(ESP_PLATFORM)
    heap_caps_free(pointer);
#else
    std::free(pointer);
#endif
  }

  // block_: total_ start times (uint32_t) followed by total_ text offsets (uint16_t).
  uint32_t *times_() const { return static_cast<uint32_t *>(block_); }
  uint16_t *offsets_() const {
    return reinterpret_cast<uint16_t *>(static_cast<uint8_t *>(block_) + total_ * sizeof(uint32_t));
  }

  void release_locked_() {
    if (block_) free_(block_);
    if (text_) free_(text_);
    block_ = nullptr;
    text_ = nullptr;
    block_bytes_ = 0;
    text_used_ = 0;
    total_ = 0;
    received_ = 0;
    synced_ = false;
  }

  void bump_locked_() {
    ++revision_;
    if (revision_ == 0) revision_ = 1;
  }

  Applied give_up_locked_(Applied why) {
    release_locked_();
    state_ = State::NONE;
    bump_locked_();
    return why;
  }

  Applied apply_locked_(const Frame &frame) {
    if (generation_ == 0 || frame.generation != generation_ || state_ == State::IDLE) return Applied::IGNORED;
    if (frame.state != State::OK || (frame.offset == 0 && frame.total == 0)) {
      // An answer without lines. "loading" only says the computer is still
      // looking: keep waiting.
      if (frame.state == State::LOADING) return Applied::PARTIAL;
      release_locked_();
      state_ = frame.state == State::UNSUPPORTED ? State::UNSUPPORTED : State::NONE;
      bump_locked_();
      return Applied::COMPLETE;
    }
    if (frame.total > MAX_LINES || frame.lines.size() > MAX_FRAME_LINES ||
        static_cast<size_t>(frame.offset) + frame.lines.size() > frame.total)
      return give_up_locked_(Applied::REJECTED);
    if (frame.offset == 0) {
      // The first frame (again): start over.
      release_locked_();
      block_bytes_ = static_cast<size_t>(frame.total) * (sizeof(uint32_t) + sizeof(uint16_t));
      block_ = allocate_(block_bytes_);
      if (!block_) return give_up_locked_(Applied::NO_MEMORY);
      total_ = frame.total;
      synced_ = frame.synced;
      received_ = 0;
      state_ = State::LOADING;
    } else if (state_ != State::LOADING || block_ == nullptr || frame.total != total_ || frame.synced != synced_ ||
               frame.offset != received_) {
      return give_up_locked_(Applied::REJECTED);
    }
    std::vector<std::string> texts;
    texts.reserve(frame.lines.size());
    size_t needed = 0;
    for (const Line &line : frame.lines) {
      texts.push_back(clean_line(line.text));
      needed += texts.back().size() + 1;
    }
    if (text_used_ + needed > MAX_TEXT_BYTES) return give_up_locked_(Applied::REJECTED);
    if (needed > 0) {
      void *grown = reallocate_(text_, text_used_ + needed);
      if (!grown) return give_up_locked_(Applied::NO_MEMORY);
      text_ = static_cast<char *>(grown);
    }
    uint32_t *times = times_();
    uint16_t *offsets = offsets_();
    for (size_t i = 0; i < texts.size(); ++i) {
      const size_t index = received_ + i;
      // Start times never go backwards (the search needs them in order); a
      // line without one starts with the line before it.
      const uint32_t previous = index > 0 ? times[index - 1] : 0;
      uint32_t t = previous;
      if (synced_ && frame.lines[i].timed) t = frame.lines[i].t > MAX_TIME_MS ? MAX_TIME_MS : frame.lines[i].t;
      times[index] = synced_ ? (t < previous ? previous : t) : 0;
      offsets[index] = static_cast<uint16_t>(text_used_);
      std::memcpy(text_ + text_used_, texts[i].c_str(), texts[i].size() + 1);
      text_used_ += texts[i].size() + 1;
    }
    received_ += texts.size();
    if (received_ < total_) return Applied::PARTIAL;
    state_ = State::OK;
    bump_locked_();
    return Applied::COMPLETE;
  }

  mutable std::mutex mutex_;
  uint32_t generation_{0};
  State state_{State::IDLE};
  bool synced_{false};
  size_t total_{0};
  size_t received_{0};
  void *block_{nullptr};
  size_t block_bytes_{0};
  char *text_{nullptr};
  size_t text_used_{0};
  uint32_t requested_at_ms_{0};
  uint32_t revision_{0};
  std::atomic<bool> dirty_{false};
};

inline Store &store() {
  static Store instance;
  return instance;
}

}  // namespace espdesktop::now_playing::lyrics
