// Widget kind `date` (phase P1b, events phase P7, mock-up 02): a calendar leaf.
//
// Small card: "WED" in red, the day of the month big, and under it the next
// calendar event of today or tomorrow ("Dentist 16:30", "Tomorrow: Gym"); the
// month name when there is none. The number takes the biggest existing font
// role that fits (110 px on a tall or 2x2 card).
// Wide card: that leaf on the left with the month name under the number, and
// the next two events at the right (title, "Today · 16:30" under it); "No
// events" / "Calendar not set up" when there are none.
//
// Events come from the info feed's calendar kind (Linux companion). Uses the
// panel's own clock and time zone. Redraws when the day, the minute (an event
// that has ended goes) or the calendar data changes, and writes only the
// labels whose text changed. A tap opens the calendar sheet.

#include "widget_card_internal.h"

#include <algorithm>
#include <array>
#include <string>

#include "calendar_logic.h"
#include "info_feed.h"

namespace espdesktop::widgets {
namespace {

constexpr uint32_t RED = 0xFF5E57;  // spec section 1, accent red
constexpr int32_t PAD_X = 10;
constexpr int32_t WIDE_LEAF = 118;  // the leaf's column on a wide card

struct EventLines {
  lv_obj_t *title{nullptr};
  lv_obj_t *when{nullptr};
};

struct State {
  lv_obj_t *weekday{nullptr};
  lv_obj_t *number{nullptr};
  lv_obj_t *month{nullptr};
  std::array<EventLines, 2> events{};
  bool wide{false};
  int day_shown{-1};
  int minute_shown{-1};
  uint32_t calendar_revision{0};
  uint32_t month_colour{0};
  uint32_t text_colour{0};
};

void build(Instance &instance) {
  auto *s = new State();
  instance.state = s;
  s->weekday = make_label(instance.root);
  s->number = make_label(instance.root);
  s->month = make_label(instance.root);
  for (lv_obj_t *label : {s->weekday, s->number, s->month})
    if (label) lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  for (EventLines &e : s->events) {
    e.title = make_label(instance.root);
    e.when = make_label(instance.root);
    if (e.title) lv_label_set_long_mode(e.title, LV_LABEL_LONG_MODE_DOTS);
    if (e.when) lv_label_set_long_mode(e.when, LV_LABEL_LONG_MODE_DOTS);
  }
  // The small card's bottom line can be an event title: cut it with "...".
  if (s->month) lv_label_set_long_mode(s->month, LV_LABEL_LONG_MODE_DOTS);
}

void layout(Instance &instance) {
  auto *s = static_cast<State *>(instance.state);
  if (!s) return;
  const int32_t width = instance.width, height = instance.height;
  const ClockBindings &b = clock_bindings();
  const lv_font_t *card = instance.fonts.title ? instance.fonts.title : instance.fonts.small;
  const lv_font_t *small = b.small ? b.small : (instance.fonts.small ? instance.fonts.small : card);
  const lv_font_t *body = b.body ? b.body : card;
  s->wide = width >= height * 3 / 2;
  const int32_t leaf_width = s->wide ? std::min<int32_t>(WIDE_LEAF, width / 2) : width;
  // The number: about a third of the card's height (mock-up 02), the biggest
  // role that is not taller.
  const int32_t max_h = std::max<int32_t>(20, height * 36 / 100);
  const lv_font_t *number = nullptr;
  for (const lv_font_t *font : {b.digits_huge, b.huge, b.display, b.display_small, b.title, card}) {
    if (!font) continue;
    number = font;
    if (glyph_top(font, '0') <= max_h && text_px(font, "30") <= leaf_width - 2 * PAD_X) break;
  }
  const bool big = number == b.digits_huge && number != nullptr;
  const lv_font_t *label_font = big ? body : small;
  const int32_t cap = glyph_top(label_font, 'D'), digits = glyph_top(number, '0');
  const int32_t gap = std::max<int32_t>(8, digits / 5);
  const int32_t block = cap + gap + digits + gap + cap + font_descent(label_font);
  const int32_t top = (height - block) / 2;
  const uint32_t background = card_background(instance), text = card_text(instance);
  s->text_colour = text;
  s->month_colour = mix(background, text, 200);
  set_label_colour(s->weekday, RED);
  set_label_colour(s->number, text);
  set_label_colour(s->month, s->month_colour);
  lv_obj_set_style_text_letter_space(s->weekday, 1, LV_PART_MAIN);
  const int32_t inner = leaf_width - 2 * PAD_X;
  place_on_baseline(s->weekday, label_font, PAD_X, top + cap, inner);
  place_on_baseline(s->number, number, PAD_X, top + cap + gap + digits, inner);
  place_on_baseline(s->month, label_font, PAD_X, top + cap + gap + digits + gap + cap, inner);

  // Wide: two events at the right, each a title and a time line.
  const int32_t right_x = leaf_width + 4;
  const int32_t right_w = width - right_x - 14;
  const int32_t title_cap = glyph_top(body, 'D'), small_cap = glyph_top(small, 'D');
  const int32_t pair = title_cap + 8 + small_cap;
  const int32_t pair_gap = 16;
  const int32_t events_top = (height - (2 * pair + pair_gap)) / 2;
  for (size_t i = 0; i < s->events.size(); ++i) {
    EventLines &e = s->events[i];
    set_obj_hidden(e.title, !s->wide);
    set_obj_hidden(e.when, !s->wide);
    if (!s->wide) continue;
    const int32_t y = events_top + static_cast<int32_t>(i) * (pair + pair_gap);
    set_label_colour(e.title, text);
    set_label_colour(e.when, s->month_colour);
    place_on_baseline(e.title, body, right_x, y + title_cap, right_w);
    place_on_baseline(e.when, small, right_x, y + title_cap + 8 + small_cap, right_w);
  }
  s->day_shown = -1;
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

void update(Instance &instance, uint32_t, bool force) {
  auto *s = static_cast<State *>(instance.state);
  if (!s) return;
  struct tm now {};
  if (!local_now(now)) {
    write_label(s->weekday, "");
    write_label(s->number, "--");
    write_label(s->month, "");
    for (EventLines &e : s->events) {
      write_label(e.title, "");
      write_label(e.when, "");
    }
    s->day_shown = -1;
    return;
  }
  const auto &slot = info::store().calendar;
  const int day = now.tm_yday * 10000 + now.tm_year;
  const int minute = now.tm_hour * 60 + now.tm_min;
  if (!force && day == s->day_shown && minute == s->minute_shown && slot.revision == s->calendar_revision) return;
  s->day_shown = day;
  s->minute_shown = minute;
  s->calendar_revision = slot.revision;
  write_label(s->weekday, weekday_caps(now.tm_wday));
  write_label(s->number, std::to_string(now.tm_mday).c_str());

  const uint32_t today = calendar::make_date(now.tm_year + 1900, now.tm_mon + 1, now.tm_mday);
  size_t upcoming[2] = {0, 0};
  const size_t count =
      slot.have ? calendar::upcoming_events(slot.data, today, info::epoch_now(), upcoming, s->wide ? 2 : 1) : 0;
  const bool use_12h = panel_uses_12h();

  if (!s->wide) {
    if (count > 0) {
      const info::CalendarEvent &e = slot.data.events[upcoming[0]];
      const std::string line =
          calendar::widget_event_line(e.title.c_str(), e.date == today, e.all_day, local_times(e), use_12h);
      write_label(s->month, line.c_str());
      set_label_colour(s->month, s->text_colour);
    } else {
      write_label(s->month, month_name(now.tm_mon));
      set_label_colour(s->month, s->month_colour);
    }
    return;
  }

  write_label(s->month, month_name(now.tm_mon));
  for (size_t i = 0; i < s->events.size(); ++i) {
    EventLines &e = s->events[i];
    if (i < count) {
      const info::CalendarEvent &event = slot.data.events[upcoming[i]];
      write_label(e.title, event.title.c_str());
      write_label(e.when, calendar::event_row_line(event.date, today, event.all_day, local_times(event), use_12h).c_str());
    } else if (i == 0) {
      // Nothing to list: say why on the first line.
      if (!slot.have) {
        // No calendar data (no companion): the full date instead.
        write_label(e.title, weekday_name(now.tm_wday));
        write_label(e.when, month_year(now.tm_mon, now.tm_year + 1900).c_str());
      } else if (slot.data.calendars == 0) {
        write_label(e.title, "Calendar not set up");
        write_label(e.when, "Add a link in feeds.json");
      } else {
        write_label(e.title, "No events");
        write_label(e.when, "today or tomorrow");
      }
    } else {
      write_label(e.title, "");
      write_label(e.when, "");
    }
  }
}

void destroy(Instance &instance) {
  delete static_cast<State *>(instance.state);
  instance.state = nullptr;
}

}  // namespace

const KindOps &date_ops() {
  static const KindOps ops{Kind::DATE, true, build, layout, update, destroy};
  return ops;
}

}  // namespace espdesktop::widgets
