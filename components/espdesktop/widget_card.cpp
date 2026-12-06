// The `widget` card type (fork add-on, spec D1): the table of kinds that draw
// their own content, the live instances and the update loop.
//
// Adding a kind with its own drawing: write widget_<kind>.cpp with a KindOps
// (see widget_card_internal.h), declare its accessor there and add it to
// kind_ops() below; set `built` in widget_card_logic.h's kind table.

#include "widget_card_internal.h"

#include <algorithm>
#include <vector>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include "sheets_api.h"

namespace espdesktop::widgets {
namespace {

constexpr const char *const TAG = "widget";
// The loop looks at the widgets at most this often.
constexpr uint32_t LOOP_PERIOD_MS = 250;

std::vector<Instance *> &instances() {
  static std::vector<Instance *> list;
  return list;
}

const lv_font_t *&status_font_binding() {
  static const lv_font_t *font = nullptr;
  return font;
}

const KindOps *kind_ops(Kind kind) {
  switch (kind) {
    case Kind::NOW_PLAYING: return &now_playing_ops();
    case Kind::TIMER: return &timer_ops();
    default: return nullptr;  // shown as the card's icon and label
  }
}

void on_root_deleted(lv_event_t *event) {
  auto *instance = static_cast<Instance *>(lv_event_get_user_data(event));
  if (!instance) return;
  auto &list = instances();
  list.erase(std::remove(list.begin(), list.end(), instance), list.end());
  if (const KindOps *ops = kind_ops(instance->kind)) ops->destroy(*instance);
  delete instance;
}

Instance *instance_for(lv_obj_t *button) {
  for (Instance *instance : instances())
    if (instance->button == button) return instance;
  return nullptr;
}

}  // namespace

const lv_font_t *status_font() { return status_font_binding(); }

void bind_status_font(const lv_font_t *font) { status_font_binding() = font; }

bool draws_own_content(Kind kind) {
  const KindOps *ops = kind_ops(kind);
  return ops != nullptr && ops->own_content;
}

void build(lv_obj_t *button, Kind kind, const std::string &options, lv_obj_t *label) {
  const KindOps *ops = kind_ops(kind);
  if (!button || !ops) return;
  lv_obj_t *root = lv_obj_create(button);
  if (!root) return;
  lv_obj_remove_style_all(root);
  lv_obj_remove_flag(root, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
  // Outside the card's padding and layout: the content uses the whole card.
  lv_obj_add_flag(root, LV_OBJ_FLAG_FLOATING);
  lv_obj_add_flag(root, LV_OBJ_FLAG_EVENT_BUBBLE);
  auto *instance = new Instance();
  instance->button = button;
  instance->root = root;
  instance->label = label;
  instance->kind = kind;
  instance->options = options;
  instances().push_back(instance);
  lv_obj_add_event_cb(root, on_root_deleted, LV_EVENT_DELETE, instance);
  ops->build(*instance);
}

void layout(lv_obj_t *button, const LayoutFonts &fonts, int row_span, int col_span) {
  Instance *instance = instance_for(button);
  if (!instance) return;
  const KindOps *ops = kind_ops(instance->kind);
  if (!ops) return;
  instance->fonts = fonts;
  instance->row_span = row_span > 0 ? row_span : 1;
  instance->col_span = col_span > 0 ? col_span : 1;
  if (ops->own_content) {
    lv_obj_update_layout(button);
    const int32_t pad_left = lv_obj_get_style_pad_left(button, LV_PART_MAIN);
    const int32_t pad_top = lv_obj_get_style_pad_top(button, LV_PART_MAIN);
    instance->width = lv_obj_get_width(button);
    instance->height = lv_obj_get_height(button);
    lv_obj_set_pos(instance->root, -pad_left, -pad_top);
    lv_obj_set_size(instance->root, instance->width, instance->height);
  } else {
    // Only there to tie the instance to the card's life: no size, nothing drawn.
    lv_obj_set_size(instance->root, 0, 0);
  }
  ops->layout(*instance);
  instance->laid_out = true;
  ops->update(*instance, esphome::millis(), true);
}

void loop(bool ui_ready) {
  auto &list = instances();
  if (list.empty() || !ui_ready) return;
  static uint32_t last = 0;
  const uint32_t now = esphome::millis();
  if (now - last < LOOP_PERIOD_MS) return;
  last = now;
  // Under a sheet the screen would be drawn again for nothing: catch up when
  // it closes.
  if (espdesktop::sheets::current_name() != nullptr) return;
  lv_obj_t *screen = lv_screen_active();
  for (Instance *instance : list) {
    const KindOps *ops = kind_ops(instance->kind);
    if (!ops || !instance->laid_out || lv_obj_get_screen(instance->root) != screen) continue;
    // The grid can size the card again after it asked for the layout: follow it.
    if (ops->own_content && (lv_obj_get_width(instance->button) != instance->width ||
                             lv_obj_get_height(instance->button) != instance->height)) {
      ESP_LOGD(TAG, "Card resized to %ldx%ld: laying the widget out again",
               static_cast<long>(lv_obj_get_width(instance->button)), static_cast<long>(lv_obj_get_height(instance->button)));
      layout(instance->button, instance->fonts, instance->row_span, instance->col_span);
      continue;
    }
    if (!lv_obj_is_visible(ops->own_content ? instance->root : instance->button)) continue;
    ops->update(*instance, now, false);
  }
}

}  // namespace espdesktop::widgets
