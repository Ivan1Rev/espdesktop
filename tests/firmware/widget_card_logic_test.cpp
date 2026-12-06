// Host tests for the widget card type (fork add-on, phase P4E): the kind
// table, the option normalisation shared with the web editor, the progress
// line maths and the rounded cover picture of the now-playing widget.

#include <algorithm>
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
                                        "performance", "settings", "timer", "layouts"}));
  // Phase P9: the layouts widget opens the saved layouts sheet.
  CHECK(kind_info("layouts").kind == Kind::LAYOUTS && kind_info("layouts").built);
  CHECK(kind_info("tools").kind == Kind::TOOLS && kind_info("tools").built);
  CHECK(kind_info("now_playing").built);
  CHECK(kind_info("timer").kind == Kind::TIMER && kind_info("timer").built);
  CHECK(kind_info("settings").built);
  // Phase P7: the performance widget, which opens the "This PC" sheet.
  CHECK(kind_info("performance").kind == Kind::PERFORMANCE && kind_info("performance").built);
  CHECK(opens_performance(Kind::PERFORMANCE) && !opens_performance(Kind::DATE) && !opens_calendar(Kind::PERFORMANCE));
  // Phase P3: the weather widget, which opens the weather sheet (not the calendar).
  CHECK(kind_info("weather").kind == Kind::WEATHER && kind_info("weather").built);
  CHECK(opens_weather(Kind::WEATHER) && !opens_weather(Kind::DATE) && !opens_calendar(Kind::WEATHER));
  // Phase P1b.
  CHECK(kind_info("clock").built && kind_info("clock_analog").built && kind_info("date").built);
  CHECK(opens_calendar(Kind::CLOCK) && opens_calendar(Kind::CLOCK_ANALOG) && opens_calendar(Kind::DATE));
  CHECK(!opens_calendar(Kind::TOOLS) && !opens_calendar(Kind::TIMER) && !opens_calendar(Kind::NOW_PLAYING));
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
  // Phase N15: the Music widget's album-cover face and the weather details.
  CHECK(normalize_options("widget_details,widget_cover,widget_kind=now_playing") ==
        "widget_kind=now_playing,widget_cover,widget_details");
  // Idempotent.
  const std::string once = normalize_options("widget_am_pm,widget_kind=clock,widget_app=a%2Cb");
  CHECK(normalize_options(once) == once);
}

