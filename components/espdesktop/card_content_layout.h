#pragma once

#include <algorithm>
#include <new>
#include "card_content_align.h"

// LVGL side of the "centre card content" setting (see card_content_align.h).
//
// The stock code keeps placing the icon and the number/unit value at the
// top-left and the full-width label at the bottom. Centring is layered on
// top of that: the card gets a centred text alignment (inherited by its
// label and subtitle) and the icon/value are translated by half of the free
// space. The offsets are always derived from the widgets' sizes, never from
// their current position, so repeated passes settle on the same values.
//
// Work happens only when a card is (re)configured and when the card or one of
// its three tracked children changes size or position. Nothing runs per frame.

namespace espdesktop::card_content {

struct Binding {
  lv_obj_t *card;
  lv_obj_t *label;
  lv_obj_t *icon;
  lv_obj_t *value;
  bool updating = false;
};

// Writing an unchanged style would still invalidate the card and re-run its
// layout, so only write real changes.
inline void set_translate(lv_obj_t *obj, int x, int y) {
  if (!obj) return;
  if (lv_obj_get_style_translate_x(obj, LV_PART_MAIN) != x)
    lv_obj_set_style_translate_x(obj, x, LV_PART_MAIN);
  if (lv_obj_get_style_translate_y(obj, LV_PART_MAIN) != y)
    lv_obj_set_style_translate_y(obj, y, LV_PART_MAIN);
}

// Height of the card's content box above the visible label. A subtitle that
// pushes the label up is covered too, because the label's own top is used.
inline int free_height(lv_obj_t *card, lv_obj_t *label) {
  const int height = lv_obj_get_content_height(card);
  if (!label || lv_obj_has_flag(label, LV_OBJ_FLAG_HIDDEN)) return height;
  lv_area_t content{}, text{};
  lv_obj_get_content_coords(card, &content);
  lv_obj_get_coords(label, &text);
  return std::max(0, std::min(height, static_cast<int>(text.y1) - static_cast<int>(content.y1)));
}

inline void place(Binding &b) {
  if (!b.card || b.updating) return;
  b.updating = true;
  const int width = lv_obj_get_content_width(b.card);
  const int height = free_height(b.card, b.label);
  for (lv_obj_t *item : {b.icon, b.value}) {
    if (!item) continue;
    const Offset offset = content_offset(
        width, height,
        scaled_size(lv_obj_get_width(item), lv_obj_get_style_transform_scale_x(item, LV_PART_MAIN)),
        scaled_size(lv_obj_get_height(item), lv_obj_get_style_transform_scale_y(item, LV_PART_MAIN)));
    set_translate(item, offset.x, offset.y);
  }
  b.updating = false;
}

inline void on_event(lv_event_t *event) {
  auto *b = static_cast<Binding *>(lv_event_get_user_data(event));
  if (lv_event_get_target(event) != lv_event_get_current_target(event)) return;
  const auto code = lv_event_get_code(event);
  if (code == LV_EVENT_DELETE) {
    delete b;  // LVGL drops the card's callbacks right after this event.
    return;
  }
  // Switched OFF: leave the card alone until the grid rebuild restores it.
  if (!centered()) return;
  if (code == LV_EVENT_CHILD_CHANGED) {
    auto *child = static_cast<lv_obj_t *>(lv_event_get_param(event));
    if (!child || (child != b->label && child != b->icon && child != b->value)) return;
  } else if (code != LV_EVENT_SIZE_CHANGED) {
    return;
  }
  place(*b);
}

inline Binding *find(lv_obj_t *card) {
  for (uint32_t i = 0; i < lv_obj_get_event_count(card); ++i) {
    auto *event = lv_obj_get_event_dsc(card, i);
    if (lv_event_dsc_get_cb(event) == on_event)
      return static_cast<Binding *>(lv_event_dsc_get_user_data(event));
  }
  return nullptr;
}

// Call after a card has been configured. `icon` and `value` are the widgets
// the stock layout pins to the top-left; pass nullptr for one that another
// helper positions (the zoomed app back icon, see card_icon_layout.h).
inline void apply(lv_obj_t *card, lv_obj_t *label, lv_obj_t *icon, lv_obj_t *value) {
  if (!card) return;
  Binding *b = find(card);
  if (!centered()) {
    // Stock look. A card that was never centred is not touched at all.
    if (!b) return;
    lv_obj_remove_event_cb_with_user_data(card, on_event, b);
    set_translate(b->icon, 0, 0);
    set_translate(b->value, 0, 0);
    lv_obj_remove_local_style_prop(card, LV_STYLE_TEXT_ALIGN, LV_PART_MAIN);
    delete b;
    return;
  }
  if (!b) {
    b = new (std::nothrow) Binding{card, label, icon, value};
    if (!b) return;
    if (!lv_obj_add_event_cb(card, on_event, LV_EVENT_DELETE, b)) {
      delete b;
      return;
    }
    lv_obj_add_event_cb(card, on_event, LV_EVENT_SIZE_CHANGED, b);
    lv_obj_add_event_cb(card, on_event, LV_EVENT_CHILD_CHANGED, b);
  }
  b->label = label;
  b->icon = icon;
  b->value = value;
  // Text alignment is inherited, so the label and any subtitle follow.
  if (lv_obj_get_style_text_align(card, LV_PART_MAIN) != LV_TEXT_ALIGN_CENTER)
    lv_obj_set_style_text_align(card, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  place(*b);
}

}  // namespace espdesktop::card_content
