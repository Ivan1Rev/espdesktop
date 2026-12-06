// Host tests for the debug remote's pure logic (debug_remote_logic.h):
// pixel mapping for screenshots and touches, request parsing, the gesture
// state machine behind the virtual pointer, and the JSON it reports.

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "debug_remote_logic.h"

using namespace espdesktop::debug_remote;

static int failures = 0;

#define CHECK(condition)                                                        \
  do {                                                                          \
    if (!(condition)) {                                                         \
      std::cerr << __FILE__ << ":" << __LINE__ << ": " #condition "\n";         \
      ++failures;                                                               \
    }                                                                           \
  } while (false)

// ---------------------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------------------

// LvglComponent::rotate_coordinates (touch controller pixel -> LVGL pixel).
static Point lvgl_rotate_coordinates(int rotation, int width, int height, int x, int y) {
  switch (rotation) {
    case 180:
      return {width - x - 1, height - y - 1};
    case 270:
      return {height - y - 1, x};
    case 90:
      return {y, width - x - 1};
    default:
      return {x, y};
  }
}

// LvglComponent::draw_buffer_ for one full-screen area: what LVGL rendered
// (visible order) becomes the native frame buffer.
static std::vector<uint16_t> lvgl_software_rotate(const std::vector<uint16_t> &visible, int rotation,
                                                  int native_width, int native_height) {
  const int width = visible_width(rotation, native_width, native_height);
  const int height = visible_height(rotation, native_width, native_height);
  std::vector<uint16_t> native(visible.size());
  const uint16_t *ptr = visible.data();
  switch (rotation) {
    case 90:
      for (int x = height; x-- != 0;)
        for (int y = 0; y != width; y++) native[y * height + x] = *ptr++;
      break;
    case 180:
      for (int y = height; y-- != 0;)
        for (int x = width; x-- != 0;) native[y * width + x] = *ptr++;
      break;
    case 270:
      for (int x = 0; x != height; x++)
        for (int y = width; y-- != 0;) native[y * height + x] = *ptr++;
      break;
    default:
      native = visible;
      break;
  }
  return native;
}

static void test_visible_to_native() {
  const int width = 6, height = 4;  // native, deliberately not square
  for (const int rotation : {0, 90, 180, 270}) {
    const int visible_w = visible_width(rotation, width, height);
    const int visible_h = visible_height(rotation, width, height);
    CHECK(visible_w == (rotation == 90 || rotation == 270 ? height : width));
    CHECK(visible_h == (rotation == 90 || rotation == 270 ? width : height));
    for (int y = 0; y < visible_h; ++y) {
      for (int x = 0; x < visible_w; ++x) {
        const Point native = visible_to_native(rotation, width, height, x, y);
        CHECK(native.x >= 0 && native.x < width && native.y >= 0 && native.y < height);
        // A finger on that native pixel is the LVGL pixel we started from.
        const Point back = lvgl_rotate_coordinates(rotation, width, height, native.x, native.y);
        CHECK(back.x == x && back.y == y);
      }
    }
  }
  // The panel in this build: 480 x 480, LVGL rotation 180.
  const Point corner = visible_to_native(180, 480, 480, 0, 0);
  CHECK(corner.x == 479 && corner.y == 479);
  const Point centre = visible_to_native(180, 480, 480, 240, 240);
  CHECK(centre.x == 239 && centre.y == 239);
  CHECK(normalize_rotation(-90) == 270 && normalize_rotation(540) == 180 && normalize_rotation(45) == 0);
}

