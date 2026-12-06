#pragma once

// Pure logic for the debug remote (fork feature, see debug_remote.h): request
// parsing, the virtual-pointer gesture state machine, the mapping between what
// the user sees and the panel's native pixels, and the state JSON. Standard
// library only, so tests/firmware/debug_remote_test.cpp runs it on the host.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace espdesktop::debug_remote {

// ---------------------------------------------------------------------------
// Geometry: ESPHome's LVGL component rotates in software while flushing, so
// the frame buffer and the touch controller use the panel's native pixels.
// ---------------------------------------------------------------------------

struct Point {
  int x{0};
  int y{0};
};

inline int normalize_rotation(int degrees) {
  degrees %= 360;
  if (degrees < 0) degrees += 360;
  return degrees == 90 || degrees == 180 || degrees == 270 ? degrees : 0;
}

inline int visible_width(int rotation, int native_width, int native_height) {
  rotation = normalize_rotation(rotation);
  return rotation == 90 || rotation == 270 ? native_height : native_width;
}

inline int visible_height(int rotation, int native_width, int native_height) {
  rotation = normalize_rotation(rotation);
  return rotation == 90 || rotation == 270 ? native_width : native_height;
}

// The native pixel behind a pixel the user sees. Inverse of
// LvglComponent::rotate_coordinates and the same placement draw_buffer_ uses.
inline Point visible_to_native(int rotation, int native_width, int native_height, int x, int y) {
  switch (normalize_rotation(rotation)) {
    case 90:
      return {native_width - 1 - y, x};
    case 180:
      return {native_width - 1 - x, native_height - 1 - y};
    case 270:
      return {y, native_height - 1 - x};
    default:
      return {x, y};
  }
}

// Writes visible rows [first_row, first_row + row_count) as RGB565
// little-endian (low byte first), two bytes per pixel, row by row.
// `frame` is the native frame buffer; `frame_big_endian` says it stores the
// high byte first (LV_COLOR_FORMAT_RGB565_SWAPPED, this panel's format).
inline void render_visible_rows(const uint8_t *frame, bool frame_big_endian, int native_width, int native_height,
                                int rotation, int first_row, int row_count, uint8_t *out) {
  const int width = visible_width(rotation, native_width, native_height);
  const int low = frame_big_endian ? 1 : 0;
  const int high = frame_big_endian ? 0 : 1;
  for (int row = first_row; row < first_row + row_count; ++row) {
    // The native pixel index is affine in x: one start and one step per row.
    const Point first = visible_to_native(rotation, native_width, native_height, 0, row);
    const Point second = visible_to_native(rotation, native_width, native_height, 1, row);
    const ptrdiff_t step = static_cast<ptrdiff_t>(second.y - first.y) * native_width + (second.x - first.x);
    ptrdiff_t index = static_cast<ptrdiff_t>(first.y) * native_width + first.x;
    for (int x = 0; x < width; ++x, index += step) {
      const uint8_t *pixel = frame + index * 2;
      *out++ = pixel[low];
      *out++ = pixel[high];
    }
  }
}

// ---------------------------------------------------------------------------
// Gesture requests
// ---------------------------------------------------------------------------

enum class GestureType : uint8_t { TAP, HOLD, SWIPE };

struct Gesture {
  GestureType type{GestureType::TAP};
  int16_t x1{0};
  int16_t y1{0};
  int16_t x2{0};
  int16_t y2{0};
  uint32_t duration_ms{0};
  uint32_t id{0};
};

constexpr uint32_t TAP_DEFAULT_MS = 80;
constexpr uint32_t HOLD_DEFAULT_MS = 800;
constexpr uint32_t SWIPE_DEFAULT_MS = 300;
constexpr uint32_t GESTURE_MIN_MS = 20;
constexpr uint32_t TAP_MAX_MS = 2000;
constexpr uint32_t HOLD_MAX_MS = 60000;
constexpr uint32_t SWIPE_MAX_MS = 10000;
constexpr size_t GESTURE_BODY_MAX_BYTES = 256;

// The fields a request may carry, from a JSON body or from form/query pairs.
struct GestureFields {
  std::string type;
  std::optional<long> x, y, x1, y1, x2, y2, ms;

  std::optional<long> *number(std::string_view key) {
    if (key == "x") return &x;
    if (key == "y") return &y;
    if (key == "x1") return &x1;
    if (key == "y1") return &y1;
    if (key == "x2") return &x2;
    if (key == "y2") return &y2;
    if (key == "ms") return &ms;
    return nullptr;
  }
};

