// "Centre card content" (screen_card_content_centered): the shared alignment
// policy and its LVGL binding, run against a small stand-in for LVGL.
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

constexpr int LV_PART_MAIN = 0, LV_OBJ_FLAG_HIDDEN = 1;
constexpr int LV_EVENT_DELETE = 1, LV_EVENT_SIZE_CHANGED = 2, LV_EVENT_CHILD_CHANGED = 3;
constexpr int LV_STYLE_TEXT_ALIGN = 7, LV_TEXT_ALIGN_AUTO = 0, LV_TEXT_ALIGN_CENTER = 2;
struct lv_area_t { int x1 = 0, y1 = 0, x2 = 0, y2 = 0; };
struct lv_obj_t;
struct lv_event_t { lv_obj_t *target; int code; void *data; void *param; };
using Callback = void (*)(lv_event_t *);
struct Event { Callback cb; int filter; void *data; };
struct lv_obj_t {
  lv_obj_t *parent = nullptr;
  // Position inside the parent's content box and size, before translation.
  int x = 0, y = 0, width = 0, height = 0;
  int scale_x = 256, scale_y = 256;
  int translate_x = 0, translate_y = 0;
  int text_align = LV_TEXT_ALIGN_AUTO;
  int style_writes = 0;
  bool hidden = false;
  std::vector<Event> events;
};
void emit(lv_obj_t &o, int code, void *param = nullptr) {
  const auto events = o.events;
  for (const auto &e : events) {
    if (e.filter != code) continue;
    lv_event_t event{&o, code, e.data, param};
    e.cb(&event);
  }
  if (code == LV_EVENT_DELETE) o.events.clear();
}
int lv_obj_get_content_width(lv_obj_t *o) { return o->width; }
int lv_obj_get_content_height(lv_obj_t *o) { return o->height; }
int lv_obj_get_width(lv_obj_t *o) { return o->width; }
int lv_obj_get_height(lv_obj_t *o) { return o->height; }
bool lv_obj_has_flag(lv_obj_t *o, int) { return o->hidden; }
// Cards sit at an arbitrary place on screen; children are reported in screen
// coordinates including their translation, as LVGL does.
constexpr int CARD_X = 173, CARD_Y = 61;
void lv_obj_get_content_coords(lv_obj_t *o, lv_area_t *out) {
  *out = {CARD_X, CARD_Y, CARD_X + o->width - 1, CARD_Y + o->height - 1};
}
void lv_obj_get_coords(lv_obj_t *o, lv_area_t *out) {
  const int x = CARD_X + o->x + o->translate_x, y = CARD_Y + o->y + o->translate_y;
  *out = {x, y, x + o->width - 1, y + o->height - 1};
}
int lv_obj_get_style_transform_scale_x(lv_obj_t *o, int) { return o->scale_x; }
int lv_obj_get_style_transform_scale_y(lv_obj_t *o, int) { return o->scale_y; }
int lv_obj_get_style_translate_x(lv_obj_t *o, int) { return o->translate_x; }
int lv_obj_get_style_translate_y(lv_obj_t *o, int) { return o->translate_y; }
// A moved child notifies its parent at once: the worst case for re-entry.
void lv_obj_set_style_translate_x(lv_obj_t *o, int v, int) {
  o->translate_x = v; ++o->style_writes;
  if (o->parent) emit(*o->parent, LV_EVENT_CHILD_CHANGED, o);
}
void lv_obj_set_style_translate_y(lv_obj_t *o, int v, int) {
  o->translate_y = v; ++o->style_writes;
  if (o->parent) emit(*o->parent, LV_EVENT_CHILD_CHANGED, o);
}
int lv_obj_get_style_text_align(lv_obj_t *o, int) { return o->text_align; }
void lv_obj_set_style_text_align(lv_obj_t *o, int v, int) { o->text_align = v; ++o->style_writes; }
bool lv_obj_remove_local_style_prop(lv_obj_t *o, int, int) {
  if (o->text_align == LV_TEXT_ALIGN_AUTO) return false;
  o->text_align = LV_TEXT_ALIGN_AUTO; ++o->style_writes;
  return true;
}
void *lv_event_get_user_data(lv_event_t *e) { return e->data; }
lv_obj_t *lv_event_get_target(lv_event_t *e) { return e->target; }
lv_obj_t *lv_event_get_current_target(lv_event_t *e) { return e->target; }
int lv_event_get_code(lv_event_t *e) { return e->code; }
void *lv_event_get_param(lv_event_t *e) { return e->param; }
uint32_t lv_obj_get_event_count(lv_obj_t *o) { return static_cast<uint32_t>(o->events.size()); }
Event *lv_obj_get_event_dsc(lv_obj_t *o, uint32_t i) { return &o->events[i]; }
Callback lv_event_dsc_get_cb(Event *e) { return e->cb; }
void *lv_event_dsc_get_user_data(Event *e) { return e->data; }
Event *lv_obj_add_event_cb(lv_obj_t *o, Callback cb, int filter, void *data) {
  o->events.push_back({cb, filter, data});
  return &o->events.back();
}
void lv_obj_remove_event_cb_with_user_data(lv_obj_t *o, Callback cb, void *data) {
  auto &v = o->events;
  v.erase(std::remove_if(v.begin(), v.end(), [&](const Event &e) {
    return e.cb == cb && e.data == data;
  }), v.end());
}

