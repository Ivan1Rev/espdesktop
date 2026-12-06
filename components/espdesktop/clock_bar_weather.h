#pragma once

// Clock-bar weather slot (fork add-on, phase P3, mock-up 01): with the panel
// setting `screen_clock_bar_weather` on, the home pages' clock bar shows the
// weather icon, the temperature and the place at its left (sun icon, "24°", "London").
// The time follows it (or sits in the middle with `screen_clock_bar_time_centered`).
// The place is drawn in a lighter tone, the sun icon yellow.
// Hidden on folder / app pages (their title takes the left of the bar), while
// the bar is hidden, and while there is no weather data. Stale data (older than
// 2 hours) is dimmed.
//
// Two labels on LVGL's top layer, created on first use. Laid out by the stock
// script clock_bar_apply (common/config/display.yaml) through
// clock_bar_weather_apply(); new data only rewrites the text, and asks for the
// layout again (the bound callback) when its width changed. Main loop only.

#include <algorithm>
#include <cstdint>
#include <string>

#include "esphome/components/lvgl/lvgl_esphome.h"

#include "info_feed.h"
#include "weather_logic.h"

namespace espdesktop::clock_bar_weather {

struct Slot {
  lv_obj_t *icon{nullptr};
  lv_obj_t *temp{nullptr};
  lv_obj_t *place{nullptr};
  bool shown{false};
  uint32_t revision{0};
  bool stale{false};
  int32_t width{0};
  // The widths write() gave the labels: LVGL applies a new width only at its
  // next layout pass, so the positions are computed from these (N15 fix: the
  // labels overlapped once clock_bar_apply stopped running twice a second).
  int32_t icon_w{0};
  int32_t temp_w{0};
  int32_t temp_x{0};
  int32_t label_y{0};
  lv_color_t bar_colour{};
  void (*relayout)(){nullptr};
  bool (*enabled)(){nullptr};
};

inline Slot &slot() {
  static Slot s;
  return s;
}

// From YAML at boot: `relayout` runs clock_bar_apply, `enabled` reads the
// setting's switch.
inline void bind(void (*relayout)(), bool (*enabled)()) {
  slot().relayout = relayout;
  slot().enabled = enabled;
}

inline constexpr int32_t ICON_TEXT_GAP = 4;
inline constexpr int32_t PLACE_GAP = 8;
inline constexpr int32_t MAX_PLACE_WIDTH = 110;
inline constexpr lv_opa_t STALE_OPA = 128;
inline constexpr lv_opa_t PLACE_OPA = 150;

inline lv_obj_t *make_label() {
  lv_obj_t *label = lv_label_create(lv_layer_top());
  if (!label) return nullptr;
  lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(label, LV_OBJ_FLAG_HIDDEN);
  lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_CLIP);
  lv_label_set_text(label, "");
  return label;
}

inline void set_hidden(lv_obj_t *obj, bool hidden) {
  if (obj && lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) != hidden) {
    if (hidden) lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
  }
}

inline void set_font(lv_obj_t *obj, const lv_font_t *font) {
  if (obj && lv_obj_get_style_text_font(obj, LV_PART_MAIN) != font)
    lv_obj_set_style_text_font(obj, font, LV_PART_MAIN);
}

inline void set_colour(lv_obj_t *obj, lv_color_t colour) {
  if (obj && !lv_color_eq(lv_obj_get_style_text_color(obj, LV_PART_MAIN), colour))
    lv_obj_set_style_text_color(obj, colour, LV_PART_MAIN);
}

inline void set_opa(lv_obj_t *obj, lv_opa_t opa) {
  if (obj && lv_obj_get_style_text_opa(obj, LV_PART_MAIN) != opa) lv_obj_set_style_text_opa(obj, opa, LV_PART_MAIN);
}

