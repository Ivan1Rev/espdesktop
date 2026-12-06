// The `widget` card type (fork add-on, spec D1): the table of kinds that draw
// their own content, the live instances and the update loop.
//
// Adding a kind with its own drawing: write widget_<kind>.cpp with a KindOps
// (see widget_card_internal.h), declare its accessor there and add it to
// kind_ops() below; set `built` in widget_card_logic.h's kind table.

#include "widget_card_internal.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include <sys/time.h>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include "control_modal_service.h"
#include "display_mode_controller.h"
#include "espdesktop_app_core.h"
#include "sheets_api.h"

#ifdef ESPDESKTOP_DEBUG_REMOTE
#include "debug_remote.h"
#endif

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

const lv_font_t *&small_icon_binding() {
  static const lv_font_t *font = nullptr;
  return font;
}

ClockBindings &clock_binding() {
  static ClockBindings bindings;
  return bindings;
}

bool &seconds_live_flag() {
  static bool live = true;
  return live;
}

// What the display does now: 0 nothing may be drawn (off, the clock
// screensaver), 1 minutes only (dimmed), 2 everything.
int display_allows() {
  const auto *core = espdesktop::active_espdesktop_app_core();
  if (!core) return 2;
  switch (core->display_lifecycle().controller().resolve().target_mode) {
    case espdesktop::DisplayMode::ACTIVE:
      return 2;
    case espdesktop::DisplayMode::DIMMED:
    case espdesktop::DisplayMode::SETUP_DIMMED:
      return 1;
    default:
      return 0;
  }
}

// A stock pop-up (or a sheet) is open: the same service button_grid_modal.h
// reads (that header needs the whole grid).
bool modal_open() {
  auto *core = espdesktop::active_espdesktop_app_core();
  return core && core->modal_state_service<ControlModalStateService<lv_obj_t>>().active().kind != ControlModalKind::NONE;
}

// A finger on the screen (a drag, a long press): leave the frame to it and
// catch up after the release.
bool touch_down() {
  for (lv_indev_t *indev = lv_indev_get_next(nullptr); indev; indev = lv_indev_get_next(indev))
    if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER && lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED)
      return true;
  return false;
}

const KindOps *kind_ops(Kind kind) {
  switch (kind) {
    case Kind::NOW_PLAYING: return &now_playing_ops();
    case Kind::TIMER: return &timer_ops();
    case Kind::CLOCK: return &clock_ops();
    case Kind::CLOCK_ANALOG: return &clock_analog_ops();
    case Kind::DATE: return &date_ops();
    case Kind::WEATHER: return &weather_ops();
    case Kind::PERFORMANCE: return &performance_ops();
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

#ifdef ESPDESKTOP_DEBUG_REMOTE
// Debug builds: "widgets" in GET /api/v1/debug/state. What the screen redraws
// (every invalidated area of the display, not only the widgets') and how long
// the frames that drew something took, so a test can prove that a ticking
// clock redraws only its few pixels. Counters run since boot; "frame_max_us"
// is the longest frame since the previous read.
struct RedrawStats {
  uint32_t areas{0};
  uint64_t pixels{0};
  uint32_t frames{0};
  uint64_t frame_us{0};
  uint32_t frame_max_us{0};
  uint32_t frame_start{0};
  bool pending{false};
  bool counting{false};
};

RedrawStats &redraw_stats() {
  static RedrawStats stats;
  return stats;
}

void on_display_event(lv_event_t *event) {
  RedrawStats &s = redraw_stats();
  switch (lv_event_get_code(event)) {
    case LV_EVENT_INVALIDATE_AREA: {
      const auto *area = static_cast<const lv_area_t *>(lv_event_get_param(event));
      if (!area) break;
      ++s.areas;
      s.pixels += static_cast<uint64_t>(lv_area_get_width(area)) * static_cast<uint64_t>(lv_area_get_height(area));
      s.pending = true;
      break;
    }
    case LV_EVENT_REFR_START:
      s.counting = s.pending;
      s.pending = false;
      s.frame_start = static_cast<uint32_t>(esphome::micros());
      break;
    case LV_EVENT_REFR_READY:
      if (s.counting) {
        const uint32_t took = static_cast<uint32_t>(esphome::micros()) - s.frame_start;
        ++s.frames;
        s.frame_us += took;
        s.frame_max_us = std::max(s.frame_max_us, took);
      }
      s.counting = false;
      break;
    default:
      break;
  }
}

void describe_json(std::string &json) {
  RedrawStats &s = redraw_stats();
  char text[256];
  std::snprintf(text, sizeof(text),
                "{\"count\":%u,\"seconds_live\":%s,\"invalidated_areas\":%u,\"invalidated_px\":%llu,"
                "\"frames\":%u,\"frame_ms_total\":%llu,\"frame_max_us\":%u,\"kinds\":[",
                static_cast<unsigned>(instances().size()), seconds_live_flag() ? "true" : "false", s.areas,
                static_cast<unsigned long long>(s.pixels), s.frames,
                static_cast<unsigned long long>(s.frame_us / 1000), static_cast<unsigned>(s.frame_max_us));
  s.frame_max_us = 0;
  json += text;
  bool first = true;
  for (const Instance *instance : instances()) {
    if (!first) json += ",";
    first = false;
    json += "\"";
    json += kind_table()[static_cast<size_t>(instance->kind)].name;
    json += "\"";
  }
  json += "]}";
}

void register_debug() {
  static bool done = false;
  if (done) return;
  lv_display_t *display = lv_display_get_default();
  if (!display) return;
  done = true;
  lv_display_add_event_cb(display, on_display_event, LV_EVENT_ALL, nullptr);
  debug_remote::register_state_section("widgets", describe_json);
}
#else
void register_debug() {}
#endif

}  // namespace

const lv_font_t *status_font() { return status_font_binding(); }

void bind_status_font(const lv_font_t *font) { status_font_binding() = font; }

void bind_clock(const ClockBindings &bindings) { clock_binding() = bindings; }

void bind_small_icon_font(const lv_font_t *font) { small_icon_binding() = font; }

const lv_font_t *small_icon_font() { return small_icon_binding(); }

const ClockBindings &clock_bindings() { return clock_binding(); }

bool panel_uses_12h() { return clock_binding().use_12h != nullptr && clock_binding().use_12h(); }

bool local_now(struct tm &out) {
  const time_t now = time(nullptr);
  if (!localtime_r(&now, &out)) return false;
  return out.tm_year + 1900 >= 2024;  // before NTP the clock starts in 1970
}

bool seconds_live() { return seconds_live_flag(); }

uint32_t card_background(const Instance &instance) {
  return instance.button ? lv_color_to_u32(lv_obj_get_style_bg_color(instance.button, LV_PART_MAIN)) & 0xFFFFFF
                         : 0x2C2C2E;
}

uint32_t card_text(const Instance &instance) {
  return instance.button ? lv_color_to_u32(lv_obj_get_style_text_color(instance.button, LV_PART_MAIN)) & 0xFFFFFF
                         : 0xFFFFFF;
}

lv_obj_t *make_plain(lv_obj_t *parent) {
  lv_obj_t *obj = lv_obj_create(parent);
  if (!obj) return nullptr;
  lv_obj_remove_style_all(obj);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(obj, LV_OBJ_FLAG_EVENT_BUBBLE);
  return obj;
}

lv_obj_t *make_label(lv_obj_t *parent) {
  lv_obj_t *label = lv_label_create(parent);
  if (!label) return nullptr;
  lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(label, LV_OBJ_FLAG_EVENT_BUBBLE);
  lv_obj_add_flag(label, LV_OBJ_FLAG_USER_2);
  lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_CLIP);
  lv_label_set_text(label, "");
  return label;
}

