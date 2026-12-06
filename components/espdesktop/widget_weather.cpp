// Widget kind `weather` (phase P3, mock-up 02): the weather the Linux
// companion sends (info feed, info_state.h).
//
// Phase N15 (owner's note 16): by default the card is MINIMAL: today's
// temperature big in the middle, and one small line under it with a small
// condition icon and the place (or today's high / low when the companion
// sends no place). The option `widget_details` ("Show details") brings back
// the P3 look described below.
//
// Wide card (2x1, mock-up 02): the condition icon, the temperature big with a
// small unit, "Sunny · 26° / 18°" under it, and at the right a small
// "Tomorrow" column (icon, label, high). Small card (1x1, also tall cards):
// icon, temperature, wording. Big card (2x2): the wide block without the
// right column on top and a Yesterday / Today / Tomorrow row under it.
//
// No data yet: a "cloud off" icon and "No weather data" (wide cards add why).
// Older than 2 hours: the values stay but are dimmed, with an "old" hint;
// never a temperature that looks live when it is not.
//
// Redraws only when the store's weather revision, the stale / no-data state,
// the companion connection (for the no-data reason) or the age hint (hourly)
// changes. A tap opens the weather sheet (button_grid_basic_action_driver.h).

#include "widget_card_internal.h"

#include <algorithm>
#include <array>
#include <string>

#include "companion_runtime_access.h"
#include "info_feed.h"
#include "weather_logic.h"