static void test_render_visible_rows() {
  const int width = 6, height = 4;
  for (const int rotation : {0, 90, 180, 270}) {
    for (const bool big_endian : {true, false}) {
      const int visible_w = visible_width(rotation, width, height);
      const int visible_h = visible_height(rotation, width, height);
      std::vector<uint16_t> visible(static_cast<size_t>(width) * height);
      for (size_t i = 0; i < visible.size(); ++i) visible[i] = static_cast<uint16_t>(0x1234 + i * 0x0101);
      const std::vector<uint16_t> native = lvgl_software_rotate(visible, rotation, width, height);
      std::vector<uint8_t> frame(native.size() * 2);
      for (size_t i = 0; i < native.size(); ++i) {
        const uint8_t low = native[i] & 0xff, high = native[i] >> 8;
        frame[2 * i] = big_endian ? high : low;
        frame[2 * i + 1] = big_endian ? low : high;
      }
      // Rendered in two pieces, as the chunked HTTP response does.
      std::vector<uint8_t> out(frame.size(), 0xee);
      render_visible_rows(frame.data(), big_endian, width, height, rotation, 0, 1, out.data());
      render_visible_rows(frame.data(), big_endian, width, height, rotation, 1, visible_h - 1,
                          out.data() + static_cast<size_t>(visible_w) * 2);
      for (size_t i = 0; i < visible.size(); ++i) {
        CHECK(out[2 * i] == (visible[i] & 0xff));
        CHECK(out[2 * i + 1] == (visible[i] >> 8));
      }
    }
  }
  // This panel: a big-endian frame rotated by 180 degrees is exactly the
  // frame's bytes in reverse order.
  std::vector<uint8_t> frame(4 * 2 * 2);
  for (size_t i = 0; i < frame.size(); ++i) frame[i] = static_cast<uint8_t>(i + 1);
  std::vector<uint8_t> out(frame.size());
  render_visible_rows(frame.data(), true, 4, 2, 180, 0, 2, out.data());
  for (size_t i = 0; i < frame.size(); ++i) CHECK(out[i] == frame[frame.size() - 1 - i]);
}

// ---------------------------------------------------------------------------
// Request parsing
// ---------------------------------------------------------------------------

static void test_parse_integer() {
  long value = 0;
  CHECK(parse_integer("240", value) && value == 240);
  CHECK(parse_integer("0", value) && value == 0);
  CHECK(parse_integer("-3", value) && value == -3);
  CHECK(parse_integer("+7", value) && value == 7);
  CHECK(parse_integer("123456789", value) && value == 123456789);
  CHECK(!parse_integer("", value));
  CHECK(!parse_integer("-", value));
  CHECK(!parse_integer("12.5", value));
  CHECK(!parse_integer("1e3", value));
  CHECK(!parse_integer(" 12", value));
  CHECK(!parse_integer("1234567890", value));
}

static bool parse(const std::string &body, Gesture &gesture, std::string &error) {
  GestureFields fields;
  error.clear();
  return parse_gesture_json(body, fields, error) && build_gesture(fields, 480, 480, gesture, error);
}

