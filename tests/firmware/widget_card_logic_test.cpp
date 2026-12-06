// Host tests for the widget card type (fork add-on, phase P4E): the kind
// table, the option normalisation shared with the web editor, the progress
// line maths and the rounded cover picture of the now-playing widget.

#include <cstdint>
#include <cstring>
#include <iostream>
#include <set>
#include <string>
#include <vector>

#include "widget_card_logic.h"

using namespace espdesktop::widgets;

static int failures = 0;

#define CHECK(condition)                                                        \
  do {                                                                          \
    if (!(condition)) {                                                         \
      std::cerr << __FILE__ << ":" << __LINE__ << ": " #condition "\n";         \
      ++failures;                                                               \
    }                                                                           \
  } while (false)

static void test_kind_table() {
  const KindInfo *table = kind_table();
  std::set<std::string> names;
  for (size_t i = 0; i < KIND_COUNT; ++i) {
    names.insert(table[i].name);
    CHECK(static_cast<size_t>(table[i].kind) == i);
    CHECK(std::strlen(table[i].label) > 0 && std::strlen(table[i].icon_name) > 0);
  }
  // Every kind of the contract, once.
  CHECK(names == (std::set<std::string>{"now_playing", "tools", "clock", "clock_analog", "weather", "date",
                                        "performance", "settings", "timer"}));
  CHECK(kind_info("tools").kind == Kind::TOOLS && kind_info("tools").built);
  CHECK(kind_info("now_playing").built);
  CHECK(kind_info("timer").kind == Kind::TIMER && kind_info("timer").built);
  CHECK(!kind_info("clock").built && !kind_info("settings").built);
  // Unknown or missing: the default.
  CHECK(kind_info("").kind == Kind::NOW_PLAYING);
  CHECK(kind_info("radio").kind == Kind::NOW_PLAYING);
  CHECK(known_kind("weather") && !known_kind("Weather"));
}

static void test_options() {
  CHECK(option_raw("widget_kind=tools,widget_app=linux.spotify", "widget_app") == "linux.spotify");
  CHECK(option_raw("widget_kind=tools", "widget_app").empty());
  CHECK(option_raw("x_widget_kind=a,widget_kind=b", "widget_kind") == "b");
  CHECK(option_flag("widget_seconds,widget_kind=clock", "widget_seconds"));
  CHECK(!option_flag("widget_secondsx", "widget_seconds"));
  CHECK(normalize_options("") == "widget_kind=now_playing");
  CHECK(normalize_options("widget_kind=radio") == "widget_kind=now_playing");
  CHECK(normalize_options("widget_app=linux.spotify,widget_kind=now_playing") ==
        "widget_kind=now_playing,widget_app=linux.spotify");
  CHECK(normalize_options("widget_no_date,bogus=1,widget_seconds,widget_kind=clock") ==
        "widget_kind=clock,widget_seconds,widget_no_date");
  CHECK(normalize_options("widget_app=,widget_kind=tools") == "widget_kind=tools");
  // Idempotent.
  const std::string once = normalize_options("widget_am_pm,widget_kind=clock,widget_app=a%2Cb");
  CHECK(normalize_options(once) == once);
}

static void test_now_playing_helpers() {
  CHECK(std::string(status_line(true)) == "SPOTIFY \xC2\xB7 PLAYING");
  CHECK(std::string(status_line(false)) == "SPOTIFY \xC2\xB7 PAUSED");
  CHECK(progress_width(0, 200000, 156) == 0);
  CHECK(progress_width(100000, 200000, 156) == 78);
  CHECK(progress_width(250000, 200000, 156) == 156);
  CHECK(progress_width(5000, 0, 156) == 0);
  CHECK(progress_width(5000, 200000, 0) == 0);
  // Five seconds of a three-minute song move a 156 px line by about 4 px:
  // one update every 5 s is enough.
  CHECK(progress_width(65000, 180000, 156) - progress_width(60000, 180000, 156) <= 5);
  CHECK(mix(0x000000, 0xFFFFFF, 255) == 0xFFFFFF);
  CHECK(mix(0x123A25, 0xFFFFFF, 0) == 0x123A25);
  CHECK(mix(0x000000, 0xFFFFFF, 128) == 0x808080);
}

static void test_timer_text() {
  CHECK(format_time_left(0) == "0:00");
  CHECK(format_time_left(59) == "0:59");
  CHECK(format_time_left(60) == "1:00");
  CHECK(format_time_left(299) == "4:59");
  CHECK(format_time_left(25 * 60) == "25:00");
  CHECK(format_time_left(3600) == "1:00:00");
  CHECK(format_time_left(9 * 3600 + 59 * 60) == "9:59:00");
  CHECK(timer_card_text(TimerPhase::IDLE, 300, "") == "Timer");
  CHECK(timer_card_text(TimerPhase::IDLE, 300, "Tea") == "Tea");
  CHECK(timer_card_text(TimerPhase::RUNNING, 299, "Tea") == "4:59");
  CHECK(timer_card_text(TimerPhase::PAUSED, 61, "") == "1:01");
  CHECK(timer_card_text(TimerPhase::FINISHED, 0, "Tea") == "Done");
  CHECK(normalize_options("widget_kind=timer,widget_seconds") == "widget_kind=timer,widget_seconds");
}

static void test_rounded_cover() {
  // A uniform red 120 x 120 thumbnail (RGB565 little endian 0xF800).
  std::vector<uint8_t> thumb(120 * 120 * 2);
  for (size_t i = 0; i < thumb.size(); i += 2) {
    thumb[i] = 0x00;
    thumb[i + 1] = 0xF8;
  }
  const int side = 104;
  std::vector<uint8_t> out(side * side * 2, 0xAA);
  CHECK(rounded_cover(thumb.data(), 120, false, side, 18, 0x123A25, out.data()));
  const auto pixel = [&](int x, int y) {
    return static_cast<uint16_t>(out[(y * side + x) * 2] | (out[(y * side + x) * 2 + 1] << 8));
  };
  CHECK(pixel(52, 52) == 0xF800);   // inside: the cover
  CHECK(pixel(0, 52) == 0xF800);    // edge, not a corner
  const uint16_t corner = pixel(0, 0);
  const uint16_t green = static_cast<uint16_t>(((0x12 * 31 + 127) / 255) << 11 | ((0x3A * 63 + 127) / 255) << 5 |
                                               ((0x25 * 31 + 127) / 255));
  CHECK(corner == green);           // outside the round corner: the card colour
  CHECK(pixel(side - 1, side - 1) == green);
  // Big-endian input gives the same picture.
  std::vector<uint8_t> swapped(thumb);
  for (size_t i = 0; i < swapped.size(); i += 2) std::swap(swapped[i], swapped[i + 1]);
  std::vector<uint8_t> out2(out.size());
  CHECK(rounded_cover(swapped.data(), 120, true, side, 18, 0x123A25, out2.data()));
  CHECK(out == out2);
  // Every size up to the thumbnail, no larger.
  std::vector<uint8_t> small(88 * 88 * 2);
  CHECK(rounded_cover(thumb.data(), 120, false, 88, 14, 0, small.data()));
  std::vector<uint8_t> big(130 * 130 * 2);
  CHECK(!rounded_cover(thumb.data(), 120, false, 130, 14, 0, big.data()));
  CHECK(!rounded_cover(nullptr, 120, false, 88, 14, 0, small.data()));
}

int main() {
  test_kind_table();
  test_options();
  test_now_playing_helpers();
  test_timer_text();
  test_rounded_cover();
  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "widget_card_logic_test passed\n";
  return 0;
}