// Whole decimal integers only ("240", "-3"); at most 9 digits.
inline bool parse_integer(std::string_view text, long &value) {
  size_t i = 0;
  bool negative = false;
  if (i < text.size() && (text[i] == '-' || text[i] == '+')) negative = text[i++] == '-';
  if (i == text.size() || text.size() - i > 9) return false;
  long result = 0;
  for (; i < text.size(); ++i) {
    if (text[i] < '0' || text[i] > '9') return false;
    result = result * 10 + (text[i] - '0');
  }
  value = negative ? -result : result;
  return true;
}

// Form/query input: one key=value pair that is already URL-decoded. Unknown
// keys are ignored; a known numeric key with a bad value is an error.
inline bool set_gesture_field(GestureFields &fields, std::string_view key, std::string_view value, std::string &error) {
  if (key == "type") {
    fields.type.assign(value);
    return true;
  }
  std::optional<long> *slot = fields.number(key);
  if (!slot) return true;
  long number = 0;
  if (!parse_integer(value, number)) {
    error = std::string(key) + " must be a whole number";
    return false;
  }
  *slot = number;
  return true;
}

// A flat JSON object: {"type":"tap","x":240,"y":240}. Values are strings
// without escapes, whole numbers, true, false or null; nesting is rejected.
inline bool parse_gesture_json(std::string_view body, GestureFields &fields, std::string &error) {
  size_t i = 0;
  const auto skip_space = [&] {
    while (i < body.size() && (body[i] == ' ' || body[i] == '\t' || body[i] == '\n' || body[i] == '\r')) ++i;
  };
  const auto read_string = [&](std::string_view &out) {
    if (i >= body.size() || body[i] != '"') return false;
    const size_t start = ++i;
    while (i < body.size() && body[i] != '"') {
      if (body[i] == '\\' || static_cast<unsigned char>(body[i]) < 0x20) return false;
      ++i;
    }
    if (i >= body.size()) return false;
    out = body.substr(start, i - start);
    ++i;
    return true;
  };
  const auto fail = [&](const char *message) {
    error = message;
    return false;
  };

  if (body.size() > GESTURE_BODY_MAX_BYTES) return fail("request body is too large");
  skip_space();
  if (i >= body.size() || body[i] != '{') return fail("expected a JSON object");
  ++i;
  skip_space();
  if (i < body.size() && body[i] == '}') {
    ++i;
  } else {
    for (;;) {
      skip_space();
      std::string_view key;
      if (!read_string(key)) return fail("expected a quoted key");
      skip_space();
      if (i >= body.size() || body[i] != ':') return fail("expected ':' after a key");
      ++i;
      skip_space();
      if (i >= body.size()) return fail("unexpected end of the JSON object");
      if (body[i] == '"') {
        std::string_view value;
        if (!read_string(value)) return fail("unsupported string value");
        if (key == "type") {
          fields.type.assign(value);
        } else if (fields.number(key)) {
          error = std::string(key) + " must be a whole number";
          return false;
        }
      } else if (body[i] == '{' || body[i] == '[') {
        return fail("nested values are not supported");
      } else {
        const size_t start = i;
        while (i < body.size() && body[i] != ',' && body[i] != '}' && body[i] != ' ' && body[i] != '\t' &&
               body[i] != '\n' && body[i] != '\r')
          ++i;
        const std::string_view token = body.substr(start, i - start);
        if (key == "type") return fail("type must be a string");
        if (std::optional<long> *slot = fields.number(key)) {
          long number = 0;
          if (!parse_integer(token, number)) {
            error = std::string(key) + " must be a whole number";
            return false;
          }
          *slot = number;
        } else {
          long ignored = 0;
          if (token != "true" && token != "false" && token != "null" && !parse_integer(token, ignored))
            return fail("unsupported value");
        }
      }
      skip_space();
      if (i < body.size() && body[i] == ',') {
        ++i;
        continue;
      }
      if (i < body.size() && body[i] == '}') {
        ++i;
        break;
      }
      return fail("expected ',' or '}'");
    }
  }
  skip_space();
  if (i != body.size()) return fail("unexpected text after the JSON object");
  return true;
}

