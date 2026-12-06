#!/usr/bin/env python3
"""Exercise the clock-bar time add-ons: seconds and the 12-hour AM/PM suffix.

Compiles the production formatter, the production label writer and the
production YAML lambdas (the per-second trigger and the shared refresh script)
with only LVGL and the panel state stubbed.
"""
import argparse
from pathlib import Path
import subprocess
import tempfile
import yaml

parser = argparse.ArgumentParser()
parser.add_argument('--root', type=Path, default=Path(__file__).resolve().parents[2])
root = parser.parse_args().root


class Loader(yaml.SafeLoader):
    pass


Loader.add_constructor('!lambda', lambda loader, node: loader.construct_scalar(node))


def load(path):
    return yaml.load((root / path).read_text(), Loader)


def compile_and_run(name, source):
    with tempfile.TemporaryDirectory(prefix=name) as directory:
        cpp = Path(directory) / 'test.cpp'
        cpp.write_text(source)
        for optimisation in ('-O0', '-O2'):
            binary = Path(directory) / ('test' + optimisation)
            subprocess.run(['c++', '-std=c++17', optimisation, '-Wall', '-Wextra', '-Werror',
                            '-I', str(root / 'components/espdesktop'), str(cpp), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


header = (root / 'components/espdesktop/clock_bar.h').read_text()
formatters = header[header.index('inline void format_clock_time_without_suffix'):header.index('inline const char *clock_month_name')]
label_writer = header[header.index('inline bool clock_bar_update_time_label'):header.index('inline void apply_clock_bar_fixed_layout')]

# ── Formatter ────────────────────────────────────────────────────────────────
format_source = r'''
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
''' + formatters + r'''
static std::string bar(int hour, int minute, int second, bool use_12h, bool seconds, bool am_pm) {
  char buf[CLOCK_BAR_TIME_TEXT_SIZE];
  memset(buf, '#', sizeof(buf));
  format_clock_bar_time(buf, sizeof(buf), hour, minute, second, use_12h, seconds, am_pm);
  return buf;
}
static std::string stock(int hour, int minute, bool use_12h) {
  char buf[8];
  format_clock_time_without_suffix(buf, sizeof(buf), hour, minute, use_12h);
  return buf;
}
int main() {
  // The longest text fits the shared buffer size.
  assert(strlen("12:34:56 PM") + 1 <= CLOCK_BAR_TIME_TEXT_SIZE);

  // Both add-ons off: exactly the stock text, for every minute of the day.
  for (int hour = 0; hour < 24; hour++) {
    for (int minute = 0; minute < 60; minute++) {
      for (bool use_12h : {false, true}) {
        assert(bar(hour, minute, 59, use_12h, false, false) == stock(hour, minute, use_12h));
      }
      // The suffix never appears in 24-hour format.
      assert(bar(hour, minute, 59, false, false, true) == stock(hour, minute, false));
    }
  }

  // 24-hour format.
  assert(bar(14, 34, 7, false, false, false) == "14:34");
  assert(bar(14, 34, 7, false, true, false) == "14:34:07");
  assert(bar(14, 34, 7, false, true, true) == "14:34:07");
  assert(bar(0, 0, 0, false, true, false) == "00:00:00");
  assert(bar(12, 0, 0, false, true, false) == "12:00:00");
  assert(bar(23, 59, 59, false, true, true) == "23:59:59");
  assert(bar(9, 5, 3, false, true, false) == "09:05:03");

  // 12-hour format.
  assert(bar(14, 34, 7, true, false, false) == "2:34");
  assert(bar(14, 34, 7, true, true, false) == "2:34:07");
  assert(bar(14, 34, 7, true, false, true) == "2:34 PM");
  assert(bar(14, 34, 7, true, true, true) == "2:34:07 PM");
  assert(bar(2, 34, 7, true, false, true) == "2:34 AM");
  assert(bar(2, 34, 7, true, true, true) == "2:34:07 AM");

  // Midnight and noon.
  assert(bar(0, 0, 0, true, false, true) == "12:00 AM");
  assert(bar(0, 0, 0, true, true, true) == "12:00:00 AM");
  assert(bar(0, 0, 0, true, true, false) == "12:00:00");
  assert(bar(12, 0, 0, true, false, true) == "12:00 PM");
  assert(bar(12, 0, 0, true, true, true) == "12:00:00 PM");
  assert(bar(11, 59, 59, true, true, true) == "11:59:59 AM");
  assert(bar(23, 59, 59, true, true, true) == "11:59:59 PM");
  assert(bar(12, 34, 56, true, true, true) == "12:34:56 PM");

  // Tiny buffers are always terminated and never overrun.
  for (size_t size = 1; size <= CLOCK_BAR_TIME_TEXT_SIZE; size++) {
    char buf[CLOCK_BAR_TIME_TEXT_SIZE + 1];
    memset(buf, '#', sizeof(buf));
    format_clock_bar_time(buf, size, 12, 34, 56, true, true, true);
    const std::string expected = std::string("12:34:56 PM").substr(0, size - 1);
    assert(expected == buf);
    for (size_t i = size; i < sizeof(buf); i++) assert(buf[i] == '#');
    memset(buf, '#', sizeof(buf));
    format_clock_bar_time(buf, size, 23, 59, 59, false, true, false);
    assert(std::string("23:59:59").substr(0, size - 1) == buf);
    for (size_t i = size; i < sizeof(buf); i++) assert(buf[i] == '#');
  }
  char untouched[4] = {'#', '#', '#', '#'};
  format_clock_bar_time(untouched, 0, 12, 34, 56, true, true, true);
  assert(untouched[0] == '#');
  format_clock_bar_time(nullptr, 16, 12, 34, 56, true, true, true);
}
'''
compile_and_run('clock-bar-time-format-', format_source)
print('Clock-bar time format checks passed.')

# ── YAML wiring ──────────────────────────────────────────────────────────────
time = load('common/addon/time.yaml')
backlight = load('common/addon/backlight.yaml')
display = load('common/config/display.yaml')
scripts = {s['id']: s for s in time['script']}
events = time['time'][0]['on_time']

# The minute update is unchanged; the seconds path is separate and never runs
# the heavy time_update script.
minute_event = next(e for e in events if e.get('seconds') == 0)
assert minute_event['minutes'] == '*' and {'script.execute': 'time_update'} in minute_event['then']
second_events = [e for e in events if e.get('seconds') == '*']
assert len(second_events) == 1 and set(second_events[0]) == {'seconds', 'then'}
assert len(second_events[0]['then']) == 1, 'The seconds path must stay a single lambda'
tick = second_events[0]['then'][0]['lambda']
tick_code = '\n'.join(line for line in tick.splitlines() if not line.strip().startswith('//'))
assert 'time_update' not in tick_code and 'clock_bar_apply' not in tick_code
assert tick_code.count('.execute()') == 1 and 'id(clock_bar_time_refresh).execute();' in tick_code
assert tick.lstrip().startswith('if (!id(clock_bar_seconds_enabled).state) return;')
# Fork add-ons: no tick under a full-screen sheet (the Spotify pop-up, the sheets).
assert tick_code.count('if (control_modal_covers_clock_bar()) return;') == 1

refresh_script = scripts['clock_bar_time_refresh']['then']
assert len(refresh_script) == 1
refresh = refresh_script[0]['lambda']
assert {'script.execute': 'clock_bar_time_refresh'} in scripts['time_update']['then']
assert 'lvgl.label.update' not in str(scripts['time_update']), 'One writer for the clock-bar time'

# The screensaver clock keeps the stock formatter: its font has no AM/PM glyphs.
screensaver = str({s['id']: s for s in backlight['script']}['clock_screensaver_update_time'])
assert 'format_clock_time_without_suffix' in screensaver
assert 'format_clock_bar_time' not in screensaver and 'clock_bar_update_time_label' not in screensaver

# Both switches are off by default, saved as panel settings and refresh at once.
switches = {s['id']: s for s in display['switch']}
for switch_id, setting in (('clock_bar_seconds_enabled', 'SCREEN_CLOCK_BAR_SECONDS'),
                           ('clock_bar_am_pm_enabled', 'SCREEN_CLOCK_BAR_AM_PM')):
    switch = switches[switch_id]
    assert switch['internal'] is True and switch['optimistic'] is False
    assert f'ScalarSetting::{setting}, "1"' in switch['turn_on_action'][0]['lambda']
    assert f'ScalarSetting::{setting}, "0"' in switch['turn_off_action'][0]['lambda']
    for trigger in ('on_turn_on', 'on_turn_off'):
        assert switch[trigger] == [{'script.execute': 'clock_bar_apply'},
                                   {'script.execute': 'clock_bar_time_refresh'}]
    assert f'Setting::{setting}, [](std::string_view value)' in str(display['esphome']['on_boot'])

wiring_source = r'''
#include "display_mode_controller.h"
#include "redraw_stats.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
using espdesktop::DisplayMode;
constexpr int LV_OBJ_FLAG_HIDDEN = 1;
struct lv_obj_t { std::string text = "--:--"; int writes = 0; bool hidden = false; };
const char *lv_label_get_text(lv_obj_t *label) { return label->text.c_str(); }
void lv_label_set_text(lv_obj_t *label, const char *text) { label->text = text; ++label->writes; }
bool lv_obj_has_flag(lv_obj_t *label, int) { return label->hidden; }
''' + formatters + label_writer + r'''
struct Time { int hour = 14, minute = 34, second = 7; bool valid = true;
  bool is_valid() const { return valid; } };
struct Clock { Time value; Time now() const { return value; } } panel_time;
lv_obj_t label;
lv_obj_t *display_time = &label;
struct Switch { bool state = false; };
Switch clock_bar_enabled{true}, clock_bar_time_enabled{true};
Switch clock_bar_seconds_enabled, clock_bar_am_pm_enabled;
bool clock_format_12h = false;
struct Page { lv_obj_t *obj; };
lv_obj_t home_screen, other_screen;
Page main_page_value{&home_screen};
Page *main_page = &main_page_value;
lv_obj_t *active_screen = &home_screen;
lv_obj_t *lv_scr_act() { return active_screen; }
int subpage_slot = 0;
int navigation_active_subpage_slot() { return subpage_slot; }
// Fork add-on (several home pages): stands in for the clock_bar.h test.
bool clock_bar_home_screen_active(lv_obj_t *main) { return lv_scr_act() == main && subpage_slot == 0; }
std::string left_title;
const std::string &clock_bar_left_title() { return left_title; }
bool sheet_covers_bar = false;
bool control_modal_covers_clock_bar() { return sheet_covers_bar; }
struct ClockBarVisibility { bool reserve_space = false; bool visible = false; };
// Same display-mode rule as the production resolver.
ClockBarVisibility clock_bar_resolve_visibility(bool enabled, lv_obj_t *, DisplayMode mode, bool schedule_inactive) {
  ClockBarVisibility result;
  result.reserve_space = enabled && !schedule_inactive;
  result.visible = result.reserve_space && (mode == DisplayMode::ACTIVE || mode == DisplayMode::DIMMED);
  return result;
}
struct App {
  DisplayMode mode = DisplayMode::ACTIVE;
  bool schedule_inactive = false;
  App &display() { return *this; }
  DisplayMode target_mode() const { return mode; }
  bool target_schedule_inactive() const { return schedule_inactive; }
} espdesktop_app;
#define id(x) x
int refreshes = 0;
void refresh() {
  ++refreshes;
''' + refresh + r'''
}
struct Script { void execute() { refresh(); } } clock_bar_time_refresh;
void tick() {
''' + tick + r'''
}
int main() {
  const auto second = [](int value) { panel_time.value.second = value; tick(); };

  // Seconds off: the per-second path does nothing at all.
  tick();
  assert(refreshes == 0 && label.writes == 0);

  // The minute update (and both switches) write through the same script.
  refresh();
  assert(label.text == "14:34" && label.writes == 1);
  refresh();
  assert(label.writes == 1); // Unchanged text is not written again.

  // Seconds on: one write per second, none when the text is the same.
  clock_bar_seconds_enabled.state = true;
  refresh(); // The switch refreshes the label at once.
  assert(label.text == "14:34:07" && label.writes == 2);
  tick();
  assert(label.writes == 2);
  second(8);
  assert(label.text == "14:34:08" && label.writes == 3);
  second(8);
  assert(label.writes == 3);

  // 12-hour format and the suffix.
  clock_format_12h = true;
  second(9);
  assert(label.text == "2:34:09");
  clock_bar_am_pm_enabled.state = true;
  refresh();
  assert(label.text == "2:34:09 PM");
  clock_format_12h = false;
  second(10);
  assert(label.text == "14:34:10"); // No suffix in 24-hour format.
  clock_bar_seconds_enabled.state = false;
  clock_format_12h = true;
  refresh();
  assert(label.text == "2:34 PM");
  clock_bar_am_pm_enabled.state = false;
  clock_format_12h = false;
  clock_bar_seconds_enabled.state = true;
  second(11);
  assert(label.text == "14:34:11");

  // Nothing is touched while the time label is not on screen.
  int writes = label.writes;
  int runs = refreshes;
  const auto skipped = [&](int value) {
    second(value);
    assert(label.writes == writes && refreshes == runs);
  };
  panel_time.value.valid = false; skipped(12); panel_time.value.valid = true;
  clock_bar_enabled.state = false; skipped(13); clock_bar_enabled.state = true;
  clock_bar_time_enabled.state = false; skipped(14); clock_bar_time_enabled.state = true;
  active_screen = &other_screen; skipped(15); active_screen = &home_screen;
  subpage_slot = 2; skipped(16); subpage_slot = 0;
  left_title = "Spotify"; skipped(17); left_title.clear();
  label.hidden = true; skipped(18); label.hidden = false;
  // A full-screen sheet covers the bar: no tick, however long it stays.
  sheet_covers_bar = true;
  for (int value = 30; value < 40; value++) skipped(value);
  sheet_covers_bar = false;
  espdesktop_app.schedule_inactive = true; skipped(19); espdesktop_app.schedule_inactive = false;
  for (auto mode : {DisplayMode::CLOCK, DisplayMode::DISPLAY_OFF, DisplayMode::SETUP_DIMMED}) {
    espdesktop_app.mode = mode;
    skipped(20);
  }
  espdesktop_app.mode = DisplayMode::ACTIVE;
  second(21);
  assert(label.text == "14:34:21" && label.writes == writes + 1);

  // The dimmed screensaver keeps the bar but drops the seconds: one write on
  // the way in, then one per minute instead of one per second.
  espdesktop_app.mode = DisplayMode::DIMMED;
  second(22);
  assert(label.text == "14:34");
  writes = label.writes;
  for (int value = 23; value < 60; value++) second(value);
  assert(label.writes == writes);
  panel_time.value.minute = 35;
  second(0);
  assert(label.text == "14:35" && label.writes == writes + 1);
  espdesktop_app.mode = DisplayMode::ACTIVE;
  second(1);
  assert(label.text == "14:35:01");

  // An invalid time shows the stock placeholder through the shared script.
  panel_time.value.valid = false;
  refresh();
  assert(label.text == "--:--");
}
'''
compile_and_run('clock-bar-time-wiring-', wiring_source)
print('Clock-bar seconds tick, AM/PM suffix, visibility and screensaver wiring checks passed.')