static void test_json_requests() {
  Gesture gesture;
  std::string error;
  CHECK(parse(R"({"type":"tap","x":240,"y":240})", gesture, error));
  CHECK(gesture.type == GestureType::TAP && gesture.x1 == 240 && gesture.y1 == 240);
  CHECK(gesture.x2 == 240 && gesture.y2 == 240 && gesture.duration_ms == TAP_DEFAULT_MS);

  CHECK(parse("  { \"type\" : \"hold\" ,\n \"x\" : 0 , \"y\" : 479 , \"ms\" : 800 }  ", gesture, error));
  CHECK(gesture.type == GestureType::HOLD && gesture.x1 == 0 && gesture.y1 == 479 && gesture.duration_ms == 800);
  CHECK(parse(R"({"type":"hold","x":5,"y":6})", gesture, error) && gesture.duration_ms == HOLD_DEFAULT_MS);

  CHECK(parse(R"({"type":"swipe","x1":10,"y1":240,"x2":300,"y2":250,"ms":300})", gesture, error));
  CHECK(gesture.type == GestureType::SWIPE && gesture.x1 == 10 && gesture.y1 == 240);
  CHECK(gesture.x2 == 300 && gesture.y2 == 250 && gesture.duration_ms == 300);
  CHECK(parse(R"({"type":"swipe","x1":10,"y1":240,"x2":300,"y2":250})", gesture, error));
  CHECK(gesture.duration_ms == SWIPE_DEFAULT_MS);

  // Unknown keys are skipped whatever simple value they hold.
  CHECK(parse(R"({"note":"hi","flag":true,"n":null,"k":-4,"type":"tap","x":1,"y":2})", gesture, error));
  CHECK(gesture.x1 == 1 && gesture.y1 == 2);

  // Malformed or unsupported input.
  CHECK(!parse("", gesture, error) && error == "expected a JSON object");
  CHECK(!parse("[]", gesture, error));
  CHECK(!parse("{", gesture, error));
  CHECK(!parse(R"({"type":"tap","x":240,"y":240)", gesture, error));
  CHECK(!parse(R"({"type":"tap","x":240,"y":240} extra)", gesture, error));
  CHECK(!parse(R"({"type":"tap","x":240,,"y":240})", gesture, error));
  CHECK(!parse(R"({"type":"tap","x":"240","y":240})", gesture, error) && error == "x must be a whole number");
  CHECK(!parse(R"({"type":"tap","x":24.5,"y":240})", gesture, error) && error == "x must be a whole number");
  CHECK(!parse(R"({"type":7,"x":1,"y":2})", gesture, error) && error == "type must be a string");
  CHECK(!parse(R"({"type":"tap","x":{"a":1},"y":2})", gesture, error));
  CHECK(!parse(R"({"type":"ta\"p","x":1,"y":2})", gesture, error));
  CHECK(!parse(R"({"other":wat,"type":"tap","x":1,"y":2})", gesture, error));
  CHECK(!parse("{\"type\":\"tap\",\"x\":1,\"y\":2,\"pad\":\"" + std::string(GESTURE_BODY_MAX_BYTES, 'a') + "\"}",
               gesture, error));
  CHECK(error == "request body is too large");

  // Valid JSON, invalid gesture.
  CHECK(!parse("{}", gesture, error) && error == "type is required (tap, hold or swipe)");
  CHECK(!parse(R"({"type":"pinch"})", gesture, error) && error == "type must be tap, hold or swipe");
  CHECK(!parse(R"({"type":"tap","x":240})", gesture, error) && error == "y is required");
  CHECK(!parse(R"({"type":"tap","x":480,"y":0})", gesture, error) && error == "x must be between 0 and 479");
  CHECK(!parse(R"({"type":"tap","x":0,"y":-1})", gesture, error) && error == "y must be between 0 and 479");
  CHECK(!parse(R"({"type":"swipe","x1":1,"y1":2,"x2":3})", gesture, error) && error == "y2 is required");
  CHECK(!parse(R"({"type":"tap","x":1,"y":2,"ms":5})", gesture, error));
  CHECK(!parse(R"({"type":"tap","x":1,"y":2,"ms":2001})", gesture, error));
  CHECK(parse(R"({"type":"hold","x":1,"y":2,"ms":60000})", gesture, error));
  CHECK(!parse(R"({"type":"hold","x":1,"y":2,"ms":60001})", gesture, error));
  CHECK(!parse(R"({"type":"swipe","x1":1,"y1":2,"x2":3,"y2":4,"ms":10001})", gesture, error));
}