#include "card_content_layout.h"

namespace {

struct Card {
  lv_obj_t card, label, icon, value, other;
  Card() {
    card.width = card.height = 122;             // 1x1 card content box
    label.parent = icon.parent = value.parent = other.parent = &card;
    label.width = 122; label.height = 24; label.y = 98;  // one bottom line
    icon.width = icon.height = 48;
    value.width = 60; value.height = 40; value.hidden = true;
  }
  int writes() const { return card.style_writes + icon.style_writes + value.style_writes; }
  void apply() { espdesktop::card_content::apply(&card, &label, &icon, &value); }
};

void test_policy() {
  using namespace espdesktop::card_content;
  assert(centered_offset(122, 48) == 37);
  assert(centered_offset(48, 48) == 0);
  assert(centered_offset(40, 48) == 0);    // Too big: keep the stock origin.
  assert(centered_offset(-5, 0) == 0);
  assert(scaled_size(48, 256) == 48);
  assert(scaled_size(48, 384) == 72);
  assert(scaled_size(48, 0) == 48);        // Unset scale means 1:1.
  assert(scaled_size(-3, 256) == 0);
  const Offset offset = content_offset(254, 98, 48, 48);
  assert(offset.x == 103 && offset.y == 25);
}

void test_default_is_stock() {
  assert(!card_content_centered());
  assert(!espdesktop::card_content::used());
  Card c;
  c.apply();
  emit(c.card, LV_EVENT_SIZE_CHANGED);
  // Nothing registered, nothing written: the stock layout is untouched.
  assert(c.card.events.empty() && c.writes() == 0);
  assert(c.icon.translate_x == 0 && c.icon.translate_y == 0);
  assert(c.card.text_align == LV_TEXT_ALIGN_AUTO);
}

void test_centred() {
  set_card_content_centered(true);
  assert(card_content_centered() && espdesktop::card_content::used());
  Card c;
  c.apply();
  assert(c.card.text_align == LV_TEXT_ALIGN_CENTER);          // label text
  assert(c.icon.translate_x == 37 && c.icon.translate_y == 25);   // (122-48)/2, (98-48)/2
  assert(c.value.translate_x == 31 && c.value.translate_y == 29); // (122-60)/2, (98-40)/2
  assert(c.card.events.size() == 3);

  // Reconfigure and repeated layout passes: same values, no further writes,
  // one binding per card.
  const int writes = c.writes();
  for (int pass = 0; pass < 3; ++pass) {
    c.apply();
    emit(c.card, LV_EVENT_SIZE_CHANGED);
    emit(c.card, LV_EVENT_CHILD_CHANGED, &c.icon);
    emit(c.card, LV_EVENT_CHILD_CHANGED, &c.label);
  }
  assert(c.writes() == writes && c.card.events.size() == 3);
  assert(c.icon.translate_x == 37 && c.icon.translate_y == 25);

  // The label wraps to two lines: the icon re-centres in the smaller space.
  c.label.height = 48; c.label.y = 74;
  emit(c.card, LV_EVENT_CHILD_CHANGED, &c.label);
  assert(c.icon.translate_x == 37 && c.icon.translate_y == 13);
  // A subtitle pushes a one-line label up by its own height plus 2px.
  c.label.height = 24; c.label.y = 98 - 22;
  emit(c.card, LV_EVENT_CHILD_CHANGED, &c.label);
  assert(c.icon.translate_y == 14);
  c.label.y = 98;
  emit(c.card, LV_EVENT_CHILD_CHANGED, &c.label);
  assert(c.icon.translate_y == 25);

  // Wide (2x1) card: only the horizontal offset grows.
  c.card.width = 254; c.label.width = 254;
  emit(c.card, LV_EVENT_SIZE_CHANGED);
  assert(c.icon.translate_x == 103 && c.icon.translate_y == 25);
  assert(c.value.translate_x == 97);
  // 2x2 card.
  c.card.height = 254; c.label.y = 230;
  emit(c.card, LV_EVENT_SIZE_CHANGED);
  assert(c.icon.translate_x == 103 && c.icon.translate_y == 91);

  // Other children (a slider fill, an app-icon image) do not trigger work.
  c.card.width = c.card.height = 122; c.label.width = 122; c.label.y = 98;
  emit(c.card, LV_EVENT_CHILD_CHANGED, &c.other);
  emit(c.card, LV_EVENT_CHILD_CHANGED, nullptr);
  assert(c.icon.translate_x == 103);
  emit(c.card, LV_EVENT_SIZE_CHANGED);
  assert(c.icon.translate_x == 37 && c.icon.translate_y == 25);

  // No label: centre in the whole card.
  c.label.hidden = true;
  c.apply();
  assert(c.icon.translate_x == 37 && c.icon.translate_y == 37);
  c.label.hidden = false;
  c.apply();

  // A zoomed icon grows from its top-left corner: centre what is drawn.
  c.icon.scale_x = c.icon.scale_y = 384;
  emit(c.card, LV_EVENT_CHILD_CHANGED, &c.icon);
  assert(c.icon.translate_x == 25 && c.icon.translate_y == 13);   // 72px drawn
  // Content larger than the free space stays at the stock origin.
  c.icon.scale_x = c.icon.scale_y = 768;
  emit(c.card, LV_EVENT_CHILD_CHANGED, &c.icon);
  assert(c.icon.translate_x == 0 && c.icon.translate_y == 0);
  c.icon.scale_x = c.icon.scale_y = 256;
  emit(c.card, LV_EVENT_CHILD_CHANGED, &c.icon);
  assert(c.icon.translate_x == 37 && c.icon.translate_y == 25);

  // A widget that another helper positions is left alone.
  Card back;
  espdesktop::card_content::apply(&back.card, &back.label, nullptr, &back.value);
  assert(back.icon.style_writes == 0 && back.value.translate_x == 31);
  emit(back.card, LV_EVENT_DELETE);

  // Switched OFF: events keep the card as it is until it is reconfigured,
  // then the stock layout is restored and the binding is gone.
  set_card_content_centered(false);
  assert(!card_content_centered() && espdesktop::card_content::used());
  c.card.width = 254;
  emit(c.card, LV_EVENT_SIZE_CHANGED);
  assert(c.icon.translate_x == 37 && c.card.text_align == LV_TEXT_ALIGN_CENTER);
  c.apply();
  assert(c.icon.translate_x == 0 && c.icon.translate_y == 0);
  assert(c.value.translate_x == 0 && c.value.translate_y == 0);
  assert(c.card.text_align == LV_TEXT_ALIGN_AUTO);
  assert(c.card.events.empty());
  const int after_reset = c.writes();
  c.apply();
  emit(c.card, LV_EVENT_SIZE_CHANGED);
  assert(c.writes() == after_reset);

  // ON again, then the card is deleted while centred.
  set_card_content_centered(true);
  c.apply();
  assert(c.icon.translate_x == 103 && c.card.events.size() == 3);
  emit(c.card, LV_EVENT_DELETE);
  assert(c.card.events.empty());
  set_card_content_centered(false);
}

}  // namespace

int main() {
  test_policy();
  test_default_is_stock();
  test_centred();
}