static void test_now_playing_helpers() {
  CHECK(std::string(status_line(true)) == "SPOTIFY \xC2\xB7 PLAYING");
  CHECK(std::string(status_line(false)) == "SPOTIFY \xC2\xB7 PAUSED");
  // Phase N15: the source's name in the status font's letters.
  CHECK(music_status_line("SoundCloud", true) == "SOUNDCLOUD \xC2\xB7 PLAYING");
  CHECK(music_status_line("YouTube Music", false) == "YOUTUBE MUSIC \xC2\xB7 PAUSED");
  CHECK(music_status_line("", true) == "MUSIC \xC2\xB7 PLAYING");
  CHECK(music_status_line("\xD7\xA9\xD7\x9C", true) == "MUSIC \xC2\xB7 PLAYING");
  CHECK(music_status_line("Tidal-Hi.Fi ", true) == "TIDAL HI FI \xC2\xB7 PLAYING");
  CHECK(music_status_line("A very long player name indeed", true).size() <= 14 + 12);
  {
    // The icon: corners blend into the card, the middle is the gradient.
    std::vector<uint8_t> px(40 * 40 * 2);
    CHECK(music_icon(40, 8, 0x000000, px.data()));
    const auto at = [&](int x, int y) { return static_cast<uint16_t>(px[(y * 40 + x) * 2] | px[(y * 40 + x) * 2 + 1] << 8); };
    CHECK(at(0, 0) == 0);                       // outside the rounded corner: the card colour
    CHECK(((at(20, 2) >> 11) & 0x1F) >= 28);    // top: light red-pink
    CHECK(((at(20, 37) >> 5) & 0x3F) < ((at(20, 2) >> 5) & 0x3F));  // darker towards the bottom
    CHECK(!music_icon(0, 8, 0, px.data()));
    CHECK(!music_icon(40, 8, 0, nullptr));
  }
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

static void test_clock_text() {
  auto parts = clock_parts(14, 34, 7, false, false);
  CHECK(std::string(parts.main) == "14:34" && std::string(parts.seconds) == ":07" && std::string(parts.suffix).empty());
  parts = clock_parts(14, 34, 7, true, true);
  CHECK(std::string(parts.main) == "2:34" && std::string(parts.suffix) == "PM");
  parts = clock_parts(0, 5, 59, true, true);
  CHECK(std::string(parts.main) == "12:05" && std::string(parts.suffix) == "AM" && std::string(parts.seconds) == ":59");
  parts = clock_parts(12, 0, 0, true, true);
  CHECK(std::string(parts.main) == "12:00" && std::string(parts.suffix) == "PM");
  parts = clock_parts(11, 59, 0, true, false);  // 12-hour panel, no suffix wanted
  CHECK(std::string(parts.main) == "11:59" && std::string(parts.suffix).empty());
  parts = clock_parts(9, 5, 0, false, true);  // suffix only exists in 12-hour time
  CHECK(std::string(parts.main) == "09:05" && std::string(parts.suffix).empty());
  CHECK(clock_uses_12h(false, true) && clock_uses_12h(true, false) && !clock_uses_12h(false, false));
  // 2 December 2026 is a Wednesday (tm_wday 3, tm_mon 11).
  CHECK(long_date(3, 2, 11) == "Wednesday 2 December");
  CHECK(short_date(3, 2, 11) == "Wed 2 Dec");
  CHECK(std::string(weekday_caps(3)) == "WED");
  CHECK(month_year(11, 2026) == "December 2026");
  CHECK(std::string(weekday_name(0)) == "Sunday" && std::string(weekday_name(6)) == "Saturday");
  CHECK(std::string(month_name(0)) == "January" && std::string(month_short(8)) == "Sep");
}

static void test_clock_layout() {
  // Roughly the panel's fonts: 60 px (digits 43 high), 40 px, 34 px.
  ClockTier tiers[3];
  tiers[0] = {true, 150, 43, 46, 25, 36, 80, 17, 13};
  tiers[1] = {true, 100, 29, 31, 16, 28, 80, 17, 9};
  tiers[2] = {true, 85, 25, 26, 13, 24, 80, 17, 8};
  // Wide card (282 x 116 inside its padding), seconds + AM/PM + date: the
  // 60 px time on one line (mock-up 02).
  ClockChoice c = choose_clock_layout(tiers, 3, 282, 116, 46, true, true, true);
  CHECK(c.tier == 0 && c.arrangement == ClockArrangement::INLINE);
  // One column (126 x 116): the 60 px time is too wide; 40 px, the seconds
  // and AM/PM under it.
  c = choose_clock_layout(tiers, 3, 126, 116, 46, true, true, true);
  CHECK(c.tier == 1 && c.arrangement == ClockArrangement::STACKED);
  // One column, no seconds or suffix: 40 px on one line.
  c = choose_clock_layout(tiers, 3, 126, 116, 46, false, false, true);
  CHECK(c.tier == 1 && c.arrangement == ClockArrangement::INLINE);
  // The height cap keeps a big font out of a short card.
  c = choose_clock_layout(tiers, 3, 282, 116, 30, false, false, true);
  CHECK(c.tier == 1);
  // Unavailable tiers are skipped; nothing fits: -1.
  tiers[0].available = false;
  c = choose_clock_layout(tiers, 3, 282, 116, 46, false, false, false);
  CHECK(c.tier == 1);
  c = choose_clock_layout(tiers, 3, 40, 20, 46, true, true, true);
  CHECK(c.tier == -1);
  CHECK(clock_block_height(tiers[1], ClockArrangement::STACKED, true, false, true) == 29 + 9 + 16 + 9 + 17);
  CHECK(clock_block_height(tiers[1], ClockArrangement::INLINE, true, true, false) == 29);
}

static void test_hands() {
  CHECK(hour_hand_angle(3, 0) == 900 && hour_hand_angle(15, 30) == 1050 && hour_hand_angle(0, 0) == 0);
  CHECK(minute_hand_angle(15) == 900 && second_hand_angle(45) == 2700);
  // 12 o'clock points up, 3 o'clock right.
  HandGeometry g = hand_geometry(50, 50, 0, 40, 0, 4);
  CHECK(g.x2 == 50 && g.y2 == 10 && g.x1 == 50 && g.y1 == 50);
  CHECK(g.left == 46 && g.right == 54 && g.top == 6 && g.bottom == 54);
  g = hand_geometry(50, 50, 900, 40, 10, 2);
  CHECK(g.x2 == 90 && g.y2 == 50 && g.x1 == 40 && g.y1 == 50);
  // The box always holds both ends with the caps.
  for (int32_t angle = 0; angle < 3600; angle += 60) {
    g = hand_geometry(60, 60, angle, 45, 8, 3);
    CHECK(g.left <= std::min(g.x1, g.x2) - 1 && g.right >= std::max(g.x1, g.x2) + 1);
    CHECK(g.top <= std::min(g.y1, g.y2) - 1 && g.bottom >= std::max(g.y1, g.y2) + 1);
    // A second hand's box is small: never more than the hand's length square.
    CHECK(g.right - g.left <= 45 + 8 + 6 && g.bottom - g.top <= 45 + 8 + 6);
  }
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
  test_clock_text();
  test_clock_layout();
  test_hands();
  test_rounded_cover();
  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "widget_card_logic_test passed\n";
  return 0;
}
