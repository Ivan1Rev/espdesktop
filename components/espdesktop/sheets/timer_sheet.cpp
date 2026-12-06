#include "timer_sheet.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include "sheet_ui.h"
#include "timer_logic.h"
#include "esphome/components/espdesktop/sheets_api.h"
#include "tools_sheet.h"

#include "esphome/core/hal.h"

namespace espdesktop::sheets {
namespace {

using timer::CountdownState;

// There is no mock-up for this sheet; it follows the calculator's.
//   y  16..52   chips "Timer" / "Stopwatch" in the top row
//   y 118..196  the time in the 110 px number font (label box from y 94)
//   y 216       one status line
//   y 293..337  - [1 min] [5 min] [10 min] [25 min] +   (timer only)
//   y 396..456  Reset | Start / Pause / Resume, or Dismiss
constexpr int32_t CHIP_GAP = 8;
constexpr int32_t DIGITS_TOP = 94;
constexpr int32_t HEADLINE_CENTER_Y = 157;
constexpr int32_t STATUS_Y = 216;
constexpr int32_t ADJUST_CENTER_Y = 315;
constexpr int32_t PRESET_GAP = 6;
constexpr int32_t ADJUST_GAP = 10;
constexpr int32_t BUTTON_Y = 396;
constexpr int32_t BUTTON_HEIGHT = 60;
constexpr int32_t BUTTON_WIDTH = 216;
constexpr int32_t BUTTON_GAP = 8;
constexpr int32_t DISMISS_WIDTH = 280;
constexpr int32_t TEXT_MARGIN = 20;
constexpr size_t MAX_CELLS = 8;  // "99:59:59"
constexpr uint32_t TICK_MARGIN_MS = 20;
constexpr uint32_t IDLE_TICK_MS = 500;

constexpr const char *const PRESET_LABELS[timer::PRESET_COUNT] = {"1 min", "5 min", "10 min", "25 min"};

enum class View : uint8_t { TIMER, STOPWATCH };

// Widgets: all nullptr while the sheet is not on screen.
struct Ui {
  lv_obj_t *root{nullptr};
  lv_obj_t *view_chips[2]{};
  // The time, one label per character: a second that passes redraws one
  // digit, not the whole line.
  lv_obj_t *cells[MAX_CELLS]{};
  char shown[MAX_CELLS + 1]{};
  int32_t digit_width{0};
  int32_t colon_width{0};
  int32_t digits_height{0};
  lv_obj_t *headline{nullptr};  // "Time's up"
  lv_obj_t *status{nullptr};
  lv_obj_t *minus{nullptr};
  lv_obj_t *plus{nullptr};
  lv_obj_t *presets[timer::PRESET_COUNT]{};
  lv_obj_t *reset{nullptr};
  lv_obj_t *primary{nullptr};
  lv_obj_t *primary_label{nullptr};
  lv_obj_t *dismiss{nullptr};
};

struct TimerSheet {
  // Model: survives closing the sheet and keeps counting.
  timer::Countdown countdown{};
  timer::Stopwatch stopwatch{};
  View view{View::TIMER};
  // The countdown's end opened the sheet over something else: Dismiss then
  // also leaves it.
  bool opened_by_alert{false};
  SheetId id{NO_SHEET};
  Ui ui{};
};

TimerSheet &sheet() {
  static TimerSheet instance;
  return instance;
}

// Writes the big time. While the shape of the text (where the colons are)
// stays the same, only the characters that changed are touched.
void show_time(Ui &ui, const char *text) {
  const size_t length = std::min(std::strlen(text), MAX_CELLS);
  bool same_shape = std::strlen(ui.shown) == length;
  for (size_t i = 0; same_shape && i < length; ++i) same_shape = (text[i] == ':') == (ui.shown[i] == ':');
  if (!same_shape) {
    int32_t total = 0;
    for (size_t i = 0; i < length; ++i) total += text[i] == ':' ? ui.colon_width : ui.digit_width;
    int32_t x = (SHEET_SIDE - total) / 2;
    for (size_t i = 0; i < MAX_CELLS; ++i) {
      if (i < length) {
        const int32_t width = text[i] == ':' ? ui.colon_width : ui.digit_width;
        place(ui.cells[i], x, DIGITS_TOP, width, ui.digits_height);
        x += width;
      }
      set_hidden(ui.cells[i], i >= length);
    }
  }
  for (size_t i = 0; i < length; ++i) {
    if (same_shape && text[i] == ui.shown[i]) continue;
    const char character[2] = {text[i], '\0'};
    set_text(ui.cells[i], character);
  }
  std::memcpy(ui.shown, text, length);
  ui.shown[length] = '\0';
}

// Brings every widget in line with the model. Each setter writes only when
// its value differs, so this is safe to call on every tick.
void render(TimerSheet &s) {
  Ui &ui = s.ui;
  if (!ui.root) return;
  const bool timer_view = s.view == View::TIMER;
  const CountdownState state = s.countdown.state();
  const bool finished = timer_view && state == CountdownState::FINISHED;
  const bool stopwatch_used = s.stopwatch.running() || s.stopwatch.elapsed_ms() > 0;

  set_checked(ui.view_chips[0], timer_view);
  set_checked(ui.view_chips[1], !timer_view);

  char time_text[16] = "";
  if (!finished) {
    timer::format_clock(timer_view ? s.countdown.displayed_seconds() : s.stopwatch.displayed_seconds(), time_text,
                        sizeof(time_text));
  }
  show_time(ui, time_text);
  set_hidden(ui.headline, !finished);

  char status[40] = "";
  if (finished) {
    char duration[24];
    timer::format_duration(s.countdown.duration_ms(), duration, sizeof(duration));
    std::snprintf(status, sizeof(status), "%s timer", duration);
  } else if (timer_view ? state == CountdownState::PAUSED : (stopwatch_used && !s.stopwatch.running())) {
    std::snprintf(status, sizeof(status), "Paused");
  }
  set_text(ui.status, status);

  const bool adjustable = timer_view && !finished;
  set_hidden(ui.minus, !adjustable);
  set_hidden(ui.plus, !adjustable);
  set_enabled(ui.minus, s.countdown.can_remove_minute());
  set_enabled(ui.plus, s.countdown.can_add_minute());
  const int active_preset = timer::preset_index(s.countdown.duration_ms());
  for (size_t i = 0; i < timer::PRESET_COUNT; ++i) {
    set_hidden(ui.presets[i], !adjustable);
    set_checked(ui.presets[i], static_cast<int>(i) == active_preset);
    // A preset would throw a running countdown away.
    set_enabled(ui.presets[i], state != CountdownState::RUNNING);
  }

  set_hidden(ui.dismiss, !finished);
  set_hidden(ui.reset, finished);
  set_hidden(ui.primary, finished);
  if (timer_view) {
    set_text(ui.primary_label, state == CountdownState::RUNNING ? "Pause"
                                   : state == CountdownState::PAUSED ? "Resume" : "Start");
    set_enabled(ui.reset, state == CountdownState::RUNNING || state == CountdownState::PAUSED);
  } else {
    set_text(ui.primary_label, s.stopwatch.running() ? "Pause" : stopwatch_used ? "Resume" : "Start");
    set_enabled(ui.reset, stopwatch_used);
  }
}

// The countdown reached zero.
void on_finished(TimerSheet &s) {
  s.view = View::TIMER;
  if (is_shown(s.id)) {
    render(s);
    return;
  }
  s.opened_by_alert = !on_stack(s.id);
  alert(s.id);
}

// Brings both models up to now. Every handler starts with this.
uint32_t sync(TimerSheet &s) {
  const uint32_t now = esphome::millis();
  if (s.countdown.advance(now)) on_finished(s);
  s.stopwatch.advance(now);
  return now;
}

void after_tap(TimerSheet &s) {
  sync(s);  // a pause or an adjustment may have found the countdown at zero
  render(s);
  tick_soon();
}

void on_view_tap(lv_event_t *event) {
  TimerSheet &s = sheet();
  sync(s);
  s.view = lv_event_get_user_data(event) ? View::STOPWATCH : View::TIMER;
  after_tap(s);
}

void on_preset_tap(lv_event_t *event) {
  TimerSheet &s = sheet();
  const auto index = reinterpret_cast<uintptr_t>(lv_event_get_user_data(event));
  if (index >= timer::PRESET_COUNT) return;
  sync(s);
  s.countdown.set_duration(timer::PRESET_MINUTES[index] * timer::MINUTE_MS);
  after_tap(s);
}

void on_adjust_tap(lv_event_t *event) {
  TimerSheet &s = sheet();
  const uint32_t now = sync(s);
  s.countdown.add_minutes(lv_event_get_user_data(event) ? 1 : -1, now);
  after_tap(s);
}

void on_primary_tap(lv_event_t *) {
  TimerSheet &s = sheet();
  const uint32_t now = sync(s);
  if (s.view == View::TIMER) {
    if (s.countdown.state() == CountdownState::RUNNING) s.countdown.pause(now);
    else s.countdown.start(now);
  } else if (s.stopwatch.running()) {
    s.stopwatch.pause(now);
  } else {
    s.stopwatch.start(now);
  }
  after_tap(s);
}

void on_reset_tap(lv_event_t *) {
  TimerSheet &s = sheet();
  sync(s);
  if (s.view == View::TIMER) s.countdown.reset();
  else s.stopwatch.reset();
  after_tap(s);
}

void on_dismiss_tap(lv_event_t *) {
  TimerSheet &s = sheet();
  s.countdown.dismiss();
  const bool leave = s.opened_by_alert;
  s.opened_by_alert = false;
  render(s);
  if (leave) back();
}

void build(lv_obj_t *root) {
  TimerSheet &s = sheet();
  const Fonts &f = fonts();
  Ui &ui = s.ui;
  ui = Ui{};
  ui.root = root;

  // Top row: close on the left, the two view chips in the middle.
  top_row(root, "");
  const int32_t chips_width = chip_width("Timer") + CHIP_GAP + chip_width("Stopwatch");
  const int32_t chips_x = (SHEET_SIDE - chips_width) / 2;
  const int32_t chips_y = TOP_ROW_Y + (TOP_ROW_HEIGHT - CHIP_HEIGHT) / 2;
  ui.view_chips[0] = chip(root, "Timer", on_view_tap, nullptr);
  place(ui.view_chips[0], chips_x, chips_y);
  ui.view_chips[1] = chip(root, "Stopwatch", on_view_tap, reinterpret_cast<void *>(static_cast<uintptr_t>(1)));
  place(ui.view_chips[1], chips_x + chip_width("Timer") + CHIP_GAP, chips_y);

  // The time. Every digit of the number font has the same width.
  ui.digit_width = text_width(f.number_large, "0");
  ui.colon_width = text_width(f.number_large, ":");
  ui.digits_height = line_height(f.number_large);
  for (size_t i = 0; i < MAX_CELLS; ++i) {
    lv_obj_t *cell = label(root, f.number_large, "");
    ui.cells[i] = cell;
    if (!cell) continue;
    lv_label_set_long_mode(cell, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_style_text_align(cell, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_hidden(cell, true);
  }

  const int32_t text_width_available = SHEET_SIDE - 2 * TEXT_MARGIN;
  ui.headline = label(root, f.display, "Time's up");
  single_line(ui.headline, text_width_available, LV_TEXT_ALIGN_CENTER);
  place(ui.headline, TEXT_MARGIN, HEADLINE_CENTER_Y - line_height(f.display) / 2);
  set_hidden(ui.headline, true);

  ui.status = label(root, f.small, "", TextTone::SECONDARY);
  single_line(ui.status, text_width_available, LV_TEXT_ALIGN_CENTER);
  place(ui.status, TEXT_MARGIN, STATUS_Y);

  // - [1 min] [5 min] [10 min] [25 min] +
  int32_t presets_width = static_cast<int32_t>(timer::PRESET_COUNT - 1) * PRESET_GAP;
  for (const char *text : PRESET_LABELS) presets_width += chip_width(text);
  int32_t x = (SHEET_SIDE - (presets_width + 2 * (ROUND_BUTTON_SIZE + ADJUST_GAP))) / 2;
  ui.minus = round_button(root, ICON_MINUS, on_adjust_tap, nullptr);
  place(ui.minus, x, ADJUST_CENTER_Y - ROUND_BUTTON_SIZE / 2);
  x += ROUND_BUTTON_SIZE + ADJUST_GAP;
  for (size_t i = 0; i < timer::PRESET_COUNT; ++i) {
    ui.presets[i] = chip(root, PRESET_LABELS[i], on_preset_tap, reinterpret_cast<void *>(static_cast<uintptr_t>(i)));
    place(ui.presets[i], x, ADJUST_CENTER_Y - CHIP_HEIGHT / 2);
    x += chip_width(PRESET_LABELS[i]) + PRESET_GAP;
  }
  x += ADJUST_GAP - PRESET_GAP;
  ui.plus = round_button(root, ICON_PLUS, on_adjust_tap, reinterpret_cast<void *>(static_cast<uintptr_t>(1)));
  place(ui.plus, x, ADJUST_CENTER_Y - ROUND_BUTTON_SIZE / 2);

  // Reset | Start, or Dismiss alone.
  const int32_t buttons_x = (SHEET_SIDE - 2 * BUTTON_WIDTH - BUTTON_GAP) / 2;
  ui.reset = key_button(root, "Reset", KeyStyle::GLASS, on_reset_tap);
  place(ui.reset, buttons_x, BUTTON_Y, BUTTON_WIDTH, BUTTON_HEIGHT);
  ui.primary = key_button(root, "Start", KeyStyle::PRIMARY, on_primary_tap);
  place(ui.primary, buttons_x + BUTTON_WIDTH + BUTTON_GAP, BUTTON_Y, BUTTON_WIDTH, BUTTON_HEIGHT);
  ui.primary_label = button_label(ui.primary);
  ui.dismiss = key_button(root, "Dismiss", KeyStyle::PRIMARY, on_dismiss_tap);
  place(ui.dismiss, (SHEET_SIDE - DISMISS_WIDTH) / 2, BUTTON_Y, DISMISS_WIDTH, BUTTON_HEIGHT);
  for (lv_obj_t *button : {ui.reset, ui.primary, ui.dismiss})
    if (button) lv_obj_set_style_radius(button, BUTTON_HEIGHT / 2, LV_PART_MAIN);
  set_hidden(ui.dismiss, true);

  sync(s);
  render(s);
}

void on_close(CloseReason reason) {
  TimerSheet &s = sheet();
  s.ui = Ui{};
  if (reason != CloseReason::CLOSED) return;
  // Leaving the sheet acknowledges a finished countdown.
  s.countdown.dismiss();
  s.opened_by_alert = false;
}

uint32_t on_tick(uint32_t now_ms) {
  TimerSheet &s = sheet();
  if (s.countdown.advance(now_ms)) on_finished(s);
  s.stopwatch.advance(now_ms);
  render(s);
  // Wake up just after the shown second changes.
  if (s.view == View::TIMER && s.countdown.state() == CountdownState::RUNNING)
    return s.countdown.ms_until_next_second() + TICK_MARGIN_MS;
  if (s.view == View::STOPWATCH && s.stopwatch.running()) return s.stopwatch.ms_until_next_second() + TICK_MARGIN_MS;
  return IDLE_TICK_MS;
}

// Four times a second, sheet open or not, display on or off.
void on_background(uint32_t now_ms) {
  TimerSheet &s = sheet();
  if (s.countdown.advance(now_ms)) on_finished(s);
  s.stopwatch.advance(now_ms);
}

}  // namespace

TimerStatus timer_status() {
  const timer::Countdown &countdown = sheet().countdown;
  TimerStatus status;
  switch (countdown.state()) {
    case CountdownState::IDLE: status.phase = TimerStatus::Phase::IDLE; break;
    case CountdownState::RUNNING: status.phase = TimerStatus::Phase::RUNNING; break;
    case CountdownState::PAUSED: status.phase = TimerStatus::Phase::PAUSED; break;
    case CountdownState::FINISHED: status.phase = TimerStatus::Phase::FINISHED; break;
  }
  status.seconds_left = countdown.displayed_seconds();
  return status;
}

void register_timer_sheet() {
  SheetDef def;
  def.name = "timer";
  def.background = Background::COOL;
  def.build = build;
  def.on_close = on_close;
  def.on_tick = on_tick;
  def.tick_period_ms = IDLE_TICK_MS;
  def.on_background = on_background;
  TimerSheet &s = sheet();
  s.id = register_sheet(def);
  if (s.id != NO_SHEET) register_tool({"timer", "Timer", ICON_TIMER, 60});
}

}  // namespace espdesktop::sheets
