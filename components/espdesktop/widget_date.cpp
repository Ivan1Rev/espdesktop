// Widget kind `date` (phase P1b, mock-up 02): a calendar leaf.
//
// "WED" in red, the day of the month big, the month underneath ("December";
// "December 2026" on a wide card). The number takes the biggest existing font
// role that fits (110 px on a tall or 2x2 card). It changes once a day; the
// check runs with the other widget updates and writes nothing otherwise.
// Phase P7 can put the next calendar event on the bottom line (mock-up 02).
// A tap opens the calendar sheet when the firmware has one.

#include "widget_card_internal.h"

#include <algorithm>
#include <string>

namespace espdesktop::widgets {
namespace {

constexpr uint32_t RED = 0xFF5E57;  // spec section 1, accent red
constexpr int32_t PAD_X = 10;

struct State {
  lv_obj_t *weekday{nullptr};
  lv_obj_t *number{nullptr};
  lv_obj_t *month{nullptr};
  bool wide{false};
  int day_shown{-1};
};

void build(Instance &instance) {
  auto *s = new State();
  instance.state = s;
  s->weekday = make_label(instance.root);
  s->number = make_label(instance.root);
  s->month = make_label(instance.root);
  for (lv_obj_t *label : {s->weekday, s->number, s->month})
    if (label) lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
}

void layout(Instance &instance) {
  auto *s = static_cast<State *>(instance.state);
  if (!s) return;
  const int32_t width = instance.width, height = instance.height;
  const ClockBindings &b = clock_bindings();
  const lv_font_t *card = instance.fonts.title ? instance.fonts.title : instance.fonts.small;
  const lv_font_t *small = b.small ? b.small : (instance.fonts.small ? instance.fonts.small : card);
  const lv_font_t *body = b.body ? b.body : card;
  // The number: about a third of the card's height (mock-up 02), the biggest
  // role that is not taller.
  const int32_t max_h = std::max<int32_t>(20, height * 36 / 100);
  const lv_font_t *number = nullptr;
  for (const lv_font_t *font : {b.digits_huge, b.huge, b.display, b.display_small, b.title, card}) {
    if (!font) continue;
    number = font;
    if (glyph_top(font, '0') <= max_h && text_px(font, "30") <= width - 2 * PAD_X) break;
  }
  const bool big = number == b.digits_huge && number != nullptr;
  const lv_font_t *label_font = big ? body : small;
  s->wide = width >= height * 3 / 2;
  const int32_t cap = glyph_top(label_font, 'D'), digits = glyph_top(number, '0');
  const int32_t gap = std::max<int32_t>(8, digits / 5);
  const int32_t block = cap + gap + digits + gap + cap + font_descent(label_font);
  const int32_t top = (height - block) / 2;
  const uint32_t background = card_background(instance), text = card_text(instance);
  set_label_colour(s->weekday, RED);
  set_label_colour(s->number, text);
  set_label_colour(s->month, mix(background, text, 200));
  lv_obj_set_style_text_letter_space(s->weekday, 1, LV_PART_MAIN);
  const int32_t inner = width - 2 * PAD_X;
  place_on_baseline(s->weekday, label_font, PAD_X, top + cap, inner);
  place_on_baseline(s->number, number, PAD_X, top + cap + gap + digits, inner);
  place_on_baseline(s->month, label_font, PAD_X, top + cap + gap + digits + gap + cap, inner);
  s->day_shown = -1;
}

void update(Instance &instance, uint32_t, bool force) {
  auto *s = static_cast<State *>(instance.state);
  if (!s) return;
  struct tm now {};
  if (!local_now(now)) {
    write_label(s->weekday, "");
    write_label(s->number, "--");
    write_label(s->month, "");
    s->day_shown = -1;
    return;
  }
  const int day = now.tm_yday * 10000 + now.tm_year;
  if (!force && day == s->day_shown) return;
  s->day_shown = day;
  write_label(s->weekday, weekday_caps(now.tm_wday));
  write_label(s->number, std::to_string(now.tm_mday).c_str());
  const std::string month = s->wide ? month_year(now.tm_mon, now.tm_year + 1900) : month_name(now.tm_mon);
  write_label(s->month, month.c_str());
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