// Checks the fields against the visible screen size and fills the gesture.
inline bool build_gesture(const GestureFields &fields, int width, int height, Gesture &gesture, std::string &error) {
  const auto coordinate = [&](const std::optional<long> &value, const char *name, int limit, int16_t &out) {
    if (!value) {
      error = std::string(name) + " is required";
      return false;
    }
    if (*value < 0 || *value >= limit) {
      error = std::string(name) + " must be between 0 and " + std::to_string(limit - 1);
      return false;
    }
    out = static_cast<int16_t>(*value);
    return true;
  };
  const auto duration = [&](uint32_t fallback, uint32_t maximum) {
    if (!fields.ms) {
      gesture.duration_ms = fallback;
      return true;
    }
    if (*fields.ms < static_cast<long>(GESTURE_MIN_MS) || *fields.ms > static_cast<long>(maximum)) {
      error = "ms must be between " + std::to_string(GESTURE_MIN_MS) + " and " + std::to_string(maximum);
      return false;
    }
    gesture.duration_ms = static_cast<uint32_t>(*fields.ms);
    return true;
  };

  gesture = Gesture{};
  if (fields.type == "tap" || fields.type == "hold") {
    const bool tap = fields.type == "tap";
    gesture.type = tap ? GestureType::TAP : GestureType::HOLD;
    if (!coordinate(fields.x, "x", width, gesture.x1) || !coordinate(fields.y, "y", height, gesture.y1)) return false;
    gesture.x2 = gesture.x1;
    gesture.y2 = gesture.y1;
    return tap ? duration(TAP_DEFAULT_MS, TAP_MAX_MS) : duration(HOLD_DEFAULT_MS, HOLD_MAX_MS);
  }
  if (fields.type == "swipe") {
    gesture.type = GestureType::SWIPE;
    return coordinate(fields.x1, "x1", width, gesture.x1) && coordinate(fields.y1, "y1", height, gesture.y1) &&
           coordinate(fields.x2, "x2", width, gesture.x2) && coordinate(fields.y2, "y2", height, gesture.y2) &&
           duration(SWIPE_DEFAULT_MS, SWIPE_MAX_MS);
  }
  error = fields.type.empty() ? "type is required (tap, hold or swipe)" : "type must be tap, hold or swipe";
  return false;
}

// ---------------------------------------------------------------------------
// Sheet commands (POST /api/v1/debug/sheet): {"open":"calculator"},
// {"back":true}, {"close":true} or {"system_close":true}; the same keys as
// form/query pairs. system_close does what navigation does to the active
// modal (a focused app opening its folder page, a display takeover): a sheet
// or the Spotify pop-up is expected to stay and register again.
// ---------------------------------------------------------------------------

enum class SheetVerb : uint8_t { NONE, OPEN, BACK, CLOSE, SYSTEM_CLOSE };

struct SheetCommand {
  SheetVerb verb{SheetVerb::NONE};
  std::string name;  // OPEN: the sheet's registered name
};

constexpr size_t SHEET_NAME_MAX_BYTES = 24;

// Registered sheet names are made of [a-z0-9_].
inline bool valid_sheet_name(std::string_view name) {
  if (name.empty() || name.size() > SHEET_NAME_MAX_BYTES) return false;
  for (const char ch : name)
    if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_')) return false;
  return true;
}

// One key with its value as text. `quoted` tells a JSON string from a bare
// token; form/query values count as either. Unknown keys are ignored; the
// true / false verbs may be false (then they ask for nothing).
inline bool set_sheet_field(SheetCommand &command, std::string_view key, std::string_view value, bool quoted,
                            bool bare, std::string &error) {
  SheetVerb verb = SheetVerb::NONE;
  if (key == "open") verb = SheetVerb::OPEN;
  else if (key == "back") verb = SheetVerb::BACK;
  else if (key == "close") verb = SheetVerb::CLOSE;
  else if (key == "system_close") verb = SheetVerb::SYSTEM_CLOSE;
  else return true;
  if (verb == SheetVerb::OPEN) {
    if (!quoted || !valid_sheet_name(value)) {
      error = "open must be a sheet name (a-z, 0-9, _)";
      return false;
    }
  } else {
    const bool yes = value == "true" || value == "1";
    const bool no = value == "false" || value == "0";
    if (!bare || (!yes && !no)) {
      error = std::string(key) + " must be true";
      return false;
    }
    if (no) return true;
  }
  if (command.verb != SheetVerb::NONE) {
    error = "give exactly one of open, back, close and system_close";
    return false;
  }
  command.verb = verb;
  if (verb == SheetVerb::OPEN) command.name.assign(value);
  return true;
}

inline bool finish_sheet_command(const SheetCommand &command, std::string &error) {
  if (command.verb != SheetVerb::NONE) return true;
  error = "expected open, back, close or system_close";
  return false;
}