static void test_form_requests() {
  GestureFields fields;
  std::string error;
  CHECK(set_gesture_field(fields, "type", "swipe", error));
  CHECK(set_gesture_field(fields, "x1", "10", error));
  CHECK(set_gesture_field(fields, "y1", "20", error));
  CHECK(set_gesture_field(fields, "x2", "30", error));
  CHECK(set_gesture_field(fields, "y2", "40", error));
  CHECK(set_gesture_field(fields, "ms", "500", error));
  CHECK(set_gesture_field(fields, "unknown", "whatever", error));
  Gesture gesture;
  CHECK(build_gesture(fields, 480, 480, gesture, error));
  CHECK(gesture.type == GestureType::SWIPE && gesture.x1 == 10 && gesture.y1 == 20 && gesture.x2 == 30 &&
        gesture.y2 == 40 && gesture.duration_ms == 500);
  CHECK(!set_gesture_field(fields, "x1", "ten", error) && error == "x1 must be a whole number");
  CHECK(!set_gesture_field(fields, "ms", "", error) && error == "ms must be a whole number");

  // The limits follow the visible size, which swaps with a 90 degree rotation.
  GestureFields tall;
  tall.type = "tap";
  tall.x = 300;
  tall.y = 700;
  CHECK(build_gesture(tall, 480, 800, gesture, error));
  CHECK(!build_gesture(tall, 800, 480, gesture, error) && error == "y must be between 0 and 479");
}

// ---------------------------------------------------------------------------
// Gesture player
// ---------------------------------------------------------------------------

static Gesture tap_at(int x, int y, uint32_t ms = TAP_DEFAULT_MS) {
  Gesture gesture;
  gesture.type = GestureType::TAP;
  gesture.x1 = gesture.x2 = static_cast<int16_t>(x);
  gesture.y1 = gesture.y2 = static_cast<int16_t>(y);
  gesture.duration_ms = ms;
  return gesture;
}

static Gesture swipe(int x1, int y1, int x2, int y2, uint32_t ms) {
  Gesture gesture;
  gesture.type = GestureType::SWIPE;
  gesture.x1 = static_cast<int16_t>(x1);
  gesture.y1 = static_cast<int16_t>(y1);
  gesture.x2 = static_cast<int16_t>(x2);
  gesture.y2 = static_cast<int16_t>(y2);
  gesture.duration_ms = ms;
  return gesture;
}

struct Trace {
  int downs{0};
  int ups{0};
  int pressed_reads{0};
  int released_reads_after_press{0};
  std::vector<PointerState> pressed;
  uint32_t down_ms{0};
  uint32_t up_ms{0};
  uint32_t idle_ms{0};
};

// Runs the main loop (tick) and LVGL (read) every `step` ms until idle.
static Trace run(GesturePlayer &player, uint32_t &now, uint32_t step, bool live = true, bool reads = true,
                 uint32_t limit_ms = 20000) {
  Trace trace;
  const uint32_t start = now;
  while (player.busy() && now - start < limit_ms) {
    const auto events = player.tick(now, live);
    if (events.touch_down) {
      ++trace.downs;
      trace.down_ms = now;
    }
    if (events.touch_up) {
      ++trace.ups;
      trace.up_ms = now;
    }
    if (reads && live) {
      const PointerState state = player.read(now + 1);
      if (state.pressed) {
        ++trace.pressed_reads;
        trace.pressed.push_back(state);
      } else if (trace.pressed_reads > 0) {
        ++trace.released_reads_after_press;
      }
    }
    now += step;
  }
  trace.idle_ms = now;
  return trace;
}

static void test_player_tap() {
  GesturePlayer player;
  CHECK(!player.busy() && player.last_id() == 0 && player.done_id() == 0);
  // Idle reads are released and change nothing.
  CHECK(!player.read(5).pressed);
  CHECK(!player.tick(5, true).touch_down);

  const uint32_t id = player.enqueue(tap_at(100, 200));
  CHECK(id == 1 && player.busy() && player.queued() == 1 && player.last_id() == 1);
  uint32_t now = 1000;
  const Trace trace = run(player, now, 16);
  CHECK(trace.downs == 1 && trace.ups == 1);
  CHECK(trace.pressed_reads >= 5);  // 80 ms at 16 ms per read
  CHECK(trace.released_reads_after_press >= 1);
  for (const auto &state : trace.pressed) CHECK(state.x == 100 && state.y == 200);
  CHECK(trace.up_ms - trace.down_ms >= TAP_DEFAULT_MS && trace.up_ms - trace.down_ms <= TAP_DEFAULT_MS + 48);
  CHECK(!player.busy() && player.done_id() == id && player.queued() == 0);
  // The released pointer rests where the finger lifted.
  const PointerState rest = player.read(now);
  CHECK(!rest.pressed && rest.x == 100 && rest.y == 200);
}