namespace espdesktop::widgets {
namespace {

constexpr int32_t PAD = 12;
constexpr int32_t ICON_GAP = 8;
constexpr uint32_t DIM_AMOUNT = 120;  // stale values: this much of the text colour over the card

struct DayColumn {
  lv_obj_t *label{nullptr};
  lv_obj_t *icon{nullptr};
  lv_obj_t *temps{nullptr};
};

struct State {
  bool minimal{true};  // phase N15 default; false with widget_details
  const lv_font_t *minimal_font{nullptr};
  int32_t line_y{0};   // minimal: the small line's top
  weather::WidgetLayout layout{weather::WidgetLayout::COMPACT};
  lv_obj_t *icon{nullptr};
  lv_obj_t *number{nullptr};   // "24" (wide / large) or "24°" (compact)
  lv_obj_t *unit{nullptr};     // "°C" (wide / large)
  lv_obj_t *line{nullptr};     // summary / wording / hint
  lv_obj_t *line2{nullptr};    // no data: the reason (wide / large)
  lv_obj_t *tomorrow_icon{nullptr};
  lv_obj_t *tomorrow_label{nullptr};
  lv_obj_t *tomorrow_high{nullptr};
  std::array<DayColumn, 3> days{};
  lv_obj_t *separator{nullptr};
  // Geometry kept from layout() for the parts placed by their text width.
  int32_t text_x{0};
  int32_t text_right{0};
  int32_t number_baseline{0};
  int32_t line_baseline{0};  // compact: the wording's baseline
  int32_t block_center_x{0};  // large: the top block is centred on this
  // What is drawn now.
  uint32_t revision{0};
  weather::Shown shown{weather::Shown::NO_DATA};
  bool connected{false};
  uint32_t age_hours{0};
  bool drawn{false};
};

struct Fonts {
  const lv_font_t *icon;        // 44 px
  const lv_font_t *icon_small;  // 24 px (or the 44 px one)
  const lv_font_t *number;      // Light 40
  const lv_font_t *body;        // 22
  const lv_font_t *small;       // 18
};

Fonts fonts_for(const Instance &instance) {
  const ClockBindings &b = clock_bindings();
  Fonts f{};
  f.small = b.small ? b.small : instance.fonts.small;
  f.body = b.body ? b.body : (instance.fonts.title ? instance.fonts.title : f.small);
  f.number = b.display_small ? b.display_small : (b.title ? b.title : f.body);
  f.icon = instance.fonts.icon ? instance.fonts.icon : f.body;
  f.icon_small = small_icon_font() ? small_icon_font() : f.icon;
  return f;
}

lv_obj_t *centred_label(lv_obj_t *parent) {
  lv_obj_t *label = make_label(parent);
  if (label) lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  return label;
}

void build(Instance &instance) {
  auto *s = new State();
  instance.state = s;
  lv_obj_t *root = instance.root;
  s->icon = centred_label(root);
  s->number = make_label(root);
  s->unit = make_label(root);
  s->line = make_label(root);
  s->line2 = make_label(root);
  s->tomorrow_icon = centred_label(root);
  s->tomorrow_label = centred_label(root);
  s->tomorrow_high = centred_label(root);
  for (DayColumn &day : s->days) {
    day.label = centred_label(root);
    day.icon = centred_label(root);
    day.temps = centred_label(root);
  }
  s->separator = make_plain(root);
}

uint32_t age_seconds(const info::Weather &w) {
  const uint32_t epoch = info::epoch_now();
  if (epoch == 0 || w.updated == 0 || epoch <= w.updated) return 0;
  return epoch - w.updated;
}

// Puts an icon label of `font` with its glyph box centred on (cx, cy).
void place_icon(lv_obj_t *label, const lv_font_t *font, int32_t cx, int32_t cy) {
  if (!label || !font) return;
  const int32_t h = lv_font_get_line_height(font);
  lv_obj_set_style_text_font(label, font, LV_PART_MAIN);
  lv_obj_set_size(label, h + 8, h);
  lv_obj_set_pos(label, cx - (h + 8) / 2, cy - h / 2);
}

// Minimal (phase N15): the temperature in the biggest light font that fits,
// centred, and the small line under it.
void layout_minimal(Instance &instance, State *s, const Fonts &f) {
  const int32_t width = instance.width, height = instance.height;
  for (lv_obj_t *obj : {s->unit, s->line2, s->tomorrow_icon, s->tomorrow_label, s->tomorrow_high, s->separator})
    set_obj_hidden(obj, true);
  for (DayColumn &day : s->days)
    for (lv_obj_t *obj : {day.label, day.icon, day.temps}) set_obj_hidden(obj, true);
  const ClockBindings &b = clock_bindings();
  const int32_t line_h = lv_font_get_line_height(f.small);
  const int32_t gap = 8;
  const lv_font_t *font = f.number;
  for (const lv_font_t *candidate : {b.huge, b.display, b.display_small}) {
    if (!candidate) continue;
    const int32_t digits = glyph_top(candidate, '0');
    if (text_px(candidate, "-88\xC2\xB0") <= width - 16 && digits + gap + line_h <= height - 16) {
      font = candidate;
      break;
    }
  }
  s->minimal_font = font;
  const int32_t digits = glyph_top(font, '0');
  const int32_t top = std::max<int32_t>(4, (height - (digits + gap + line_h)) / 2);
  s->number_baseline = top + digits;
  s->line_y = s->number_baseline + gap + 2;
  lv_obj_set_style_text_font(s->number, font, LV_PART_MAIN);
  place_on_baseline(s->number, font, 4, s->number_baseline, width - 8);
  lv_obj_set_style_text_align(s->number, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  lv_obj_set_style_text_font(s->line, f.small, LV_PART_MAIN);
  lv_label_set_long_mode(s->line, LV_LABEL_LONG_MODE_DOTS);
  lv_obj_set_style_text_align(s->line, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
  lv_obj_set_style_text_font(s->icon, f.icon_small, LV_PART_MAIN);
  s->drawn = false;
}

// Minimal: icon + text of the small line, centred together under the number.
void place_minimal_line(Instance &instance, State *s, const Fonts &f, bool with_icon) {
  const int32_t width = instance.width;
  const int32_t icon_h = lv_font_get_line_height(f.icon_small);
  const int32_t icon_w = with_icon ? icon_h + 8 : 0;
  const int32_t text_w = std::min<int32_t>(text_px(f.small, lv_label_get_text(s->line)) + 2,
                                           width - 16 - icon_w);
  const int32_t left = std::max<int32_t>(8, (width - icon_w - text_w) / 2);
  const int32_t line_h = lv_font_get_line_height(f.small);
  lv_obj_set_size(s->line, std::max<int32_t>(1, text_w), line_h);
  lv_obj_set_pos(s->line, left + icon_w, s->line_y);
  set_obj_hidden(s->icon, !with_icon);
  if (with_icon) {
    lv_obj_set_size(s->icon, icon_h + 4, icon_h);
    lv_obj_set_pos(s->icon, left, s->line_y + (line_h - icon_h) / 2);
  }
}

void draw_minimal(Instance &instance, State *s, const info::Slot<info::Weather> &slot) {
  const Fonts f = fonts_for(instance);
  const uint32_t background = card_background(instance), text = card_text(instance);
  const bool dim = s->shown == weather::Shown::STALE;
  const uint32_t primary = dim ? mix(background, text, DIM_AMOUNT) : text;
  const uint32_t secondary = mix(background, text, dim ? 90 : 170);
  set_obj_hidden(s->line, false);
  if (s->shown == weather::Shown::NO_DATA) {
    write_label(s->number, "\xE2\x80\x93\xC2\xB0");
    set_label_colour(s->number, secondary);
    write_label(s->icon, weather::ICON_NO_DATA);
    set_label_colour(s->icon, secondary);
    write_label(s->line, "No weather data");
    set_label_colour(s->line, secondary);
    place_minimal_line(instance, s, f, true);
    return;
  }
  const info::Weather &w = slot.data;
  const weather::Look look = weather::look(w.code, w.is_day);
  write_label(s->number, weather::degrees(w.temp).c_str());
  set_label_colour(s->number, primary);
  write_label(s->icon, look.icon);
  set_label_colour(s->icon, look.sun ? (dim ? mix(background, weather::SUN_YELLOW, DIM_AMOUNT) : weather::SUN_YELLOW)
                                     : secondary);
  std::string line;
  if (dim) line = weather::stale_hint(w, true, age_seconds(w));
  else if (!w.location.empty()) line = w.location.c_str();
  else if (const info::WeatherDay *today = w.day(0)) line = weather::high_low(today->high, today->low);
  else line = look.text;
  write_label(s->line, line.c_str());
  set_label_colour(s->line, secondary);
  place_minimal_line(instance, s, f, true);
}

void layout(Instance &instance) {
  auto *s = static_cast<State *>(instance.state);
  if (!s) return;
  const Fonts f = fonts_for(instance);
  const int32_t width = instance.width, height = instance.height;
  s->minimal = !option_flag(instance.options, "widget_details");
  if (s->minimal) {
    layout_minimal(instance, s, f);
    return;
  }
  s->layout = weather::widget_layout(width, height);
  const bool wide = s->layout == weather::WidgetLayout::WIDE;
  const bool large = s->layout == weather::WidgetLayout::LARGE;

  // Everything of the other arrangements is hidden.
  set_obj_hidden(s->unit, s->layout == weather::WidgetLayout::COMPACT);
  for (lv_obj_t *obj : {s->tomorrow_icon, s->tomorrow_label, s->tomorrow_high}) set_obj_hidden(obj, !wide);
  for (DayColumn &day : s->days)
    for (lv_obj_t *obj : {day.label, day.icon, day.temps}) set_obj_hidden(obj, !large);
  set_obj_hidden(s->separator, !large);
  set_obj_hidden(s->line2, true);

  if (s->layout == weather::WidgetLayout::COMPACT) {
    // Icon, "24°", wording: stacked and centred.
    const int32_t icon_h = lv_font_get_line_height(f.icon);
    const int32_t digits = glyph_top(f.number, '0');
    const int32_t gap = 6;
    const int32_t line_h = glyph_top(f.small, 'S') + font_descent(f.small);
    const int32_t block = icon_h + gap + digits + gap + 4 + line_h;
    const int32_t top = std::max<int32_t>(4, (height - block) / 2);
    place_icon(s->icon, f.icon, width / 2, top + icon_h / 2);
    const int32_t baseline = top + icon_h + gap + digits;
    s->number_baseline = baseline;
    s->line_baseline = baseline + gap + 4 + glyph_top(f.small, 'S');
    place_on_baseline(s->number, f.number, 4, baseline, width - 8);
    lv_obj_set_style_text_align(s->number, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    place_on_baseline(s->line, f.small, 6, baseline + gap + 4 + glyph_top(f.small, 'S'), width - 12);
    lv_obj_set_style_text_align(s->line, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_label_set_long_mode(s->line, LV_LABEL_LONG_MODE_DOTS);
    // No data: the second line is not used on a small card.
  } else {
    // The block: icon at the left, the number + unit, the summary under them.
    const int32_t top_h = large ? height * 52 / 100 : height;
    const int32_t icon_w = lv_font_get_line_height(f.icon);
    const int32_t digits = glyph_top(f.number, '0');
    const int32_t line_gap = 10;
    const int32_t line_cap = glyph_top(f.small, 'S');
    const int32_t block_h = digits + line_gap + line_cap;
    const int32_t number_baseline = (top_h - block_h) / 2 + digits;
    s->number_baseline = number_baseline;
    int32_t right_column = 0;
    if (wide) right_column = std::max<int32_t>(text_px(f.small, "Tomorrow"), 60);
    int32_t icon_cx = PAD + icon_w / 2;
    s->text_x = PAD + icon_w + ICON_GAP;
    s->text_right = width - PAD - (wide ? right_column + 6 : 0);
    if (large) {
      // Centre icon + text on the card: the text is about as wide as its line.
      const int32_t text_w = std::min<int32_t>(text_px(f.small, "Partly cloudy \xC2\xB7 26\xC2\xB0 / 18\xC2\xB0"),
                                               width - 2 * PAD - icon_w - ICON_GAP);
      const int32_t total = icon_w + ICON_GAP + text_w;
      const int32_t left = std::max<int32_t>(PAD, (width - total) / 2);
      icon_cx = left + icon_w / 2;
      s->text_x = left + icon_w + ICON_GAP;
      s->text_right = std::min<int32_t>(width - PAD, s->text_x + text_w);
    }
    place_icon(s->icon, f.icon, icon_cx, (top_h - block_h) / 2 + block_h / 2);
    place_on_baseline(s->number, f.number, s->text_x, number_baseline, s->text_right - s->text_x);
    lv_obj_set_style_text_align(s->number, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
    // The unit is placed by the number's width in update().
    place_on_baseline(s->unit, f.small, s->text_x, number_baseline, 40);
    place_on_baseline(s->line, f.small, s->text_x, number_baseline + line_gap + line_cap,
                      std::max<int32_t>(20, s->text_right - s->text_x));
    lv_obj_set_style_text_align(s->line, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
    lv_label_set_long_mode(s->line, LV_LABEL_LONG_MODE_DOTS);
    place_on_baseline(s->line2, f.small, s->text_x, number_baseline + line_gap + line_cap,
                      std::max<int32_t>(20, width - PAD - s->text_x));
    lv_label_set_long_mode(s->line2, LV_LABEL_LONG_MODE_DOTS);

    if (wide) {
      // "Tomorrow" column (mock-up 02: icon, label, high).
      const int32_t cx = width - PAD - right_column / 2;
      const int32_t small_icon_h = lv_font_get_line_height(f.icon_small);
      const int32_t label_cap = glyph_top(f.small, 'T');
      const int32_t high_cap = glyph_top(f.body, '2');
      const int32_t column_h = small_icon_h + 6 + label_cap + 8 + high_cap;
      const int32_t ctop = (height - column_h) / 2;
      place_icon(s->tomorrow_icon, f.icon_small, cx, ctop + small_icon_h / 2);
      const int32_t label_base = ctop + small_icon_h + 6 + label_cap;
      place_on_baseline(s->tomorrow_label, f.small, cx - right_column / 2 - 4, label_base, right_column + 8);
      place_on_baseline(s->tomorrow_high, f.body, cx - right_column / 2 - 4, label_base + 8 + high_cap,
                        right_column + 8);
    }
    if (large) {
      // Hairline and the three-day row in the lower part.
      const uint32_t background = card_background(instance), text = card_text(instance);
      lv_obj_set_style_bg_color(s->separator, lv_color_hex(mix(background, text, 40)), LV_PART_MAIN);
      lv_obj_set_style_bg_opa(s->separator, LV_OPA_COVER, LV_PART_MAIN);
      lv_obj_set_size(s->separator, width - 2 * PAD, 1);
      lv_obj_set_pos(s->separator, PAD, top_h);
      const int32_t row_top = top_h + 10;
      const int32_t row_h = height - row_top - 8;
      const int32_t column_w = (width - 2 * PAD) / 3;
      const int32_t small_icon_h = lv_font_get_line_height(f.icon_small);
      const int32_t label_cap = glyph_top(f.small, 'Y');
      const int32_t temps_cap = glyph_top(f.small, '2');
      const int32_t column_h = label_cap + 10 + small_icon_h + 6 + temps_cap;
      const int32_t ctop = row_top + std::max<int32_t>(0, (row_h - column_h) / 2);
      for (size_t i = 0; i < s->days.size(); ++i) {
        DayColumn &day = s->days[i];
        const int32_t x = PAD + static_cast<int32_t>(i) * column_w;
        place_on_baseline(day.label, f.small, x, ctop + label_cap, column_w);
        place_icon(day.icon, f.icon_small, x + column_w / 2, ctop + label_cap + 10 + small_icon_h / 2);
        place_on_baseline(day.temps, f.small, x, ctop + label_cap + 10 + small_icon_h + 6 + temps_cap, column_w);
      }
    }
  }
  s->drawn = false;
}


void draw(Instance &instance, State *s, const info::Slot<info::Weather> &slot) {
  const Fonts f = fonts_for(instance);
  const uint32_t background = card_background(instance), text = card_text(instance);
  const bool dim = s->shown == weather::Shown::STALE;
  const uint32_t primary = dim ? mix(background, text, DIM_AMOUNT) : text;
  const uint32_t secondary = mix(background, text, dim ? 90 : 170);
  const bool compact = s->layout == weather::WidgetLayout::COMPACT;
  const bool wide = s->layout == weather::WidgetLayout::WIDE;
  const bool large = s->layout == weather::WidgetLayout::LARGE;

  if (s->shown == weather::Shown::NO_DATA) {
    write_label(s->icon, weather::ICON_NO_DATA);
    set_label_colour(s->icon, secondary);
    set_obj_hidden(s->unit, true);
    for (lv_obj_t *obj : {s->tomorrow_icon, s->tomorrow_label, s->tomorrow_high}) set_obj_hidden(obj, true);
    for (DayColumn &day : s->days)
      for (lv_obj_t *obj : {day.label, day.icon, day.temps}) set_obj_hidden(obj, true);
    set_obj_hidden(s->separator, true);
    if (compact) {
      // Two short lines under the icon: "No weather" just above "data".
      place_on_baseline(s->number, f.small, 4, s->line_baseline - lv_font_get_line_height(f.small), instance.width - 8);
      write_label(s->number, "No weather");
      write_label(s->line, "data");
      set_label_colour(s->number, secondary);
      set_label_colour(s->line, secondary);
      return;
    }
    lv_obj_set_style_text_font(s->number, f.body, LV_PART_MAIN);
    lv_obj_set_width(s->number, std::max<int32_t>(20, instance.width - PAD - s->text_x));
    write_label(s->number, "No weather data");
    set_label_colour(s->number, text);
    set_obj_hidden(s->line, true);
    set_obj_hidden(s->line2, false);
    write_label(s->line2, s->connected ? "Waiting for the companion" : "Companion not connected");
    set_label_colour(s->line2, secondary);
    return;
  }

  // Data (live or stale).
  const info::Weather &w = slot.data;
  const weather::Look look = weather::look(w.code, w.is_day);
  set_obj_hidden(s->line, false);
  set_obj_hidden(s->line2, true);
  write_label(s->icon, look.icon);
  set_label_colour(s->icon, look.sun ? (dim ? mix(background, weather::SUN_YELLOW, DIM_AMOUNT) : weather::SUN_YELLOW)
                                     : primary);
  lv_obj_set_style_text_font(s->number, f.number, LV_PART_MAIN);
  set_label_colour(s->number, primary);
  set_label_colour(s->line, secondary);
  const uint32_t age = age_seconds(w);
  if (compact) {
    place_on_baseline(s->number, f.number, 4, s->number_baseline, instance.width - 8);
    write_label(s->number, weather::degrees(w.temp).c_str());
    const std::string line = dim ? weather::stale_hint(w, true, age) : std::string(look.text);
    write_label(s->line, line.c_str());
    return;
  }
  lv_obj_set_width(s->number, std::max<int32_t>(20, s->text_right - s->text_x));
  const std::string number = std::to_string(w.temp);
  write_label(s->number, number.c_str());
  // The unit right after the digits, on their baseline.
  set_obj_hidden(s->unit, false);
  write_label(s->unit, weather::unit_suffix(w.unit).c_str());
  set_label_colour(s->unit, secondary);
  const int32_t unit_x = s->text_x + text_px(f.number, number.c_str()) + 2;
  lv_obj_set_x(s->unit, unit_x);
  // The unit sits high, as in the mock-up: its top near the digits' top.
  lv_obj_set_y(s->unit, s->number_baseline - glyph_top(f.number, '0') - (font_baseline(f.small) - glyph_top(f.small, 'C')) + 4);
  // The longest form that fits the column: "Sunny · 26° / 18°" (+ " · 3 h
  // old" when stale), then without the wording (the icon says it), then the
  // age alone.
  const int32_t room = s->text_right - s->text_x;
  std::string line;
  for (const std::string &candidate : weather::wide_lines(w, dim, age)) {
    line = candidate;
    if (text_px(f.small, candidate.c_str()) <= room) break;
  }
  write_label(s->line, line.c_str());

  if (wide) {
    const info::WeatherDay *tomorrow = w.day(1);
    for (lv_obj_t *obj : {s->tomorrow_icon, s->tomorrow_label, s->tomorrow_high}) set_obj_hidden(obj, !tomorrow);
    if (tomorrow) {
      const weather::Look t = weather::look(tomorrow->code, true);
      write_label(s->tomorrow_icon, t.icon);
      set_label_colour(s->tomorrow_icon,
                       t.sun ? (dim ? mix(background, weather::SUN_YELLOW, DIM_AMOUNT) : weather::SUN_YELLOW) : secondary);
      write_label(s->tomorrow_label, "Tomorrow");
      set_label_colour(s->tomorrow_label, primary);
      write_label(s->tomorrow_high, weather::degrees(tomorrow->high).c_str());
      set_label_colour(s->tomorrow_high, primary);
    }
  }
  if (large) {
    set_obj_hidden(s->separator, false);
    for (size_t i = 0; i < s->days.size(); ++i) {
      DayColumn &day = s->days[i];
      const int offset = static_cast<int>(i) - 1;
      const info::WeatherDay *d = w.day(offset);
      for (lv_obj_t *obj : {day.label, day.icon, day.temps}) set_obj_hidden(obj, d == nullptr);
      if (!d) continue;
      const weather::Look l = weather::look(d->code, true);
      write_label(day.label, weather::day_label(offset));
      set_label_colour(day.label, offset == 0 ? primary : secondary);
      write_label(day.icon, l.icon);
      set_label_colour(day.icon, l.sun ? (dim ? mix(background, weather::SUN_YELLOW, DIM_AMOUNT) : weather::SUN_YELLOW)
                                       : primary);
      const std::string temps = weather::degrees(d->high) + "  " + weather::degrees(d->low);
      write_label(day.temps, temps.c_str());
      set_label_colour(day.temps, primary);
    }
  }
}

void update(Instance &instance, uint32_t now_ms, bool force) {
  (void) now_ms;
  auto *s = static_cast<State *>(instance.state);
  if (!s) return;
  const auto &slot = info::store().weather;
  const bool stale = info::weather_stale();
  const weather::Shown shown = weather::shown_state(slot.have, stale);
  const bool connected = companion_runtime_service().connected();
  const uint32_t age_hours = shown == weather::Shown::STALE ? age_seconds(slot.data) / 3600u : 0;
  if (!force && s->drawn && slot.revision == s->revision && shown == s->shown &&
      (shown != weather::Shown::NO_DATA || connected == s->connected) && age_hours == s->age_hours)
    return;
  s->revision = slot.revision;
  s->shown = shown;
  s->connected = connected;
  s->age_hours = age_hours;
  s->drawn = true;
  if (s->minimal) draw_minimal(instance, s, slot);
  else draw(instance, s, slot);
}

void destroy(Instance &instance) {
  delete static_cast<State *>(instance.state);
  instance.state = nullptr;
}

}  // namespace

const KindOps &weather_ops() {
  static const KindOps ops{Kind::WEATHER, true, build, layout, update, destroy};
  return ops;
}

}  // namespace espdesktop::widgets