void set_label_colour(lv_obj_t *label, uint32_t colour) {
  if (label) lv_obj_set_style_text_color(label, lv_color_hex(colour), LV_PART_MAIN);
}

bool write_label(lv_obj_t *label, const char *text) {
  if (!label || !text) return false;
  const char *current = lv_label_get_text(label);
  if (current && std::strcmp(current, text) == 0) return false;
  lv_label_set_text(label, text);
  return true;
}

void set_obj_hidden(lv_obj_t *obj, bool hidden) {
  if (obj && lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) != hidden) {
    if (hidden) lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
  }
}

int32_t text_px(const lv_font_t *font, const char *text) {
  if (!font || !text || !*text) return 0;
  lv_point_t size{};
  lv_text_get_size(&size, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
  return size.x;
}

int32_t glyph_top(const lv_font_t *font, uint32_t letter) {
  if (!font) return 0;
  lv_font_glyph_dsc_t dsc{};
  if (!lv_font_get_glyph_dsc(font, &dsc, letter, 0)) return lv_font_get_line_height(font) - font->base_line;
  return dsc.ofs_y + dsc.box_h;
}

int32_t font_baseline(const lv_font_t *font) { return font ? lv_font_get_line_height(font) - font->base_line : 0; }

int32_t font_descent(const lv_font_t *font) { return font ? font->base_line : 0; }

void place_on_baseline(lv_obj_t *label, const lv_font_t *font, int32_t x, int32_t baseline_y, int32_t width) {
  if (!label || !font) return;
  lv_obj_set_style_text_font(label, font, LV_PART_MAIN);
  lv_obj_set_size(label, width, lv_font_get_line_height(font));
  lv_obj_set_pos(label, x, baseline_y - font_baseline(font));
}

bool draws_own_content(Kind kind) {
  const KindOps *ops = kind_ops(kind);
  return ops != nullptr && ops->own_content;
}

void build(lv_obj_t *button, Kind kind, const std::string &options, lv_obj_t *label) {
  const KindOps *ops = kind_ops(kind);
  if (!button || !ops) return;
  register_debug();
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
  static time_t last_second = 0;
  const uint32_t now = esphome::millis();
  // Also on the pass the wall-clock second changes, so a seconds clock steps
  // with the clock bar instead of up to a period later.
  const time_t second = time(nullptr);
  if (now - last < LOOP_PERIOD_MS && second == last_second) return;
  last = now;
  last_second = second;
  // Under a sheet or a stock pop-up the screen would be drawn again for
  // nothing: catch up when it closes. The same with the display off or the
  // clock screensaver up, and while a finger is on the screen.
  if (espdesktop::sheets::current_name() != nullptr) return;
  if (modal_open()) return;
  const int allows = display_allows();
  if (allows == 0 || touch_down()) return;
  seconds_live_flag() = allows == 2;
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