// A flat JSON object, with the same limits as parse_gesture_json: strings
// without escapes, bare tokens, no nesting.
inline bool parse_sheet_json(std::string_view body, SheetCommand &command, std::string &error) {
  size_t i = 0;
  const auto skip_space = [&] {
    while (i < body.size() && (body[i] == ' ' || body[i] == '\t' || body[i] == '\n' || body[i] == '\r')) ++i;
  };
  const auto read_string = [&](std::string_view &out) {
    if (i >= body.size() || body[i] != '"') return false;
    const size_t start = ++i;
    while (i < body.size() && body[i] != '"') {
      if (body[i] == '\\' || static_cast<unsigned char>(body[i]) < 0x20) return false;
      ++i;
    }
    if (i >= body.size()) return false;
    out = body.substr(start, i - start);
    ++i;
    return true;
  };
  const auto fail = [&](const char *message) {
    error = message;
    return false;
  };

  if (body.size() > GESTURE_BODY_MAX_BYTES) return fail("request body is too large");
  skip_space();
  if (i >= body.size() || body[i] != '{') return fail("expected a JSON object");
  ++i;
  skip_space();
  if (i < body.size() && body[i] == '}') {
    ++i;
  } else {
    for (;;) {
      skip_space();
      std::string_view key;
      if (!read_string(key)) return fail("expected a quoted key");
      skip_space();
      if (i >= body.size() || body[i] != ':') return fail("expected ':' after a key");
      ++i;
      skip_space();
      if (i >= body.size()) return fail("unexpected end of the JSON object");
      if (body[i] == '"') {
        std::string_view value;
        if (!read_string(value)) return fail("unsupported string value");
        if (!set_sheet_field(command, key, value, true, false, error)) return false;
      } else if (body[i] == '{' || body[i] == '[') {
        return fail("nested values are not supported");
      } else {
        const size_t start = i;
        while (i < body.size() && body[i] != ',' && body[i] != '}' && body[i] != ' ' && body[i] != '\t' &&
               body[i] != '\n' && body[i] != '\r')
          ++i;
        const std::string_view token = body.substr(start, i - start);
        if (token.empty()) return fail("expected a value");
        if (!set_sheet_field(command, key, token, false, true, error)) return false;
      }
      skip_space();
      if (i < body.size() && body[i] == ',') {
        ++i;
        continue;
      }
      if (i < body.size() && body[i] == '}') {
        ++i;
        break;
      }
      return fail("expected ',' or '}'");
    }
  }
  skip_space();
  if (i != body.size()) return fail("unexpected text after the JSON object");
  return finish_sheet_command(command, error);
}

// ---------------------------------------------------------------------------
// Gesture player: one queue, one gesture at a time. tick() runs on the main
// loop and reports when the finger goes down and up; read() is the LVGL input
// device's read callback. Neither is thread safe; the caller locks.
//
// Timing is driven by the clock, but a phase only ends once LVGL has actually
// read it (a pressed sample at the end point, then a released one), so a slow
// loop pass cannot swallow a tap. If LVGL does not read at all (paused display,
// input blocked) the gesture still ends after STALL_LIMIT_MS.
// ---------------------------------------------------------------------------

struct PointerState {
  bool pressed{false};
  int16_t x{0};
  int16_t y{0};
};

class GesturePlayer {
 public:
  static constexpr size_t CAPACITY = 8;
  static constexpr uint32_t MIN_PRESSED_READS = 2;
  static constexpr uint32_t RELEASE_GAP_MS = 60;
  static constexpr uint32_t STALL_LIMIT_MS = 2000;

  struct Events {
    bool touch_down{false};
    bool touch_up{false};
    int16_t x{0};
    int16_t y{0};
  };

  // Returns the new gesture's id (never 0), or 0 when the queue is full.
  uint32_t enqueue(Gesture gesture) {
    if (count_ == CAPACITY) return 0;
    if (++last_id_ == 0) ++last_id_;
    gesture.id = last_id_;
    queue_[(head_ + count_) % CAPACITY] = gesture;
    ++count_;
    return gesture.id;
  }