static void test_player_slow_loop_still_delivers() {
  // One loop pass every 300 ms: far longer than the 80 ms tap. LVGL must
  // still see the press (twice, the second at the end) and then the release.
  GesturePlayer player;
  player.enqueue(tap_at(10, 20));
  uint32_t now = 0;
  const Trace trace = run(player, now, 300);
  CHECK(trace.downs == 1 && trace.ups == 1);
  CHECK(trace.pressed_reads >= static_cast<int>(GesturePlayer::MIN_PRESSED_READS));
  CHECK(trace.released_reads_after_press >= 1);
  CHECK(!player.busy());
}

static void test_player_without_reads_times_out() {
  // LVGL is live but never reads this device (input blocked): the gesture
  // ends by itself after the stall limit instead of staying busy for ever.
  GesturePlayer player;
  const uint32_t id = player.enqueue(tap_at(1, 2));
  uint32_t now = 500;
  const Trace trace = run(player, now, 16, true, false);
  CHECK(trace.downs == 1 && trace.ups == 1);
  CHECK(trace.up_ms - trace.down_ms >= TAP_DEFAULT_MS + GesturePlayer::STALL_LIMIT_MS);
  CHECK(!player.busy() && player.done_id() == id);
  CHECK(now - 500 < 2 * (TAP_DEFAULT_MS + 2 * GesturePlayer::STALL_LIMIT_MS));
}

static void test_player_paused_display() {
  // Display paused when the finger lands: the wake hooks fire, the press is
  // never delivered, and nothing waits for reads.
  GesturePlayer player;
  const uint32_t id = player.enqueue(tap_at(50, 60, 100));
  uint32_t now = 0;
  auto events = player.tick(now, false);
  CHECK(events.touch_down && events.x == 50 && events.y == 60);
  // LVGL resumes at once (the wake script did it), but this touch stays a wake.
  for (now = 16; now < 400 && player.busy(); now += 16) {
    events = player.tick(now, true);
    CHECK(!player.read(now).pressed);
    if (events.touch_up) CHECK(now >= 100 && now < 100 + 32);
  }
  CHECK(!player.busy() && player.done_id() == id);

  // Paused in the middle of a delivered press: do not wait for reads either.
  GesturePlayer second;
  second.enqueue(tap_at(1, 1, 100));
  CHECK(second.tick(0, true).touch_down);
  CHECK(second.read(1).pressed);
  CHECK(!second.tick(50, false).touch_up);
  CHECK(second.tick(120, false).touch_up);
  CHECK(!second.tick(130, false).touch_up && second.busy());
  second.tick(120 + GesturePlayer::RELEASE_GAP_MS, false);
  CHECK(!second.busy());
}

