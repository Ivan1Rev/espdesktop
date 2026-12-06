// The calendar sheet (phase P7, mock-up 10).
//
// Warm gradient. Top row: close, "December 2026", previous / next month round
// buttons at the right. A dark glass panel with the month grid: weekday
// initials (Monday or Sunday first: panel setting calendar_week_start), the
// day numbers, today in a filled red circle (only in the current month), a
// small dot under days with events. The whole grid is ONE draw callback on the
// panel, so a month change redraws only the panel. Under it up to three glass
// rows with the next events: a coloured bar, the title, "Today · 16:30 –
// 17:15" / "Tomorrow · 17:30" / "Fri 4 Dec · all day".
//
// Month navigation is pure date maths (calendar_logic.h) and works without a
// companion; each month change asks the companion for that month's event days
// (info.calendar.month.<yyyymm>). Without a companion the rows say "No
// calendar connected"; without a calendar link (`calendars: 0`) they say how
// to add one. Closing the sheet on another month asks for the current month
// again, so the date widget gets today's events back.

#include "calendar_sheet.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>

#include "sheet.h"
#include "sheet_ui.h"
#include "tools_sheet.h"

#include "esphome/components/espdesktop/calendar_logic.h"
#include "esphome/components/espdesktop/companion_runtime_access.h"
#include "esphome/components/espdesktop/info_feed.h"
#include "esphome/components/espdesktop/widget_card_internal.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace espdesktop::sheets {
namespace {

constexpr const char *const TAG = "calendar";
constexpr uint32_t TICK_MS = 1000;
constexpr uint32_t WAIT_MS = 10000;

// Glyph of fonts().icon (card icon set): mdi-calendar.
constexpr const char *ICON_CALENDAR = "\U000F00ED";

// Mock-up 10 at 480 px.
constexpr int32_t NAV_PREV_X = 372;
constexpr int32_t NAV_NEXT_X = 424;
constexpr int32_t TITLE_X = 66;
constexpr int32_t TITLE_W = NAV_PREV_X - 4 - TITLE_X;
constexpr int32_t PANEL_Y = 64;
constexpr int32_t PANEL_H = 232;
constexpr int32_t GRID_INSET_X = 12;
constexpr int32_t HEADER_CENTRE = 19;
constexpr int32_t ROWS_TOP = 36;
constexpr int32_t ROWS_BOTTOM = PANEL_H - 6;
constexpr int32_t MAX_PITCH = 38;
constexpr int32_t TODAY_RADIUS = 16;
constexpr int32_t DOT_RADIUS = 2;
constexpr int32_t DOT_OFFSET = 16;
constexpr int32_t ROW_Y = 305;
constexpr int32_t ROW_H = 50;
constexpr int32_t ROW_GAP = 7;
constexpr size_t MAX_ROWS = 3;
constexpr uint32_t COLOR_TODAY = 0xFF5E57;

// One colour per calendar (the feed's `color` index).
constexpr uint32_t PALETTE[8] = {0xFF5E57, 0x6AA9FF, 0x5FD6A3, 0xFFB340, 0xB98CFF, 0xFF9F0A, 0xFF6FB5, 0x4FD1E0};

struct RowUi {
  lv_obj_t *panel{nullptr};
  lv_obj_t *bar{nullptr};
  lv_obj_t *title{nullptr};
  lv_obj_t *when{nullptr};
};

struct Ui {
  TopRow top{};
  lv_obj_t *title{nullptr};
  lv_obj_t *prev{nullptr};
  lv_obj_t *next{nullptr};
  lv_obj_t *grid{nullptr};
  std::array<RowUi, MAX_ROWS> rows{};
};

struct CalendarSheet {
  SheetId id{NO_SHEET};
  Ui ui{};
  bool week_starts_monday{true};
  uint32_t shown_month{0};    // yyyymm on screen
  uint32_t today{0};          // yyyymmdd when last drawn
  uint32_t requested_month{0};
  uint32_t requested_at{0};
  // What the rows show now.
  uint32_t drawn_revision{0};
  uint32_t drawn_month{0};
  int drawn_state{-1};
  uint32_t drawn_minute{0};
  bool drawn{false};
};

CalendarSheet &sheet() {
  static CalendarSheet instance;
  return instance;
}

const char *day_text(int day) {
  static const char *const days[32] = {"",   "1",  "2",  "3",  "4",  "5",  "6",  "7",  "8",  "9",  "10",
                                       "11", "12", "13", "14", "15", "16", "17", "18", "19", "20", "21",
                                       "22", "23", "24", "25", "26", "27", "28", "29", "30", "31"};
  return day >= 1 && day <= 31 ? days[day] : "";
}

const char *initial_text(char initial) {
  switch (initial) {
    case 'M': return "M";
    case 'T': return "T";
    case 'W': return "W";
    case 'F': return "F";
    default: return "S";
  }
}

// Today in the panel's time zone (0 before NTP).
uint32_t local_today() {
  struct tm now {};
  if (!widgets::local_now(now)) return 0;
  return calendar::make_date(now.tm_year + 1900, now.tm_mon + 1, now.tm_mday);
}

uint32_t current_month(uint32_t today) { return today ? today / 100 : 0; }

// ---------------------------------------------------------------------------
// The grid: one draw callback
// ---------------------------------------------------------------------------

void draw_text(lv_layer_t *layer, const lv_font_t *font, const char *text, int32_t cx, int32_t cy, uint32_t colour,
               lv_opa_t opa) {
  if (!font) return;
  lv_draw_label_dsc_t dsc;
  lv_draw_label_dsc_init(&dsc);
  dsc.font = font;
  dsc.text = text;  // static strings only
  dsc.color = lv_color_hex(colour);
  dsc.opa = opa;
  dsc.align = LV_TEXT_ALIGN_CENTER;
  const int32_t h = lv_font_get_line_height(font);
  lv_area_t area{cx - 30, cy - h / 2, cx + 30, cy - h / 2 + h - 1};
  lv_draw_label(layer, &dsc, &area);
}

void draw_circle(lv_layer_t *layer, int32_t cx, int32_t cy, int32_t radius, uint32_t colour, lv_opa_t opa) {
  lv_draw_rect_dsc_t dsc;
  lv_draw_rect_dsc_init(&dsc);
  dsc.bg_color = lv_color_hex(colour);
  dsc.bg_opa = opa;
  dsc.radius = LV_RADIUS_CIRCLE;
  lv_area_t area{cx - radius, cy - radius, cx + radius - 1, cy + radius - 1};
  lv_draw_rect(layer, &dsc, &area);
}

void draw_grid(lv_event_t *event) {
  CalendarSheet &s = sheet();
  lv_obj_t *obj = static_cast<lv_obj_t *>(lv_event_get_current_target(event));
  lv_layer_t *layer = lv_event_get_layer(event);
  if (!obj || !layer || s.shown_month == 0) return;
  const Fonts &f = fonts();
  lv_area_t area;
  lv_obj_get_coords(obj, &area);
  const int32_t inner_w = lv_area_get_width(&area) - 2 * GRID_INSET_X;
  auto column_centre = [&](int column) {
    return area.x1 + GRID_INSET_X + (inner_w * (2 * column + 1)) / 14;
  };
  for (int c = 0; c < 7; ++c)
    draw_text(layer, f.small, initial_text(calendar::weekday_initial(c, s.week_starts_monday)), column_centre(c),
              area.y1 + HEADER_CENTRE, COLOR_TEXT, OPA_SECONDARY);

  const calendar::MonthGrid g = calendar::month_grid(s.shown_month, s.week_starts_monday);
  if (g.rows <= 0) return;
  int32_t pitch = (ROWS_BOTTOM - ROWS_TOP) / g.rows;
  if (pitch > MAX_PITCH) pitch = MAX_PITCH;
  const int32_t first_centre = area.y1 + ROWS_TOP + pitch / 2;
  const auto &slot = info::store().calendar;
  const bool this_month = current_month(s.today) == s.shown_month;
  const int today_day = this_month ? calendar::date_day(s.today) : 0;
  for (int day = 1; day <= g.days; ++day) {
    const int32_t cx = column_centre(calendar::grid_column(g, day));
    const int32_t cy = first_centre + calendar::grid_row(g, day) * pitch;
    if (day == today_day) draw_circle(layer, cx, cy, TODAY_RADIUS, COLOR_TODAY, LV_OPA_COVER);
    draw_text(layer, f.body, day_text(day), cx, cy, COLOR_TEXT, LV_OPA_COVER);
    if (calendar::has_event_dot(slot.data, slot.have, s.shown_month, day))
      draw_circle(layer, cx, cy + DOT_OFFSET, DOT_RADIUS, COLOR_TEXT, day == today_day ? 0 : LV_OPA_COVER);
  }
}

// ---------------------------------------------------------------------------
// Requests and navigation
// ---------------------------------------------------------------------------

void ask_for(CalendarSheet &s, uint32_t month) {
  char argument[8];
  std::snprintf(argument, sizeof(argument), "%06u", static_cast<unsigned>(month));
  if (info::request(info::Kind::CALENDAR, "month", argument)) {
    s.requested_month = month;
    s.requested_at = esphome::millis();
  }
}

bool waiting(const CalendarSheet &s) {
  return s.requested_month == s.shown_month && esphome::millis() - s.requested_at < WAIT_MS;
}

void render(CalendarSheet &s);

void show_month(CalendarSheet &s, uint32_t month) {
  s.shown_month = month;
  set_text(s.ui.title, calendar::month_title(month).c_str());
  if (s.ui.grid) lv_obj_invalidate(s.ui.grid);
  const auto &slot = info::store().calendar;
  if (!slot.have || slot.data.month != month) ask_for(s, month);
  s.drawn = false;
  render(s);
}

void on_prev(lv_event_t *) {
  CalendarSheet &s = sheet();
  show_month(s, calendar::add_months(s.shown_month, -1));
}

void on_next(lv_event_t *) {
  CalendarSheet &s = sheet();
  show_month(s, calendar::add_months(s.shown_month, 1));
}

// ---------------------------------------------------------------------------
// Building and the rows
// ---------------------------------------------------------------------------

void build(lv_obj_t *root) {
  CalendarSheet &s = sheet();
  Ui &ui = s.ui;
  ui = Ui{};
  const Fonts &f = fonts();
  ui.top = top_row(root, "");
  ui.title = label(root, f.body, "");
  if (ui.title) {
    single_line(ui.title, TITLE_W, LV_TEXT_ALIGN_CENTER);
    place(ui.title, TITLE_X, TOP_ROW_Y + (TOP_ROW_HEIGHT - line_height(f.body)) / 2);
  }
  ui.prev = round_button(root, ICON_CHEVRON_LEFT, on_prev);
  place(ui.prev, NAV_PREV_X, TOP_ROW_Y);
  ui.next = round_button(root, "\U000F0142", on_next);  // mdi-chevron-right
  place(ui.next, NAV_NEXT_X, TOP_ROW_Y);
  ui.grid = glass_panel(root, CONTENT_X, PANEL_Y, CONTENT_WIDTH, PANEL_H, true);
  if (ui.grid) {
    lv_obj_set_style_radius(ui.grid, 24, LV_PART_MAIN);
    lv_obj_add_event_cb(ui.grid, draw_grid, LV_EVENT_DRAW_MAIN_END, nullptr);
  }
  for (size_t i = 0; i < MAX_ROWS; ++i) {
    RowUi &r = ui.rows[i];
    r.panel = glass_panel(root, CONTENT_X, ROW_Y + static_cast<int32_t>(i) * (ROW_H + ROW_GAP), CONTENT_WIDTH, ROW_H,
                          true);
    if (!r.panel) continue;
    lv_obj_set_style_radius(r.panel, 20, LV_PART_MAIN);
    r.bar = box(r.panel);
    if (r.bar) {
      place(r.bar, 14, 9, 5, ROW_H - 20);
      lv_obj_set_style_radius(r.bar, 3, LV_PART_MAIN);
      lv_obj_set_style_bg_opa(r.bar, LV_OPA_COVER, LV_PART_MAIN);
    }
    r.title = label(r.panel, f.body, "");
    if (r.title) {
      single_line(r.title, CONTENT_WIDTH - 56, LV_TEXT_ALIGN_LEFT);
      place(r.title, 31, 1);
    }
    r.when = label(r.panel, f.small, "", TextTone::SECONDARY);
    if (r.when) {
      single_line(r.when, CONTENT_WIDTH - 56, LV_TEXT_ALIGN_LEFT);
      place(r.when, 31, 25);
    }
    set_hidden(r.panel, true);
  }
  s.drawn = false;
}

calendar::EventTimes local_times(const info::CalendarEvent &e) {
  calendar::EventTimes t;
  struct tm local {};
  time_t at = static_cast<time_t>(e.start);
  if (localtime_r(&at, &local)) {
    t.start_hour = local.tm_hour;
    t.start_minute = local.tm_min;
  }
  if (e.has_end) {
    at = static_cast<time_t>(e.end);
    if (localtime_r(&at, &local)) {
      t.has_end = true;
      t.end_hour = local.tm_hour;
      t.end_minute = local.tm_min;
    }
  }
  return t;
}

// An event row: bar, one-line title and time.
void set_row(RowUi &r, const char *title, const char *when, uint32_t colour) {
  set_hidden(r.panel, false);
  // Back from a message row (taller, no bar, wrapped second line).
  if (r.panel && lv_obj_get_height(r.panel) != ROW_H) lv_obj_set_height(r.panel, ROW_H);
  place(r.title, 31, 1);
  if (r.when && lv_label_get_long_mode(r.when) != LV_LABEL_LONG_MODE_DOTS) {
    single_line(r.when, CONTENT_WIDTH - 56, LV_TEXT_ALIGN_LEFT);
  }
  place(r.when, 31, 25);
  set_text(r.title, title);
  set_text(r.when, when);
  set_hidden(r.bar, false);
  if (r.bar) lv_obj_set_style_bg_color(r.bar, lv_color_hex(colour), LV_PART_MAIN);
}

// A message in the first row, taller, without the bar; the second line wraps.
void message_row(Ui &ui, const char *title, const char *when) {
  RowUi &r = ui.rows[0];
  set_hidden(r.panel, false);
  set_hidden(r.bar, true);
  const bool two_lines = when && *when && text_width(fonts().small, when) > CONTENT_WIDTH - 40;
  const int32_t height = two_lines ? ROW_H + 22 : ROW_H;
  if (r.panel && lv_obj_get_height(r.panel) != height) lv_obj_set_height(r.panel, height);
  place(r.title, 18, 1);
  if (r.when) {
    lv_label_set_long_mode(r.when, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_size(r.when, CONTENT_WIDTH - 40, LV_SIZE_CONTENT);
    place(r.when, 18, 25);
  }
  set_text(r.title, title);
  set_text(r.when, when);
  for (size_t i = 1; i < MAX_ROWS; ++i) set_hidden(ui.rows[i].panel, true);
}

void render(CalendarSheet &s) {
  Ui &ui = s.ui;
  // Midnight: today moves (and with it the circle and "Today").
  const uint32_t today = local_today();
  if (today != s.today) {
    const bool was_current = s.shown_month == 0 || s.shown_month == current_month(s.today);
    s.today = today;
    if (was_current && today) {
      s.shown_month = current_month(today);
      set_text(ui.title, calendar::month_title(s.shown_month).c_str());
    }
    if (ui.grid) lv_obj_invalidate(ui.grid);
    s.drawn = false;
  }
  const auto &slot = info::store().calendar;
  const bool connected = companion_runtime_service().connected();
  const bool wait = waiting(s);
  const calendar::RowsState state = calendar::rows_state(slot.have, slot.data, connected, s.shown_month, wait);
  const uint32_t minute = info::epoch_now() / 60;
  if (s.drawn && slot.revision == s.drawn_revision && s.drawn_month == s.shown_month &&
      static_cast<int>(state) == s.drawn_state && minute == s.drawn_minute)
    return;
  // New data for the month on screen: the dots change.
  if (slot.revision != s.drawn_revision && ui.grid) lv_obj_invalidate(ui.grid);
  s.drawn = true;
  s.drawn_revision = slot.revision;
  s.drawn_month = s.shown_month;
  s.drawn_state = static_cast<int>(state);
  s.drawn_minute = minute;

  switch (state) {
    case calendar::RowsState::NOT_CONNECTED:
      message_row(ui, "No calendar connected", "Events come from the desktop companion");
      return;
    case calendar::RowsState::NOT_SET_UP:
      message_row(ui, "Not set up", "Add your calendar link in the companion's feeds.json");
      return;
    case calendar::RowsState::LOADING:
      message_row(ui, "Loading events...", "");
      return;
    case calendar::RowsState::NO_EVENTS: {
      const bool current = s.shown_month == current_month(s.today);
      const std::string when = current ? std::string("Nothing coming up")
                                       : "Nothing in " + std::string(calendar::month_name(
                                                             calendar::month_month(s.shown_month)));
      message_row(ui, "No events", when.c_str());
      return;
    }
    case calendar::RowsState::EVENTS:
      break;
  }
  const bool use_12h = widgets::panel_uses_12h();
  for (size_t i = 0; i < MAX_ROWS; ++i) {
    RowUi &r = ui.rows[i];
    if (i >= slot.data.event_count) {
      set_hidden(r.panel, true);
      continue;
    }
    const info::CalendarEvent &e = slot.data.events[i];
    const std::string when = calendar::event_row_line(e.date, s.today, e.all_day, local_times(e), use_12h);
    set_row(r, e.title.c_str(), when.c_str(), PALETTE[e.color % 8]);
  }
}

void on_close(CloseReason reason) {
  CalendarSheet &s = sheet();
  s.ui = Ui{};
  s.drawn = false;
  if (reason != CloseReason::CLOSED) return;  // covered or stepping aside: keep the month
  // Every new opening starts at today's month.
  s.shown_month = 0;
  // A month other than the current one may sit in the store: ask for the
  // current one again so the date widget shows today's events.
  const uint32_t month = current_month(local_today());
  const auto &slot = info::store().calendar;
  if (month && slot.have && slot.data.month != month) ask_for(s, month);
}

uint32_t on_tick(uint32_t) {
  render(sheet());
  return TICK_MS;
}

void build_and_render(lv_obj_t *root) {
  build(root);
  CalendarSheet &s = sheet();
  if (s.shown_month == 0) {
    s.today = local_today();
    s.shown_month = current_month(s.today);
  }
  if (s.shown_month == 0) s.shown_month = calendar::make_month(2026, 1);  // no clock yet: the grid still works
  show_month(s, s.shown_month);
}

}  // namespace

void set_calendar_week_starts_monday(bool monday) {
  CalendarSheet &s = sheet();
  if (s.week_starts_monday == monday) return;
  s.week_starts_monday = monday;
  if (s.ui.grid) lv_obj_invalidate(s.ui.grid);
}

void register_calendar_sheet() {
  SheetDef def;
  def.name = "calendar";
  def.background = Background::WARM;
  def.build = build_and_render;
  def.on_close = on_close;
  def.on_tick = on_tick;
  def.tick_period_ms = TICK_MS;
  CalendarSheet &s = sheet();
  s.id = register_sheet(def);
  if (s.id == NO_SHEET) return;
  info::register_consumer(info::Kind::CALENDAR);
  register_tool({"calendar", "Calendar", ICON_CALENDAR, 70});
  ESP_LOGD(TAG, "Calendar sheet registered");
}

}  // namespace espdesktop::sheets
