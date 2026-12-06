// Host tests for the calendar maths and wording
// (components/espdesktop/calendar_logic.h): leap years, month lengths, the
// first weekday of every month 2024..2040 (against a day count), month
// navigation, the grid, and the event lines.

#include <cstdint>
#include <iostream>
#include <string>

#include "calendar_logic.h"

using namespace espdesktop;
using namespace espdesktop::calendar;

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

static void test_years_and_months() {
  CHECK(is_leap(2024));
  CHECK(!is_leap(2026));
  CHECK(!is_leap(2100));
  CHECK(is_leap(2000));
  CHECK(days_in_month(2024, 2) == 29);
  CHECK(days_in_month(2026, 2) == 28);
  CHECK(days_in_month(2026, 4) == 30);
  CHECK(days_in_month(2026, 12) == 31);
  CHECK(days_in_month(2026, 13) == 0);
}

static void test_weekdays() {
  // Known dates.
  CHECK(weekday(2026, 12, 2) == 3);  // Wednesday (mock-up 10)
  CHECK(weekday(2026, 12, 1) == 2);  // Tuesday
  CHECK(weekday(2024, 1, 1) == 1);   // Monday
  CHECK(weekday(2024, 2, 29) == 4);  // Thursday
  CHECK(weekday(2000, 1, 1) == 6);   // Saturday
  CHECK(weekday(2040, 12, 31) == 1); // Monday
  // Every first of the month 2024..2040 against a running day count from
  // Monday 1 January 2024.
  int dow = 1;
  for (int y = 2024; y <= 2040; ++y) {
    for (int m = 1; m <= 12; ++m) {
      CHECK(weekday(y, m, 1) == dow);
      dow = (dow + days_in_month(y, m)) % 7;
    }
  }
}

static void test_navigation() {
  CHECK(add_months(202612, 1) == 202701);
  CHECK(add_months(202612, 2) == 202702);
  CHECK(add_months(202601, -1) == 202512);
  CHECK(add_months(202612, -12) == 202512);
  CHECK(add_months(202612, 0) == 202612);
  CHECK(add_months(202603, -14) == 202501);
  CHECK(next_day(20261231) == 20270101);
  CHECK(next_day(20240228) == 20240229);
  CHECK(next_day(20260228) == 20260301);
  CHECK(next_day(20261206) == 20261207);
  CHECK(month_title(202612) == "December 2026");
}

static void test_grid() {
  // December 2026 starts on a Tuesday: column 1 (Monday first), 5 rows.
  MonthGrid g = month_grid(202612, true);
  CHECK(g.days == 31);
  CHECK(g.first_column == 1);
  CHECK(g.rows == 5);
  CHECK(grid_column(g, 2) == 2);
  CHECK(grid_row(g, 7) == 1);
  CHECK(grid_column(g, 7) == 0);
  CHECK(grid_row(g, 31) == 4);
  // Sunday first: column 2.
  MonthGrid s = month_grid(202612, false);
  CHECK(s.first_column == 2);
  CHECK(s.rows == 5);
  // February 2026 (Sunday the 1st, Monday first): 6 rows.
  MonthGrid f = month_grid(202602, true);
  CHECK(f.first_column == 6);
  CHECK(f.rows == 5);
  MonthGrid m = month_grid(202608, true);  // Saturday the 1st, 31 days
  CHECK(m.first_column == 5);
  CHECK(m.rows == 6);
  // February 2021: Monday the 1st, 28 days: exactly 4 rows.
  CHECK(month_grid(202102, true).rows == 4);
  CHECK(weekday_initial(0, true) == 'M');
  CHECK(weekday_initial(6, true) == 'S');
  CHECK(weekday_initial(0, false) == 'S');
  CHECK(weekday_initial(1, false) == 'M');
}