  // `input_live` is false while LVGL does not read input devices (display
  // paused). A gesture that starts then is never delivered as a press, like a
  // finger that wakes a sleeping panel.
  Events tick(uint32_t now_ms, bool input_live) {
    Events events;
    switch (phase_) {
      case Phase::IDLE:
        if (count_ == 0) break;
        active_ = queue_[head_];
        head_ = (head_ + 1) % CAPACITY;
        --count_;
        phase_ = Phase::PRESSED;
        started_ms_ = now_ms;
        deliver_ = input_live;
        first_read_done_ = false;
        end_read_ = false;
        pressed_reads_ = 0;
        events.touch_down = true;
        events.x = active_.x1;
        events.y = active_.y1;
        break;
      case Phase::PRESSED: {
        const uint32_t elapsed = now_ms - started_ms_;
        if (elapsed < active_.duration_ms) break;
        const bool observed = !deliver_ || !input_live || (end_read_ && pressed_reads_ >= MIN_PRESSED_READS);
        if (!observed && elapsed - active_.duration_ms < STALL_LIMIT_MS) break;
        phase_ = Phase::RELEASED;
        released_ms_ = now_ms;
        release_read_ = false;
        events.touch_up = true;
        events.x = active_.x2;
        events.y = active_.y2;
        break;
      }
      case Phase::RELEASED: {
        const uint32_t since = now_ms - released_ms_;
        if (since < RELEASE_GAP_MS) break;
        const bool observed = !deliver_ || !input_live || release_read_;
        if (!observed && since < STALL_LIMIT_MS) break;
        done_id_ = active_.id;
        phase_ = Phase::IDLE;
        break;
      }
    }
    return events;
  }

  // The pointer for LVGL at now_ms. The first pressed sample is always the
  // start point: the gesture clock restarts there, so a late first read
  // cannot move where a swipe begins.
  PointerState read(uint32_t now_ms) {
    PointerState state;
    if (phase_ == Phase::PRESSED && deliver_) {
      if (!first_read_done_) {
        first_read_done_ = true;
        started_ms_ = now_ms;
      }
      const uint32_t elapsed = now_ms - started_ms_;
      const Point point = position_at(active_, elapsed);
      last_x_ = static_cast<int16_t>(point.x);
      last_y_ = static_cast<int16_t>(point.y);
      state.pressed = true;
      if (pressed_reads_ < UINT32_MAX) ++pressed_reads_;
      if (elapsed >= active_.duration_ms) end_read_ = true;
    } else if (phase_ == Phase::RELEASED) {
      release_read_ = true;
    }
    state.x = last_x_;
    state.y = last_y_;
    return state;
  }

  // Linear interpolation from the start to the end point, rounded.
  static Point position_at(const Gesture &gesture, uint32_t elapsed_ms) {
    if (gesture.type != GestureType::SWIPE || gesture.duration_ms == 0) return {gesture.x1, gesture.y1};
    const int64_t duration = gesture.duration_ms;
    const int64_t elapsed = elapsed_ms < gesture.duration_ms ? elapsed_ms : gesture.duration_ms;
    const auto along = [&](int from, int to) {
      const int64_t scaled = static_cast<int64_t>(to - from) * elapsed;
      const int64_t rounded = scaled >= 0 ? (scaled + duration / 2) / duration : -((-scaled + duration / 2) / duration);
      return from + static_cast<int>(rounded);
    };
    return {along(gesture.x1, gesture.x2), along(gesture.y1, gesture.y2)};
  }

  // Drops the running and the queued gestures (the pointer device could not
  // be created); they count as finished so nobody waits for them.
  void abort_all() {
    head_ = 0;
    count_ = 0;
    phase_ = Phase::IDLE;
    done_id_ = last_id_;
  }

  bool busy() const { return phase_ != Phase::IDLE || count_ != 0; }
  bool pressed() const { return phase_ == Phase::PRESSED; }
  size_t queued() const { return count_; }
  uint32_t last_id() const { return last_id_; }  // newest accepted gesture
  uint32_t done_id() const { return done_id_; }  // newest finished gesture

 private:
  enum class Phase : uint8_t { IDLE, PRESSED, RELEASED };

  std::array<Gesture, CAPACITY> queue_{};
  size_t head_{0};
  size_t count_{0};
  Gesture active_{};
  Phase phase_{Phase::IDLE};
  uint32_t started_ms_{0};
  uint32_t released_ms_{0};
  uint32_t pressed_reads_{0};
  uint32_t last_id_{0};
  uint32_t done_id_{0};
  int16_t last_x_{0};
  int16_t last_y_{0};
  bool deliver_{false};
  bool first_read_done_{false};
  bool end_read_{false};
  bool release_read_{false};
};

// ---------------------------------------------------------------------------
// JSON output
// ---------------------------------------------------------------------------