inline int32_t text_width(const lv_font_t *font, const char *text) {
  if (!font || !text || !*text) return 0;
  lv_point_t size{};
  lv_text_get_size(&size, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
  return size.x;
}

inline void write_text(lv_obj_t *label, const char *text) {
  if (label && std::string(lv_label_get_text(label)) != text) lv_label_set_text(label, text);
}

// Writes the icon, "24°" and the place, sizes the labels to their text and
// returns the slot's width in pixels (the positions follow in place_labels()).
inline int32_t write(Slot &s) {
  const auto &store = info::store().weather;
  const info::Weather &w = store.data;
  const weather::Look look = weather::look(w.code, w.is_day);
  s.stale = info::weather_stale();
  s.revision = store.revision;
  const lv_opa_t opa = s.stale ? STALE_OPA : static_cast<lv_opa_t>(LV_OPA_COVER);
  // The sun is yellow; everything else keeps the bar's text colour.
  // The icon keeps the bar's text colour (`bar_colour`), or yellow for the sun.
  set_colour(s.icon, look.sun ? lv_color_hex(weather::SUN_YELLOW) : s.bar_colour);
  set_opa(s.icon, opa);
  set_opa(s.temp, opa);
  set_opa(s.place, s.stale ? STALE_OPA * PLACE_OPA / 255 : PLACE_OPA);
  write_text(s.icon, look.icon);
  const std::string temp = weather::degrees(w.temp);
  write_text(s.temp, temp.c_str());
  write_text(s.place, w.location.c_str());
  const int32_t icon_w = text_width(lv_obj_get_style_text_font(s.icon, LV_PART_MAIN), look.icon);
  const int32_t temp_w = text_width(lv_obj_get_style_text_font(s.temp, LV_PART_MAIN), temp.c_str());
  const int32_t place_w = std::min<int32_t>(
      text_width(lv_obj_get_style_text_font(s.place, LV_PART_MAIN), w.location.c_str()), MAX_PLACE_WIDTH);
  lv_obj_set_width(s.icon, icon_w);
  lv_obj_set_width(s.temp, temp_w);
  lv_obj_set_width(s.place, place_w);
  s.icon_w = icon_w;
  s.temp_w = temp_w;
  set_hidden(s.place, place_w == 0);
  return icon_w + ICON_TEXT_GAP + temp_w + (place_w ? PLACE_GAP + place_w : 0);
}

inline void place_labels(Slot &s, int32_t left_x, int32_t label_y, int32_t bar_height) {
  const int32_t icon_h = lv_font_get_line_height(lv_obj_get_style_text_font(s.icon, LV_PART_MAIN));
  lv_obj_set_height(s.icon, icon_h);
  lv_obj_align(s.icon, LV_ALIGN_TOP_LEFT, left_x, std::max<int32_t>(0, (bar_height - icon_h) / 2));
  const int32_t temp_x = left_x + s.icon_w + ICON_TEXT_GAP;
  s.temp_x = temp_x;
  s.label_y = label_y;
  lv_obj_align(s.temp, LV_ALIGN_TOP_LEFT, temp_x, label_y);
  lv_obj_align(s.place, LV_ALIGN_TOP_LEFT, temp_x + s.temp_w + PLACE_GAP, label_y);
}

// Called by clock_bar_apply. `show`: the bar is visible, the setting is on,
// a home page is shown and no title takes the left of the bar. Returns the
// width the slot takes from `left_x` (0 when nothing is shown). The labels
// use the time's font and colour.
inline int32_t apply(bool show, int32_t left_x, int32_t label_y, int32_t bar_height, const lv_font_t *icon_font,
                     lv_obj_t *time_label) {
  Slot &s = slot();
  const bool have = info::store().weather.have;
  if (!show || !have || !icon_font || !time_label) {
    for (lv_obj_t *obj : {s.icon, s.temp, s.place}) set_hidden(obj, true);
    s.shown = false;
    s.width = 0;
    return 0;
  }
  if (!s.icon) s.icon = make_label();
  if (!s.temp) s.temp = make_label();
  if (!s.place) s.place = make_label();
  if (!s.icon || !s.temp || !s.place) return 0;
  const lv_font_t *text_font = lv_obj_get_style_text_font(time_label, LV_PART_MAIN);
  const lv_color_t colour = lv_obj_get_style_text_color(time_label, LV_PART_MAIN);
  // Styles are written only when they differ: a style write invalidates the
  // label even when the value is the same.
  set_font(s.icon, icon_font);
  for (lv_obj_t *obj : {s.temp, s.place}) {
    set_font(obj, text_font);
    set_colour(obj, colour);
  }
  s.bar_colour = colour;
  s.width = write(s);
  place_labels(s, left_x, label_y, bar_height);
  set_hidden(s.icon, false);
  set_hidden(s.temp, false);
  s.shown = true;
  return s.width;
}

inline void hide() {
  Slot &s = slot();
  for (lv_obj_t *obj : {s.icon, s.temp, s.place}) set_hidden(obj, true);
  s.shown = false;
}

// Every main-loop pass (cheap): new data or the 2-hour mark rewrites the
// slot; a change of its width, or data that appears or disappears, lays the
// bar out again (the time moves). Nothing at all while the setting is off.
inline void poll() {
  Slot &s = slot();
  if (!s.enabled || !s.enabled()) return;
  const auto &store = info::store().weather;
  static uint32_t last_check = 0;
  static uint32_t seen_revision = 0;
  const uint32_t now = lv_tick_get();
  if (store.revision == seen_revision && now - last_check < 5000) return;
  last_check = now;
  const bool revision_changed = store.revision != seen_revision;
  seen_revision = store.revision;
  if (!s.shown) {
    // Data that just arrived may make the slot appear.
    if (revision_changed && store.have && s.relayout) s.relayout();
    return;
  }
  if (!store.have) {
    if (s.relayout) s.relayout();
    return;
  }
  const bool stale = info::weather_stale();
  if (store.revision == s.revision && stale == s.stale) return;
  const int32_t before = s.width;
  s.width = write(s);
  if (s.width != before && s.relayout) s.relayout();
  else {
    // Same width: only the texts changed; keep the positions but follow
    // the temperature's width inside the slot.
    lv_obj_align(s.place, LV_ALIGN_TOP_LEFT, s.temp_x + s.temp_w + PLACE_GAP, s.label_y);
  }
}

}  // namespace espdesktop::clock_bar_weather