static void test_wording() {
  EventTimes t;
  t.start_hour = 16;
  t.start_minute = 30;
  t.has_end = true;
  t.end_hour = 17;
  t.end_minute = 15;
  CHECK(event_row_line(20261202, 20261202, false, t, false) == "Today \xC2\xB7 16:30 \xE2\x80\x93 17:15");
  EventTimes u;
  u.start_hour = 17;
  u.start_minute = 30;
  CHECK(event_row_line(20261203, 20261202, false, u, false) == "Tomorrow \xC2\xB7 17:30");
  CHECK(event_row_line(20261204, 20261202, true, u, false) == "Fri 4 Dec \xC2\xB7 all day");
  CHECK(event_row_line(20270101, 20261231, false, u, true) == "Tomorrow \xC2\xB7 5:30 PM");
  CHECK(clock_text(0, 5, true) == "12:05 AM");
  CHECK(clock_text(9, 5, false) == "09:05");
  CHECK(widget_event_line("Dentist", true, false, t, false) == "Dentist 16:30");
  CHECK(widget_event_line("Gym", false, false, t, false) == "Tomorrow: Gym");
  CHECK(widget_event_line("Holiday", true, true, t, false) == "Holiday");
}

static void test_upcoming() {
  info::Calendar c;
  c.month = 202612;
  c.today = 20261202;
  auto add = [&](const char *title, uint32_t date, uint32_t start, uint32_t end, bool all_day) {
    info::CalendarEvent &e = c.events[c.event_count++];
    e.title.set(title);
    e.date = date;
    e.start = start;
    e.end = end;
    e.has_end = end != 0;
    e.all_day = all_day;
  };
  add("Morning", 20261202, 1000, 2000, false);
  add("Dentist", 20261202, 3000, 4000, false);
  add("Holiday", 20261202, 0, 0, true);
  add("Gym", 20261203, 9000, 0, false);
  add("Later", 20261205, 9500, 0, false);
  size_t out[4];
  // At 2500 the morning event has ended.
  size_t n = upcoming_events(c, 20261202, 2500, out, 4);
  CHECK(n == 3);
  CHECK(out[0] == 1 && out[1] == 2 && out[2] == 3);
  n = upcoming_events(c, 20261202, 2500, out, 1);
  CHECK(n == 1 && out[0] == 1);
  // Without the time every today's event counts.
  n = upcoming_events(c, 20261202, 0, out, 4);
  CHECK(n == 4 && out[0] == 0);
  // Next day: only "Gym" is today; nothing tomorrow except ... nothing.
  n = upcoming_events(c, 20261203, 8000, out, 4);
  CHECK(n == 1 && out[0] == 3);

  c.event_days = (1u << 1) | (1u << 2) | (1u << 30);
  CHECK(has_event_dot(c, true, 202612, 2));
  CHECK(has_event_dot(c, true, 202612, 31));
  CHECK(!has_event_dot(c, true, 202612, 4));
  CHECK(!has_event_dot(c, true, 202701, 2));
  CHECK(!has_event_dot(c, false, 202612, 2));

  CHECK(rows_state(false, c, false, 202612, false) == RowsState::NOT_CONNECTED);
  CHECK(rows_state(false, c, true, 202612, true) == RowsState::LOADING);
  CHECK(rows_state(true, c, true, 202612, false) == RowsState::EVENTS);
  CHECK(rows_state(true, c, true, 202701, true) == RowsState::LOADING);
  CHECK(rows_state(true, c, true, 202701, false) == RowsState::NO_EVENTS);
  c.calendars = 0;
  CHECK(rows_state(true, c, true, 202612, false) == RowsState::NOT_SET_UP);
  info::Calendar none;
  none.month = 202612;
  none.calendars = 2;
  CHECK(rows_state(true, none, true, 202612, false) == RowsState::NO_EVENTS);
}

int main() {
  test_years_and_months();
  test_weekdays();
  test_navigation();
  test_grid();
  test_wording();
  test_upcoming();
  if (failures) {
    std::cerr << failures << " of " << checks << " checks failed\n";
    return 1;
  }
  std::cout << "calendar_logic_test: " << checks << " checks passed\n";
  return 0;
}