inline void append_json_string(std::string &out, std::string_view value) {
  out.push_back('"');
  for (const char ch : value) {
    const auto byte = static_cast<unsigned char>(ch);
    if (ch == '"' || ch == '\\') {
      out.push_back('\\');
      out.push_back(ch);
    } else if (byte < 0x20) {
      char escaped[8];
      std::snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned>(byte));
      out.append(escaped);
    } else {
      out.push_back(ch);
    }
  }
  out.push_back('"');
}

struct TouchStatus {
  bool busy{false};
  uint32_t last{0};
  uint32_t done{0};
  size_t queued{0};
  uint32_t long_press_ms{0};  // LVGL long-press time of the touch screen (a hold must be longer)
};

inline std::string render_touch_status_json(const TouchStatus &touch) {
  std::string out = "{\"busy\":";
  out += touch.busy ? "true" : "false";
  out += ",\"last\":" + std::to_string(touch.last);
  out += ",\"done\":" + std::to_string(touch.done);
  out += ",\"queued\":" + std::to_string(touch.queued);
  out += ",\"long_press_ms\":" + std::to_string(touch.long_press_ms);
  out.push_back('}');
  return out;
}

struct StateSnapshot {
  std::string firmware;
  uint64_t uptime_ms{0};
  size_t heap_free{0}, heap_largest{0}, heap_min_free{0};
  size_t psram_free{0}, psram_largest{0}, psram_min_free{0};
  std::string screen_kind{"other"};  // home, subpage, other
  int subpage_slot{0};               // 1-based slot while a subpage is shown
  int width{0}, height{0}, rotation{0};
  int home_page{1};   // 1-based home page shown last (fork add-on: several home pages)
  int home_pages{1};  // number of home pages
  std::string modal_kind{"none"};
  bool modal_visible{false};
  bool nested_menu{false};
  bool now_playing_open{false};
  std::string display_mode{"unknown"};    // active, dim, clock, off, setup_dim
  std::string display_target{"unknown"};  // where a running transition ends
  std::string display_source{"default"};  // what asked for the target mode (idle_timer, user_wake, ...)
  bool lvgl_paused{false};
  uint32_t inactive_ms{0};
  TouchStatus touch;
  std::string ext;  // "name":value pairs from register_state_section()
};

inline std::string render_state_json(const StateSnapshot &state) {
  const auto flag = [](bool value) { return value ? "true" : "false"; };
  std::string out;
  out.reserve(640 + state.ext.size());
  out += "{\"version\":1,\"firmware\":";
  append_json_string(out, state.firmware);
  out += ",\"uptime_ms\":" + std::to_string(state.uptime_ms);
  out += ",\"heap\":{\"internal_free\":" + std::to_string(state.heap_free);
  out += ",\"internal_largest\":" + std::to_string(state.heap_largest);
  out += ",\"internal_min_free\":" + std::to_string(state.heap_min_free);
  out += ",\"psram_free\":" + std::to_string(state.psram_free);
  out += ",\"psram_largest\":" + std::to_string(state.psram_largest);
  out += ",\"psram_min_free\":" + std::to_string(state.psram_min_free);
  out += "},\"screen\":{\"kind\":";
  append_json_string(out, state.screen_kind);
  out += ",\"subpage_slot\":";
  out += state.screen_kind == "subpage" ? std::to_string(state.subpage_slot) : "null";
  out += ",\"width\":" + std::to_string(state.width);
  out += ",\"height\":" + std::to_string(state.height);
  out += ",\"rotation\":" + std::to_string(state.rotation);
  out += "},\"home_page\":" + std::to_string(state.home_page);
  out += ",\"home_pages\":" + std::to_string(state.home_pages);
  out += ",\"modal\":{\"kind\":";
  append_json_string(out, state.modal_kind);
  out += ",\"open\":";
  out += flag(state.modal_visible);
  out += ",\"nested_menu\":";
  out += flag(state.nested_menu);
  out += "},\"now_playing_open\":";
  out += flag(state.now_playing_open);
  out += ",\"display\":{\"mode\":";
  append_json_string(out, state.display_mode);
  out += ",\"target\":";
  append_json_string(out, state.display_target);
  out += ",\"source\":";
  append_json_string(out, state.display_source);
  out += ",\"lvgl_paused\":";
  out += flag(state.lvgl_paused);
  out += ",\"inactive_ms\":" + std::to_string(state.inactive_ms);
  out += "},\"touch\":" + render_touch_status_json(state.touch);
  out += ",\"ext\":{" + state.ext + "}}";
  return out;
}

}  // namespace espdesktop::debug_remote
