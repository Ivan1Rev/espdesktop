#pragma once

// Calendar maths and wording (fork add-on, phase P7): the month grid of the
// calendar sheet (mock-up 10), month navigation on the panel alone, and the
// event lines of the sheet and the date widget (mock-up 02).
//
// Dates are plain numbers: yyyymmdd (20261202) and yyyymm (202612), as the
// info.calendar message has them. Weekdays are 0 = Sunday .. 6 = Saturday
// (struct tm's tm_wday). Proleptic Gregorian calendar.
//
// Host tested in tests/firmware/calendar_logic_test.cpp. No LVGL, no ESPHome.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

#include "info_state.h"

namespace espdesktop::calendar {

inline bool is_leap(int year) { return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0; }

// month 1..12
inline int days_in_month(int year, int month) {
  static const int days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (month < 1 || month > 12) return 0;
  return month == 2 && is_leap(year) ? 29 : days[month - 1];
}

// 0 = Sunday. Sakamoto's method.
inline int weekday(int year, int month, int day) {
  static const int offsets[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  if (month < 3) year -= 1;
  return (year + year / 4 - year / 100 + year / 400 + offsets[(month - 1) % 12] + day) % 7;
}

inline uint32_t make_month(int year, int month) { return static_cast<uint32_t>(year * 100 + month); }
inline uint32_t make_date(int year, int month, int day) { return static_cast<uint32_t>(year * 10000 + month * 100 + day); }
inline int month_year(uint32_t yyyymm) { return static_cast<int>(yyyymm / 100); }
inline int month_month(uint32_t yyyymm) { return static_cast<int>(yyyymm % 100); }
inline int date_year(uint32_t yyyymmdd) { return static_cast<int>(yyyymmdd / 10000); }
inline int date_month(uint32_t yyyymmdd) { return static_cast<int>((yyyymmdd / 100) % 100); }
inline int date_day(uint32_t yyyymmdd) { return static_cast<int>(yyyymmdd % 100); }

// The month `delta` months after `yyyymm` (negative: before).
inline uint32_t add_months(uint32_t yyyymm, int delta) {
  int index = month_year(yyyymm) * 12 + (month_month(yyyymm) - 1) + delta;
  if (index < 0) index = 0;
  return make_month(index / 12, index % 12 + 1);
}

// The day after `yyyymmdd`.
inline uint32_t next_day(uint32_t yyyymmdd) {
  int y = date_year(yyyymmdd), m = date_month(yyyymmdd), d = date_day(yyyymmdd) + 1;
  if (d > days_in_month(y, m)) {
    d = 1;
    if (++m > 12) {
      m = 1;
      ++y;
    }
  }
  return make_date(y, m, d);
}

// The month grid: 7 columns starting on Monday (or Sunday), rows as needed.
struct MonthGrid {
  int year{0};
  int month{0};
  int days{0};
  int first_column{0};  // column of day 1, 0..6
  int rows{0};          // 4..6
};

inline MonthGrid month_grid(uint32_t yyyymm, bool week_starts_monday) {
  MonthGrid g;
  g.year = month_year(yyyymm);
  g.month = month_month(yyyymm);
  g.days = days_in_month(g.year, g.month);
  const int first = weekday(g.year, g.month, 1);
  g.first_column = week_starts_monday ? (first + 6) % 7 : first;
  g.rows = (g.first_column + g.days + 6) / 7;
  return g;
}

// Column / row of day `day` (1..days).
inline int grid_column(const MonthGrid &g, int day) { return (g.first_column + day - 1) % 7; }
inline int grid_row(const MonthGrid &g, int day) { return (g.first_column + day - 1) / 7; }

// The weekday initials of the header row: "MTWTFSS" / "SMTWTFS".
inline char weekday_initial(int column, bool week_starts_monday) {
  static const char initials[7] = {'S', 'M', 'T', 'W', 'T', 'F', 'S'};
  return initials[(column + (week_starts_monday ? 1 : 0)) % 7];
}

// ---------------------------------------------------------------------------
// Wording
// ---------------------------------------------------------------------------

inline const char *month_name(int month) {
  static const char *const names[12] = {"January", "February", "March",     "April",   "May",      "June",
                                        "July",    "August",   "September", "October", "November", "December"};
  return month >= 1 && month <= 12 ? names[month - 1] : "";
}

inline const char *month_short(int month) {
  static const char *const names[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  return month >= 1 && month <= 12 ? names[month - 1] : "";
}

inline const char *weekday_short(int weekday) {
  static const char *const names[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  return names[((weekday % 7) + 7) % 7];
}

// "December 2026"
inline std::string month_title(uint32_t yyyymm) {
  return std::string(month_name(month_month(yyyymm))) + " " + std::to_string(month_year(yyyymm));
}

// "16:30" or "4:30 PM".
inline std::string clock_text(int hour, int minute, bool use_12h) {
  char text[12];
  if (use_12h)
    std::snprintf(text, sizeof(text), "%d:%02d %s", hour % 12 == 0 ? 12 : hour % 12, minute, hour < 12 ? "AM" : "PM");
  else
    std::snprintf(text, sizeof(text), "%02d:%02d", hour, minute);
  return text;
}

// The local wall-clock parts of an event, worked out by the caller (it needs
// the panel's time zone).
struct EventTimes {
  int start_hour{0}, start_minute{0};
  bool has_end{false};
  int end_hour{0}, end_minute{0};
};

// "Today" / "Tomorrow" / "Fri 4 Dec" for the event's date.
inline std::string day_text(uint32_t date, uint32_t today) {
  if (date == today) return "Today";
  if (date == next_day(today)) return "Tomorrow";
  const int y = date_year(date), m = date_month(date), d = date_day(date);
  return std::string(weekday_short(weekday(y, m, d))) + " " + std::to_string(d) + " " + month_short(m);
}

// The second line of an event row on the calendar sheet:
// "Today · 16:30 – 17:15", "Tomorrow · 17:30", "Fri 4 Dec · all day".
inline std::string event_row_line(uint32_t date, uint32_t today, bool all_day, const EventTimes &t, bool use_12h) {
  std::string line = day_text(date, today) + " \xC2\xB7 ";
  if (all_day) return line + "all day";
  line += clock_text(t.start_hour, t.start_minute, use_12h);
  if (t.has_end) line += " \xE2\x80\x93 " + clock_text(t.end_hour, t.end_minute, use_12h);
  return line;
}

// The date widget's event line: "Dentist 16:30" (today), "Dentist" (today, all
// day), "Tomorrow: Gym".
inline std::string widget_event_line(const char *title, bool today, bool all_day, const EventTimes &t, bool use_12h) {
  std::string text = title ? title : "";
  if (!today) return "Tomorrow: " + text;
  if (all_day) return text;
  return text + " " + clock_text(t.start_hour, t.start_minute, use_12h);
}

// The events the date widget may show, in the feed's order (by start time):
// today's that have not ended yet (an event without an end counts until it
// starts; all-day ones all day), then tomorrow's. Writes up to `max` indexes
// into `out`, returns how many.
inline size_t upcoming_events(const info::Calendar &calendar, uint32_t today, uint32_t now_epoch, size_t *out,
                              size_t max) {
  size_t n = 0;
  const uint32_t tomorrow = next_day(today);
  for (int pass = 0; pass < 2 && n < max; ++pass) {
    const uint32_t want = pass == 0 ? today : tomorrow;
    for (size_t i = 0; i < calendar.event_count && i < calendar.events.size() && n < max; ++i) {
      const info::CalendarEvent &e = calendar.events[i];
      if (e.date != want) continue;
      if (pass == 0 && !e.all_day && now_epoch != 0) {
        const uint32_t until = e.has_end ? e.end : e.start;
        if (until < now_epoch) continue;
      }
      out[n++] = i;
    }
  }
  return n;
}

// Whether day `day` of the shown month has a dot: only when the feed's data
// is for that month.
inline bool has_event_dot(const info::Calendar &calendar, bool have, uint32_t shown_month, int day) {
  if (!have || calendar.month != shown_month || day < 1 || day > 31) return false;
  return (calendar.event_days >> (day - 1)) & 1u;
}

// What the rows under the grid say when there are no events to list.
enum class RowsState : uint8_t { EVENTS, NOT_CONNECTED, NOT_SET_UP, NO_EVENTS, LOADING };

inline RowsState rows_state(bool have, const info::Calendar &calendar, bool connected, uint32_t shown_month,
                            bool waiting) {
  if (!have) return connected ? (waiting ? RowsState::LOADING : RowsState::NOT_CONNECTED) : RowsState::NOT_CONNECTED;
  if (calendar.calendars == 0) return RowsState::NOT_SET_UP;
  if (calendar.month != shown_month) return waiting ? RowsState::LOADING : RowsState::NO_EVENTS;
  return calendar.event_count ? RowsState::EVENTS : RowsState::NO_EVENTS;
}

}  // namespace espdesktop::calendar