static void test_player_swipe() {
  GesturePlayer player;
  player.enqueue(swipe(10, 240, 310, 240, 300));
  uint32_t now = 2000;
  const Trace trace = run(player, now, 16);
  CHECK(trace.downs == 1 && trace.ups == 1);
  CHECK(trace.pressed.size() >= 18);
  // Starts exactly on the start point (the left-edge back swipe measures it),
  // moves monotonically, never stands still, ends exactly on the end point.
  CHECK(trace.pressed.front().x == 10 && trace.pressed.front().y == 240);
  CHECK(trace.pressed.back().x == 310 && trace.pressed.back().y == 240);
  int moving = 0;
  for (size_t i = 1; i < trace.pressed.size(); ++i) {
    CHECK(trace.pressed[i].x >= trace.pressed[i - 1].x);
    CHECK(trace.pressed[i].y == 240);
    if (trace.pressed[i].x > trace.pressed[i - 1].x) ++moving;
  }
  CHECK(moving >= 18);  // 300 ms / 16 ms, 16 px per sample
  CHECK(!player.busy());

  // The first pressed read restarts the clock, however late it comes.
  GesturePlayer late;
  late.enqueue(swipe(0, 0, 100, 200, 100));
  CHECK(late.tick(0, true).touch_down);
  PointerState state = late.read(70);
  CHECK(state.pressed && state.x == 0 && state.y == 0);
  state = late.read(120);
  CHECK(state.pressed && state.x == 50 && state.y == 100);
  state = late.read(500);
  CHECK(state.pressed && state.x == 100 && state.y == 200);
  const auto events = late.tick(501, true);
  CHECK(events.touch_up && events.x == 100 && events.y == 200);

  // Interpolation rounds to the nearest pixel in both directions.
  const Gesture back = swipe(100, 50, 0, 53, 300);
  CHECK(GesturePlayer::position_at(back, 0).x == 100 && GesturePlayer::position_at(back, 0).y == 50);
  CHECK(GesturePlayer::position_at(back, 150).x == 50 && GesturePlayer::position_at(back, 150).y == 52);
  CHECK(GesturePlayer::position_at(back, 299).x == 0 && GesturePlayer::position_at(back, 299).y == 53);
  CHECK(GesturePlayer::position_at(back, 9999).x == 0 && GesturePlayer::position_at(back, 9999).y == 53);
  CHECK(GesturePlayer::position_at(tap_at(7, 8), 40).x == 7 && GesturePlayer::position_at(tap_at(7, 8), 40).y == 8);
}

static void test_player_queue() {
  GesturePlayer player;
  for (size_t i = 0; i < GesturePlayer::CAPACITY; ++i) CHECK(player.enqueue(tap_at(static_cast<int>(i), 0)) == i + 1);
  CHECK(player.enqueue(tap_at(99, 99)) == 0);  // full
  CHECK(player.queued() == GesturePlayer::CAPACITY && player.last_id() == GesturePlayer::CAPACITY);

  // Gestures run in order, one at a time, with a released gap between them.
  uint32_t now = 0;
  std::vector<int> order;
  uint32_t last_up = 0;
  bool pressed = false;
  while (player.busy() && now < 60000) {
    const auto events = player.tick(now, true);
    if (events.touch_down) {
      CHECK(!pressed);
      if (!order.empty()) CHECK(now - last_up >= GesturePlayer::RELEASE_GAP_MS);
      order.push_back(events.x);
      pressed = true;
    }
    if (events.touch_up) {
      CHECK(pressed);
      pressed = false;
      last_up = now;
    }
    player.read(now + 1);
    now += 16;
  }
  CHECK(order.size() == GesturePlayer::CAPACITY);
  for (size_t i = 0; i < order.size(); ++i) CHECK(order[i] == static_cast<int>(i));
  CHECK(player.done_id() == GesturePlayer::CAPACITY);
  // Room again, and ids keep counting.
  CHECK(player.enqueue(tap_at(1, 1)) == GesturePlayer::CAPACITY + 1);

  player.abort_all();
  CHECK(!player.busy() && player.queued() == 0 && player.done_id() == player.last_id());
  CHECK(!player.tick(now, true).touch_down);
}

// ---------------------------------------------------------------------------
// JSON
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Sheet commands
// ---------------------------------------------------------------------------

