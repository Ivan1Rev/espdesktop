// Widget kind `clock` (phase P1b, mock-up 02): the digital time.
//
// Wide card (mock-up 02): big time, smaller seconds and AM / PM after it on
// the same baseline, the date "Wednesday 2 December" underneath. Narrow card:
// the time, the seconds and AM / PM on a smaller line under it, the date
// "Wed 2 Dec". The size is the biggest of a few existing font roles that fits
// the card (choose_clock_layout in widget_card_logic.h), so tall and 2x2
// cards get a bigger time.
//
// Options: widget_seconds, widget_am_pm (12-hour time with AM / PM, whatever
// the panel's clock format), widget_no_date. Without AM / PM the time follows
// the panel's 12 / 24-hour setting and timezone.
//
// Redraws: the seconds label once a second (its own few pixels), the time
// label once a minute, the date once a day. Nothing while the display is off,
// in the clock screensaver, under a sheet or a pop-up, or while the card is
// not on screen (widgets::loop). The seconds hide while the screensaver dims
// the display. A tap opens the calendar sheet when the firmware has one.

#include "widget_card_internal.h"

#include <algorithm>
#include <string>

namespace espdesktop::widgets {
namespace {

constexpr int32_t PAD_X = 12;
constexpr int32_t PAD_Y = 10;
constexpr size_t TIER_COUNT = 6;

struct Fonts {
  const lv_font_t *main{nullptr};
  const lv_font_t *second{nullptr};
  const lv_font_t *suffix{nullptr};
  const lv_font_t *date{nullptr};
};

struct State {
  bool seconds{false};
  bool am_pm{false};
  bool date{true};
  lv_obj_t *time{nullptr};
  lv_obj_t *second{nullptr};
  lv_obj_t *suffix{nullptr};
  lv_obj_t *date_label{nullptr};
  Fonts fonts{};
  ClockArrangement arrangement{ClockArrangement::INLINE};
  bool long_date{false};
  int32_t gap{8};
  int32_t baseline{0};       // of the time
  int32_t line2_baseline{0};  // of the seconds / AM-PM line (stacked)
  int32_t second_w{0};
  int32_t suffix_gap{0};
  int32_t suffix_w{0};
  int32_t placed_main_w{-1};
  int day_shown{-1};  // tm_yday * 10000 + year of the date shown
};

const lv_font_t *or_else(const lv_font_t *font, const lv_font_t *fallback) { return font ? font : fallback; }

// Biggest first. The 110 px font only has digits and the colon: fine for the
// time and the seconds.
void tier_fonts(const Instance &instance, Fonts out[TIER_COUNT]) {
  const ClockBindings &b = clock_bindings();
  const lv_font_t *card = instance.fonts.title ? instance.fonts.title : instance.fonts.small;
  const lv_font_t *small = or_else(b.small, instance.fonts.small ? instance.fonts.small : card);
  const lv_font_t *body = or_else(b.body, card);
  out[0] = {b.digits_huge, b.display, b.title, b.body};
  out[1] = {b.huge, b.title, body, body};
  out[2] = {b.display, b.title, body, small};
  out[3] = {b.display_small, body, small, small};
  out[4] = {b.title, small, small, small};
  out[5] = {card, small, small, small};
}

int32_t widest_main(const lv_font_t *font) { return text_px(font, "00:00"); }

int32_t suffix_width(const lv_font_t *font) { return std::max(text_px(font, "AM"), text_px(font, "PM")); }

ClockTier measure(const Fonts &f, bool long_date_wanted) {
  ClockTier t;
  if (!f.main || !f.second || !f.suffix || !f.date) return t;
  t.available = true;
  t.main_w = widest_main(f.main) + 2;
  t.main_h = glyph_top(f.main, '0');
  t.second_w = text_px(f.second, ":00") + 2;
  t.second_h = glyph_top(f.second, '0');
  t.suffix_w = std::max<int32_t>(4, t.main_h / 8) + suffix_width(f.suffix) + 2;
  // The narrow date is the minimum; the long one is used when it fits.
  t.date_w = text_px(f.date, long_date_wanted ? "Wednesday 30 September" : "Wed 30 Sep");
  t.date_h = glyph_top(f.date, 'D') + font_descent(f.date);
  t.gap = std::max<int32_t>(6, t.main_h * 3 / 10);
  return t;
}

void build(Instance &instance) {
  auto *s = new State();
  instance.state = s;
  s->seconds = option_flag(instance.options, "widget_seconds");
  s->am_pm = option_flag(instance.options, "widget_am_pm");
  s->date = !option_flag(instance.options, "widget_no_date");
  s->time = make_label(instance.root);
  s->second = s->seconds ? make_label(instance.root) : nullptr;
  s->suffix = s->am_pm ? make_label(instance.root) : nullptr;
  s->date_label = s->date ? make_label(instance.root) : nullptr;
  if (s->date_label) lv_obj_set_style_text_align(s->date_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
}

// Puts the labels for the time text now shown (its width moves the group so
// it stays centred: "9:59" -> "10:00" in 12-hour time).
void place(Instance &instance, State &s) {
  const int32_t width = instance.width;
  const char *text = lv_label_get_text(s.time);
  const int32_t main_w = text_px(s.fonts.main, text ? text : "") + 2;
  s.placed_main_w = main_w;
  const bool line2 = s.seconds || s.am_pm;
  const int32_t second_w = s.seconds ? s.second_w : 0;
  const int32_t suffix_w = s.am_pm ? s.suffix_gap + s.suffix_w : 0;
  int32_t x;
  if (s.arrangement == ClockArrangement::INLINE) {
    x = (width - (main_w + second_w + suffix_w)) / 2;
    place_on_baseline(s.time, s.fonts.main, x, s.baseline, main_w);
    x += main_w;
    if (s.second) place_on_baseline(s.second, s.fonts.second, x, s.baseline, s.second_w);
    x += second_w;
    if (s.suffix) place_on_baseline(s.suffix, s.fonts.suffix, x + s.suffix_gap, s.baseline, s.suffix_w);
  } else {
    place_on_baseline(s.time, s.fonts.main, (width - main_w) / 2, s.baseline, main_w);
    if (line2) {
      x = (width - (second_w + suffix_w)) / 2;
      if (s.second) place_on_baseline(s.second, s.fonts.second, x, s.line2_baseline, s.second_w);
      x += second_w;
      if (s.suffix) place_on_baseline(s.suffix, s.fonts.suffix, x + s.suffix_gap, s.line2_baseline, s.suffix_w);
    }
  }
}

void layout(Instance &instance) {
  auto *s = static_cast<State *>(instance.state);
  if (!s) return;
  const int32_t avail_w = instance.width - 2 * PAD_X;
  const int32_t avail_h = instance.height - 2 * PAD_Y;
  Fonts fonts[TIER_COUNT];
  tier_fonts(instance, fonts);
  ClockTier tiers[TIER_COUNT];
  for (size_t i = 0; i < TIER_COUNT; ++i) tiers[i] = measure(fonts[i], false);
  // Mock-up 02: the time is about a third of the card's height.
  const int32_t max_main_h = std::max<int32_t>(24, instance.height * 34 / 100);
  ClockChoice choice = choose_clock_layout(tiers, TIER_COUNT, avail_w, avail_h, max_main_h, s->seconds, s->am_pm,
                                           s->date);
  if (choice.tier < 0) {
    // Nothing fits (a very small card): the smallest fonts, stacked.
    choice.tier = static_cast<int>(TIER_COUNT) - 1;
    choice.arrangement = ClockArrangement::STACKED;
  }
  const ClockTier &t = tiers[choice.tier];
  s->fonts = fonts[choice.tier];
  s->arrangement = choice.arrangement;
  s->long_date = s->date && measure(s->fonts, true).date_w <= avail_w;
  s->gap = t.gap;
  s->second_w = t.second_w;
  s->suffix_w = suffix_width(s->fonts.suffix) + 2;
  s->suffix_gap = t.suffix_w - s->suffix_w;
  const int32_t block = clock_block_height(t, s->arrangement, s->seconds, s->am_pm, s->date);
  const int32_t top = (instance.height - block) / 2;
  s->baseline = top + t.main_h;
  int32_t below = s->baseline;
  if (s->arrangement == ClockArrangement::STACKED && (s->seconds || s->am_pm)) {
    s->line2_baseline = s->baseline + t.gap + t.second_h;
    below = s->line2_baseline;
  }
  // Colours: the card's text colour; the seconds, AM / PM and the date a
  // little dimmer (mock-up 02).
  const uint32_t background = card_background(instance), text = card_text(instance);
  set_label_colour(s->time, text);
  set_label_colour(s->second, mix(background, text, 160));
  set_label_colour(s->suffix, mix(background, text, 160));
  set_label_colour(s->date_label, mix(background, text, 215));
  if (s->date_label) {
    const int32_t cap = glyph_top(s->fonts.date, 'D');
    place_on_baseline(s->date_label, s->fonts.date, PAD_X, below + t.gap + cap, avail_w);
  }
  s->day_shown = -1;
  place(instance, *s);
}

void update(Instance &instance, uint32_t, bool force) {
  auto *s = static_cast<State *>(instance.state);
  if (!s || !s->time) return;
  struct tm now {};
  const bool valid = local_now(now);
  if (!valid) {
    write_label(s->time, CLOCK_UNKNOWN);
    if (s->second) write_label(s->second, "");
    if (s->suffix) write_label(s->suffix, "");
    if (s->date_label) write_label(s->date_label, "");
    s->day_shown = -1;
  } else {
    const bool use_12h = clock_uses_12h(panel_uses_12h(), s->am_pm);
    const ClockParts parts = clock_parts(now.tm_hour, now.tm_min, now.tm_sec, use_12h, s->am_pm);
    write_label(s->time, parts.main);
    if (s->second) {
      // Dimmed by the screensaver: no ticking, so no seconds.
      const bool live = seconds_live();
      set_obj_hidden(s->second, !live);
      if (live) write_label(s->second, parts.seconds);
    }
    if (s->suffix) write_label(s->suffix, parts.suffix);
    const int day = now.tm_yday * 10000 + now.tm_year;
    if (s->date_label && (force || day != s->day_shown)) {
      s->day_shown = day;
      const std::string date = s->long_date ? long_date(now.tm_wday, now.tm_mday, now.tm_mon)
                                            : short_date(now.tm_wday, now.tm_mday, now.tm_mon);
      write_label(s->date_label, date.c_str());
    }
  }
  const char *text = lv_label_get_text(s->time);
  if (text_px(s->fonts.main, text ? text : "") + 2 != s->placed_main_w) place(instance, *s);
}

void destroy(Instance &instance) {
  delete static_cast<State *>(instance.state);
  instance.state = nullptr;
}

}  // namespace

const KindOps &clock_ops() {
  static const KindOps ops{Kind::CLOCK, true, build, layout, update, destroy};
  return ops;
}

}  // namespace espdesktop::widgets