static void test_sheet_commands() {
  const auto json = [](const char *body, SheetCommand &command, std::string &error) {
    command = SheetCommand{};
    error.clear();
    return parse_sheet_json(body, command, error);
  };
  SheetCommand command;
  std::string error;

  CHECK(json(R"({"open":"calculator"})", command, error));
  CHECK(command.verb == SheetVerb::OPEN && command.name == "calculator");
  CHECK(json(" {\n \"open\" : \"game_2048\" } ", command, error));
  CHECK(command.verb == SheetVerb::OPEN && command.name == "game_2048");
  CHECK(json(R"({"back":true})", command, error));
  CHECK(command.verb == SheetVerb::BACK && command.name.empty());
  CHECK(json(R"({"close":true})", command, error));
  CHECK(command.verb == SheetVerb::CLOSE);
  CHECK(json(R"({"system_close":true})", command, error));
  CHECK(command.verb == SheetVerb::SYSTEM_CLOSE);
  // Unknown keys are ignored; a false verb asks for nothing.
  CHECK(json(R"({"note":"x","close":true,"n":5,"flag":null})", command, error));
  CHECK(command.verb == SheetVerb::CLOSE);
  CHECK(json(R"({"back":false,"open":"timer"})", command, error));
  CHECK(command.verb == SheetVerb::OPEN && command.name == "timer");

  // Refused, each with a reason.
  CHECK(!json("{}", command, error));
  CHECK(error == "expected open, back, close or system_close");
  CHECK(!json(R"({"back":false})", command, error));
  CHECK(error == "expected open, back, close or system_close");
  CHECK(!json(R"({"open":"timer","back":true})", command, error));
  CHECK(error == "give exactly one of open, back, close and system_close");
  CHECK(!json(R"({"system_close":true,"close":true})", command, error));
  CHECK(!json(R"({"system_close":"yes"})", command, error));
  CHECK(error == "system_close must be true");
  CHECK(!json(R"({"open":"Timer"})", command, error));
  CHECK(error == "open must be a sheet name (a-z, 0-9, _)");
  CHECK(!json(R"({"open":""})", command, error));
  CHECK(!json(R"({"open":"../etc"})", command, error));
  CHECK(!json(R"({"open":"a_name_that_is_longer_than_24"})", command, error));
  CHECK(!json(R"({"open":true})", command, error));
  CHECK(!json(R"({"open":5})", command, error));
  CHECK(!json(R"({"back":"true"})", command, error));
  CHECK(error == "back must be true");
  CHECK(!json(R"({"close":yes})", command, error));
  CHECK(error == "close must be true");
  CHECK(!json(R"({"back":})", command, error));
  CHECK(!json(R"({"open":"timer")", command, error));
  CHECK(!json(R"(["open","timer"])", command, error));
  CHECK(!json(R"({"open":{"name":"timer"}})", command, error));
  CHECK(!json(R"({"open":"ti\"mer"})", command, error));
  CHECK(!json(R"({"open":"timer"} x)", command, error));
  CHECK(!json("", command, error));
  const std::string huge = "{\"open\":\"" + std::string(GESTURE_BODY_MAX_BYTES, 'a') + "\"}";
  CHECK(!json(huge.c_str(), command, error));
  CHECK(error == "request body is too large");

  // Form / query pairs: a value is text either way.
  const auto field = [&](const char *key, const char *value) {
    return set_sheet_field(command, key, value, true, true, error);
  };
  command = SheetCommand{};
  CHECK(field("open", "tools"));
  CHECK(finish_sheet_command(command, error));
  CHECK(command.verb == SheetVerb::OPEN && command.name == "tools");
  command = SheetCommand{};
  CHECK(field("back", "1"));
  CHECK(command.verb == SheetVerb::BACK);
  command = SheetCommand{};
  CHECK(field("close", "true"));
  CHECK(command.verb == SheetVerb::CLOSE);
  command = SheetCommand{};
  CHECK(field("system_close", "1"));
  CHECK(command.verb == SheetVerb::SYSTEM_CLOSE);
  command = SheetCommand{};
  CHECK(field("close", "0"));
  CHECK(field("x", "240"));
  CHECK(!finish_sheet_command(command, error));
  command = SheetCommand{};
  CHECK(!field("open", "Bad Name"));
  CHECK(!field("back", "maybe"));
  CHECK(field("back", "true"));
  CHECK(!field("close", "true"));  // a second verb

  CHECK(valid_sheet_name("tools") && valid_sheet_name("a") && valid_sheet_name("game_2048"));
  CHECK(valid_sheet_name(std::string(SHEET_NAME_MAX_BYTES, 'z')));
  CHECK(!valid_sheet_name(std::string(SHEET_NAME_MAX_BYTES + 1, 'z')));
  CHECK(!valid_sheet_name("") && !valid_sheet_name("Tools") && !valid_sheet_name("a b") && !valid_sheet_name("a-b"));
}

static void test_json_output() {
  std::string text;
  append_json_string(text, "a\"b\\c\n\x01z");
  CHECK(text == "\"a\\\"b\\\\c\\u000a\\u0001z\"");

  TouchStatus touch;
  touch.busy = true;
  touch.last = 7;
  touch.done = 6;
  touch.queued = 1;
  touch.long_press_ms = 3000;
  CHECK(render_touch_status_json(touch) ==
        R"({"busy":true,"last":7,"done":6,"queued":1,"long_press_ms":3000})");

  StateSnapshot state;
  state.firmware = "v1.6.2-spotify.2";
  state.uptime_ms = 5000000000ULL;
  state.heap_free = 1;
  state.heap_largest = 2;
  state.heap_min_free = 3;
  state.psram_free = 4;
  state.psram_largest = 5;
  state.psram_min_free = 6;
  state.screen_kind = "subpage";
  state.subpage_slot = 4;
  state.width = 480;
  state.height = 480;
  state.rotation = 180;
  state.modal_kind = "now_playing";
  state.modal_visible = true;
  state.now_playing_open = true;
  state.display_mode = "active";
  state.display_target = "clock";
  state.display_source = "idle_timer";
  state.inactive_ms = 1234;
  state.touch = touch;
  state.ext = "\"sheets\":{\"open\":\"calculator\"}";
  CHECK(render_state_json(state) ==
        R"({"version":1,"firmware":"v1.6.2-spotify.2","uptime_ms":5000000000,)"
        R"("heap":{"internal_free":1,"internal_largest":2,"internal_min_free":3,)"
        R"("psram_free":4,"psram_largest":5,"psram_min_free":6},)"
        R"("screen":{"kind":"subpage","subpage_slot":4,"width":480,"height":480,"rotation":180},)"
        R"("home_page":1,"home_pages":1,)"
        R"("modal":{"kind":"now_playing","open":true,"nested_menu":false},"now_playing_open":true,)"
        R"("display":{"mode":"active","target":"clock","source":"idle_timer","lvgl_paused":false,)"
        R"("inactive_ms":1234},)"
        R"("touch":{"busy":true,"last":7,"done":6,"queued":1,"long_press_ms":3000},)"
        R"("ext":{"sheets":{"open":"calculator"}}})");

  StateSnapshot home;
  home.screen_kind = "home";
  home.home_page = 2;
  home.home_pages = 3;
  const std::string json = render_state_json(home);
  CHECK(json.find("\"screen\":{\"kind\":\"home\",\"subpage_slot\":null,") != std::string::npos);
  CHECK(json.find("},\"home_page\":2,\"home_pages\":3,\"modal\":") != std::string::npos);
  CHECK(json.find("\"ext\":{}}") != std::string::npos);
}

int main() {
  test_visible_to_native();
  test_render_visible_rows();
  test_parse_integer();
  test_json_requests();
  test_form_requests();
  test_player_tap();
  test_player_slow_loop_still_delivers();
  test_player_without_reads_times_out();
  test_player_paused_display();
  test_player_swipe();
  test_player_queue();
  test_sheet_commands();
  test_json_output();
  if (failures != 0) {
    std::cerr << failures << " debug remote check(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "debug remote tests passed\n";
  return EXIT_SUCCESS;
}
