// The settings sheet and its "Top bar" child (phase P8, mock-up 11): see
// settings_sheet.h.
//
// Cool navy gradient. Two dark glass cards, each a header in small capitals
// with the value at the right, a pill slider with an icon at its left end and
// a toggle row; then a dark glass list ("Top bar", "Layouts").
//
// Nothing animates. The tick (twice a second while the sheet is open) writes
// only what changed: the followed brightness / warmth move the sliders while
// "Match" / "Follow" are on.

#include "settings_sheet.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

#include "sheet.h"
#include "sheet_ui.h"

#include "esphome/components/espdesktop/display_follow.h"
#include "esphome/components/espdesktop/layouts_api.h"
#include "esphome/components/espdesktop/settings_backlight.h"
#include "esphome/components/espdesktop/widget_card_internal.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace espdesktop::sheets {
namespace {

using Setting = espdesktop::panel_settings::ScalarSetting;

constexpr const char *const TAG = "settings";
constexpr uint32_t TICK_MS = 500;
// Sliders show the value at most five times a second while dragged.
constexpr uint32_t PREVIEW_GAP_MS = 200;

// Glyphs of fonts().icon_small (common/device/sheets.yaml).
constexpr const char *ICON_SUN = "\U000F05A8";          // white-balance-sunny
constexpr const char *ICON_MOON = "\U000F0F65";         // moon-waning-crescent
constexpr const char *ICON_TOP_BAR = "\U000F1513";      // dock-top
constexpr const char *ICON_LAYOUTS = "\U000F0479";      // sd
constexpr const char *ICON_CHEVRON_RIGHT = "\U000F0142";

// Mock-up 11 at 480 px.
constexpr int32_t CARD_X = CONTENT_X;
constexpr int32_t CARD_WIDTH = CONTENT_WIDTH;
constexpr int32_t CARD_HEIGHT = 124;
constexpr int32_t CARD_Y[2] = {64, 197};
constexpr int32_t CARD_RADIUS = 24;
constexpr int32_t INNER_X = 17;                       // left edge of the content inside a card
constexpr int32_t INNER_WIDTH = CARD_WIDTH - 2 * INNER_X;
constexpr int32_t HEADER_CENTRE_Y = 23;
constexpr int32_t SLIDER_Y = 39;
constexpr int32_t SLIDER_HEIGHT = 30;
constexpr int32_t TOGGLE_ROW_CENTRE_Y = 96;
constexpr int32_t LIST_Y = 330;
constexpr int32_t LIST_ROW_HEIGHT = 46;
constexpr int32_t TOGGLE_WIDTH = 50;
constexpr int32_t TOGGLE_HEIGHT = 30;
constexpr int32_t KNOB = 24;
constexpr uint32_t COLOR_TOGGLE_ON = 0x34C759;
constexpr uint32_t COLOR_WARM = 0xFFC46B;
constexpr uint32_t COLOR_ICON_ON_FILL = 0x333333;

// ---------------------------------------------------------------------------
// Styles (created once, shared by every build)
// ---------------------------------------------------------------------------

struct Styles {
  bool ready{false};
  lv_style_t track;
  lv_style_t fill_white;
  lv_style_t fill_warm;
  lv_style_t no_knob;
  lv_style_t toggle_off;
  lv_style_t toggle_on;
  lv_style_t knob;
  lv_style_t divider;
  lv_style_t row_pressed;
};

constexpr lv_opa_t opa(int percent) { return static_cast<lv_opa_t>((percent * 255 + 50) / 100); }

Styles &styles() {
  static Styles s;
  if (s.ready) return s;
  s.ready = true;
  // .sl: 30 px pill, white 16 %; the filled part solid white (brightness) or
  // white to amber (warm light).
  lv_style_init(&s.track);
  lv_style_set_bg_color(&s.track, lv_color_hex(0xFFFFFF));
  lv_style_set_bg_opa(&s.track, opa(16));
  lv_style_set_radius(&s.track, SLIDER_HEIGHT / 2);
  lv_style_init(&s.fill_white);
  lv_style_set_bg_color(&s.fill_white, lv_color_hex(0xFFFFFF));
  lv_style_set_bg_opa(&s.fill_white, LV_OPA_COVER);
  lv_style_set_radius(&s.fill_white, SLIDER_HEIGHT / 2);
  lv_style_init(&s.fill_warm);
  lv_style_set_bg_color(&s.fill_warm, lv_color_hex(0xFFFFFF));
  lv_style_set_bg_grad_color(&s.fill_warm, lv_color_hex(COLOR_WARM));
  lv_style_set_bg_grad_dir(&s.fill_warm, LV_GRAD_DIR_HOR);
  lv_style_set_bg_opa(&s.fill_warm, LV_OPA_COVER);
  lv_style_set_radius(&s.fill_warm, SLIDER_HEIGHT / 2);
  lv_style_init(&s.no_knob);
  lv_style_set_bg_opa(&s.no_knob, LV_OPA_TRANSP);
  lv_style_set_pad_all(&s.no_knob, 0);
  // .tog: 50 x 30, white 20 % off, green on; a 24 px white knob.
  lv_style_init(&s.toggle_off);
  lv_style_set_bg_color(&s.toggle_off, lv_color_hex(0xFFFFFF));
  lv_style_set_bg_opa(&s.toggle_off, opa(20));
  lv_style_set_radius(&s.toggle_off, TOGGLE_HEIGHT / 2);
  lv_style_init(&s.toggle_on);
  lv_style_set_bg_color(&s.toggle_on, lv_color_hex(COLOR_TOGGLE_ON));
  lv_style_set_bg_opa(&s.toggle_on, LV_OPA_COVER);
  lv_style_init(&s.knob);
  lv_style_set_bg_color(&s.knob, lv_color_hex(0xFFFFFF));
  lv_style_set_bg_opa(&s.knob, LV_OPA_COVER);
  lv_style_set_radius(&s.knob, LV_RADIUS_CIRCLE);
  lv_style_init(&s.divider);
  lv_style_set_bg_color(&s.divider, lv_color_hex(0xFFFFFF));
  lv_style_set_bg_opa(&s.divider, opa(14));
  lv_style_init(&s.row_pressed);
  lv_style_set_bg_color(&s.row_pressed, lv_color_hex(0xFFFFFF));
  lv_style_set_bg_opa(&s.row_pressed, opa(8));
  return s;
}

// ---------------------------------------------------------------------------
// Shared pieces
// ---------------------------------------------------------------------------

SettingsBindings &bindings() {
  static SettingsBindings b;
  return b;
}

bool setting_on(Setting setting) { return bindings().switch_on && bindings().switch_on(setting); }

void save_switch(Setting setting, bool on) {
  if (bindings().save_scalar) bindings().save_scalar(setting, on ? "1" : "0");
}

// A toggle row: the text at the left, the switch at the right; the whole row
// is the touch target.
struct Toggle {
  lv_obj_t *row{nullptr};
  lv_obj_t *text{nullptr};
  lv_obj_t *track{nullptr};
  lv_obj_t *knob{nullptr};
  bool on{false};
  bool drawn{false};
};

void show_toggle(Toggle &t, bool on) {
  if (!t.track || (t.drawn && t.on == on)) return;
  t.on = on;
  t.drawn = true;
  set_checked(t.track, on);
  place(t.knob, on ? TOGGLE_WIDTH - KNOB - 3 : 3, (TOGGLE_HEIGHT - KNOB) / 2);
}

void build_toggle(lv_obj_t *parent, Toggle &t, int32_t x, int32_t centre_y, int32_t width, const char *text,
                  TapHandler tap, void *user_data) {
  Styles &s = styles();
  const int32_t height = 44;
  t = Toggle{};
  t.row = box(parent);
  if (!t.row) return;
  place(t.row, x, centre_y - height / 2, width, height);
  lv_obj_set_style_radius(t.row, 12, LV_PART_MAIN);
  lv_obj_add_style(t.row, &s.row_pressed, static_cast<lv_style_selector_t>(LV_PART_MAIN) |
                                              static_cast<lv_style_selector_t>(LV_STATE_PRESSED));
  bind_tap(t.row, tap, user_data);
  t.text = label(t.row, fonts().small, text);
  single_line(t.text, width - TOGGLE_WIDTH - 12, LV_TEXT_ALIGN_LEFT);
  place(t.text, 0, (height - line_height(fonts().small)) / 2);
  t.track = box(t.row);
  if (!t.track) return;
  lv_obj_add_style(t.track, &s.toggle_off, LV_PART_MAIN);
  lv_obj_add_style(t.track, &s.toggle_on, static_cast<lv_style_selector_t>(LV_PART_MAIN) |
                                              static_cast<lv_style_selector_t>(LV_STATE_CHECKED));
  place(t.track, width - TOGGLE_WIDTH, (height - TOGGLE_HEIGHT) / 2, TOGGLE_WIDTH, TOGGLE_HEIGHT);
  t.knob = box(t.track);
  if (t.knob) {
    lv_obj_add_style(t.knob, &s.knob, LV_PART_MAIN);
    lv_obj_set_size(t.knob, KNOB, KNOB);
  }
}

// A pill slider with an icon at its left end. The icon is dark on the white
// fill and white on the bare track.
struct PillSlider {
  lv_obj_t *slider{nullptr};
  lv_obj_t *icon{nullptr};
  lv_obj_t *value{nullptr};  // "72%" at the right of the card's header
  bool dragging{false};
  uint32_t last_preview_ms{0};
  int32_t shown{-1};
  bool icon_dark{false};
  bool icon_drawn{false};
};

int32_t slider_value_at(lv_obj_t *slider, int32_t x) {
  lv_area_t area{};
  lv_obj_get_coords(slider, &area);
  const int32_t width = std::max<int32_t>(1, lv_area_get_width(&area));
  const int32_t offset = std::max<int32_t>(0, std::min<int32_t>(x - area.x1, width));
  return (offset * 100 + width / 2) / width;
}

void show_slider(PillSlider &p, int32_t value) {
  if (!p.slider) return;
  if (p.shown != value) {
    p.shown = value;
    if (lv_slider_get_value(p.slider) != value) lv_slider_set_value(p.slider, value, LV_ANIM_OFF);
    char text[8];
    std::snprintf(text, sizeof(text), "%d%%", static_cast<int>(value));
    set_text(p.value, text);
  }
  // The icon sits at x 9..33 of the slider: dark once the fill covers it.
  const bool dark = value * (INNER_WIDTH) / 100 >= 36;
  if (p.icon && (!p.icon_drawn || dark != p.icon_dark)) {
    p.icon_drawn = true;
    p.icon_dark = dark;
    lv_obj_set_style_text_color(p.icon, lv_color_hex(dark ? COLOR_ICON_ON_FILL : COLOR_TEXT), LV_PART_MAIN);
  }
}

void build_slider(lv_obj_t *card, PillSlider &p, const lv_style_t *fill, const char *icon, lv_event_cb_t on_event) {
  Styles &s = styles();
  p = PillSlider{};
  p.slider = lv_slider_create(card);
  if (!p.slider) return;
  lv_obj_remove_style_all(p.slider);
  lv_obj_add_style(p.slider, &s.track, LV_PART_MAIN);
  lv_obj_add_style(p.slider, fill, LV_PART_INDICATOR);
  lv_obj_add_style(p.slider, &s.no_knob, LV_PART_KNOB);
  lv_slider_set_range(p.slider, 0, 100);
  lv_obj_set_pos(p.slider, INNER_X, SLIDER_Y);
  lv_obj_set_size(p.slider, INNER_WIDTH, SLIDER_HEIGHT);
  lv_obj_set_ext_click_area(p.slider, 8);
  lv_obj_set_scroll_on_focus(p.slider, false);
  for (const lv_event_code_t code :
       {LV_EVENT_PRESSED, LV_EVENT_VALUE_CHANGED, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST})
    lv_obj_add_event_cb(p.slider, on_event, code, nullptr);
  // Above the slider, never in the way of a press (labels are not clickable).
  p.icon = label(card, fonts().icon_small, icon);
  if (p.icon) place(p.icon, INNER_X + 9, SLIDER_Y + (SLIDER_HEIGHT - line_height(fonts().icon_small)) / 2);
}

lv_obj_t *header(lv_obj_t *card, const char *text, lv_obj_t **value) {
  const lv_font_t *caps = widgets::status_font() ? widgets::status_font() : fonts().small;
  lv_obj_t *title = label(card, caps, text, TextTone::SECONDARY);
  if (title) {
    lv_obj_set_style_text_letter_space(title, 1, LV_PART_MAIN);
    place(title, INNER_X, HEADER_CENTRE_Y - line_height(caps) / 2);
  }
  *value = label(card, fonts().small, "", TextTone::SECONDARY);
  if (*value) {
    single_line(*value, 80, LV_TEXT_ALIGN_RIGHT);
    place(*value, INNER_X + INNER_WIDTH - 80, HEADER_CENTRE_Y - line_height(fonts().small) / 2);
  }
  return title;
}

lv_obj_t *settings_card(lv_obj_t *root, int32_t y, int32_t height) {
  lv_obj_t *card = glass_panel(root, CARD_X, y, CARD_WIDTH, height, true);
  if (card) lv_obj_set_style_radius(card, CARD_RADIUS, LV_PART_MAIN);
  return card;
}

// ---------------------------------------------------------------------------
// "settings"
// ---------------------------------------------------------------------------

struct Ui {
  PillSlider brightness{};
  Toggle match{};
  lv_obj_t *warm_card{nullptr};
  PillSlider warmth{};
  Toggle follow{};
  lv_obj_t *list{nullptr};
  lv_obj_t *top_bar_row{nullptr};
  lv_obj_t *top_bar_summary{nullptr};
  lv_obj_t *divider{nullptr};
  lv_obj_t *layouts_row{nullptr};
  lv_obj_t *layouts_value{nullptr};  // the active layout's name (phase P9)
  uint32_t layouts_revision{0};
};

struct SettingsSheet {
  SheetId id{NO_SHEET};
  Ui ui{};
};

SettingsSheet &sheet() {
  static SettingsSheet instance;
  return instance;
}

// The brightness the panel uses in normal use now: the followed one, or the
// stock manual / day-night level.
int32_t current_brightness() {
  if (display_follow::brightness_following()) return static_cast<int32_t>(display_follow::followed_brightness());
  const auto &service = settings_backlight_service();
  if (!service.read) return 100;
  const SettingsBacklightState state = service.read();
  return static_cast<int32_t>(std::lround(std::max(1.0f, std::min(100.0f, state.percent))));
}

void render(SettingsSheet &s) {
  Ui &ui = s.ui;
  const bool match = display_follow::follow_brightness();
  const bool follow = display_follow::follow_warmth();
  show_toggle(ui.match, match);
  show_toggle(ui.follow, follow);
  if (!ui.brightness.dragging) show_slider(ui.brightness, current_brightness());
  if (!ui.warmth.dragging) show_slider(ui.warmth, static_cast<int32_t>(display_follow::current_warmth()));
  // While following the computer the slider shows its level and cannot be dragged.
  if (ui.brightness.slider) lv_obj_set_clickable(ui.brightness.slider, !match);
  if (ui.warmth.slider) lv_obj_set_clickable(ui.warmth.slider, !follow);

  display_follow::TopBarFlags flags;
  flags.time = setting_on(Setting::SCREEN_CLOCK_BAR_TIME);
  flags.seconds = setting_on(Setting::SCREEN_CLOCK_BAR_SECONDS);
  flags.weather = setting_on(Setting::SCREEN_CLOCK_BAR_WEATHER);
  flags.now_playing = setting_on(Setting::SCREEN_CLOCK_BAR_NOW_PLAYING);
  flags.network = setting_on(Setting::SCREEN_NETWORK_STATUS_ICON);
  set_text(ui.top_bar_summary, display_follow::top_bar_summary(flags).c_str());
  // The active layout's name, again only after a layout was saved / switched.
  if (ui.layouts_value && ui.layouts_revision != layouts::revision()) {
    ui.layouts_revision = layouts::revision();
    set_text(ui.layouts_value, layouts::active_name());
  }
}

void on_brightness_event(lv_event_t *event) {
  SettingsSheet &s = sheet();
  PillSlider &p = s.ui.brightness;
  lv_obj_t *slider = lv_event_get_target_obj(event);
  if (!slider || slider != p.slider) return;
  const uint32_t now = esphome::millis();
  switch (lv_event_get_code(event)) {
    case LV_EVENT_PRESSED: {
      lv_indev_t *indev = lv_event_get_indev(event);
      if (!accepts_press() || display_follow::follow_brightness()) {
        p.dragging = false;
        if (indev) lv_indev_wait_release(indev);
        break;
      }
      p.dragging = true;
      p.last_preview_ms = 0;
      if (indev) {
        lv_point_t point{};
        lv_indev_get_point(indev, &point);
        lv_slider_set_value(slider, slider_value_at(slider, point.x), LV_ANIM_OFF);
      }
      [[fallthrough]];
    }
    case LV_EVENT_VALUE_CHANGED: {
      if (!p.dragging) break;
      // Never below the panel's lowest brightness.
      int32_t value = std::max<int32_t>(SETTINGS_BACKLIGHT_MIN_PERCENT, lv_slider_get_value(slider));
      show_slider(p, value);
      if (now - p.last_preview_ms >= PREVIEW_GAP_MS) {
        p.last_preview_ms = now;
        display_follow::preview_brightness(static_cast<uint32_t>(value));
      }
      break;
    }
    case LV_EVENT_RELEASED:
    case LV_EVENT_PRESS_LOST: {
      if (!p.dragging) break;
      p.dragging = false;
      const int32_t value = std::max<int32_t>(SETTINGS_BACKLIGHT_MIN_PERCENT, lv_slider_get_value(slider));
      show_slider(p, value);
      display_follow::preview_brightness(static_cast<uint32_t>(value));
      // Saved once, as the web editor's manual brightness (mode: manual).
      if (bindings().save_manual_brightness) bindings().save_manual_brightness(static_cast<uint32_t>(value));
      ESP_LOGD(TAG, "Brightness %d %% saved", static_cast<int>(value));
      break;
    }
    default:
      break;
  }
}

void on_warmth_event(lv_event_t *event) {
  SettingsSheet &s = sheet();
  PillSlider &p = s.ui.warmth;
  lv_obj_t *slider = lv_event_get_target_obj(event);
  if (!slider || slider != p.slider) return;
  const uint32_t now = esphome::millis();
  switch (lv_event_get_code(event)) {
    case LV_EVENT_PRESSED: {
      lv_indev_t *indev = lv_event_get_indev(event);
      if (!accepts_press() || display_follow::follow_warmth()) {
        p.dragging = false;
        if (indev) lv_indev_wait_release(indev);
        break;
      }
      p.dragging = true;
      p.last_preview_ms = 0;
      if (indev) {
        lv_point_t point{};
        lv_indev_get_point(indev, &point);
        lv_slider_set_value(slider, slider_value_at(slider, point.x), LV_ANIM_OFF);
      }
      [[fallthrough]];
    }
    case LV_EVENT_VALUE_CHANGED: {
      if (!p.dragging) break;
      const int32_t value = lv_slider_get_value(slider);
      show_slider(p, value);
      if (now - p.last_preview_ms >= PREVIEW_GAP_MS) {
        p.last_preview_ms = now;
        display_follow::preview_warmth(static_cast<uint32_t>(value));
      }
      break;
    }
    case LV_EVENT_RELEASED:
    case LV_EVENT_PRESS_LOST: {
      if (!p.dragging) break;
      p.dragging = false;
      const int32_t value = lv_slider_get_value(slider);
      show_slider(p, value);
      // Taken at once (no flicker back to the old value until the saved
      // setting comes back), then saved once.
      display_follow::set_manual_warmth(static_cast<uint32_t>(value));
      display_follow::preview_warmth(display_follow::NO_VALUE);
      char text[8];
      std::snprintf(text, sizeof(text), "%d", static_cast<int>(value));
      if (bindings().save_scalar) bindings().save_scalar(Setting::DISPLAY_WARMTH, text);
      ESP_LOGD(TAG, "Warm light %d saved", static_cast<int>(value));
      break;
    }
    default:
      break;
  }
}

void on_match_tap(lv_event_t *) {
  SettingsSheet &s = sheet();
  const bool on = !display_follow::follow_brightness();
  // Shown and used at once; the saved setting comes back through its publisher.
  display_follow::set_follow_brightness(on);
  show_toggle(s.ui.match, on);
  save_switch(Setting::DISPLAY_BRIGHTNESS_FOLLOW, on);
  tick_soon();
}

void on_follow_tap(lv_event_t *) {
  SettingsSheet &s = sheet();
  const bool on = !display_follow::follow_warmth();
  display_follow::set_follow_warmth(on);
  show_toggle(s.ui.follow, on);
  save_switch(Setting::DISPLAY_WARMTH_FOLLOW, on);
  tick_soon();
}

void on_top_bar_tap(lv_event_t *) { open_by_name("top_bar"); }
void on_layouts_tap(lv_event_t *) { open_by_name("layouts"); }

lv_obj_t *list_row(lv_obj_t *list, int32_t y, const char *icon, const char *text, lv_obj_t **value, TapHandler tap) {
  Styles &st = styles();
  lv_obj_t *row = box(list);
  if (!row) return nullptr;
  place(row, 0, y, CARD_WIDTH - 2, LIST_ROW_HEIGHT);
  lv_obj_add_style(row, &st.row_pressed, static_cast<lv_style_selector_t>(LV_PART_MAIN) |
                                             static_cast<lv_style_selector_t>(LV_STATE_PRESSED));
  bind_tap(row, tap);
  const int32_t centre = LIST_ROW_HEIGHT / 2;
  lv_obj_t *glyph = label(row, fonts().icon_small, icon);
  place(glyph, INNER_X - 1, centre - line_height(fonts().icon_small) / 2);
  lv_obj_t *name = label(row, fonts().small, text);
  place(name, INNER_X + 34, centre - line_height(fonts().small) / 2);
  lv_obj_t *chevron = label(row, fonts().icon_small, ICON_CHEVRON_RIGHT, TextTone::SECONDARY);
  place(chevron, CARD_WIDTH - 2 - INNER_X - 20, centre - line_height(fonts().icon_small) / 2);
  const int32_t value_left = INNER_X + 34 + text_width(fonts().small, text) + 16;
  const int32_t value_right = CARD_WIDTH - 2 - INNER_X - 28;
  *value = label(row, fonts().small, "", TextTone::SECONDARY);
  if (*value) {
    single_line(*value, std::max<int32_t>(10, value_right - value_left), LV_TEXT_ALIGN_RIGHT);
    place(*value, value_left, centre - line_height(fonts().small) / 2);
  }
  return row;
}

void build(lv_obj_t *root) {
  SettingsSheet &s = sheet();
  Ui &ui = s.ui;
  ui = Ui{};
  top_row(root, "Settings");

  lv_obj_t *bright_card = settings_card(root, CARD_Y[0], CARD_HEIGHT);
  if (bright_card) {
    header(bright_card, "BRIGHTNESS", &ui.brightness.value);
    lv_obj_t *value = ui.brightness.value;
    build_slider(bright_card, ui.brightness, &styles().fill_white, ICON_SUN, on_brightness_event);
    ui.brightness.value = value;
    build_toggle(bright_card, ui.match, INNER_X, TOGGLE_ROW_CENTRE_Y, INNER_WIDTH, "Match my computer screen",
                 on_match_tap, nullptr);
  }

  // Warm light: only on displays that can tint.
  const bool warm = display_follow::warmth_supported();
  if (warm) {
    ui.warm_card = settings_card(root, CARD_Y[1], CARD_HEIGHT);
    if (ui.warm_card) {
      header(ui.warm_card, "WARM LIGHT", &ui.warmth.value);
      lv_obj_t *value = ui.warmth.value;
      build_slider(ui.warm_card, ui.warmth, &styles().fill_warm, ICON_MOON, on_warmth_event);
      ui.warmth.value = value;
      build_toggle(ui.warm_card, ui.follow, INNER_X, TOGGLE_ROW_CENTRE_Y, INNER_WIDTH, "Follow computer night light",
                   on_follow_tap, nullptr);
    }
  }

  const bool layouts = is_registered("layouts");
  const int32_t list_y = warm ? LIST_Y : CARD_Y[1];
  const int32_t list_height = 4 + LIST_ROW_HEIGHT * (layouts ? 2 : 1) + (layouts ? 1 : 0) + 4;
  ui.list = settings_card(root, list_y, list_height);
  if (ui.list) {
    ui.top_bar_row = list_row(ui.list, 4, ICON_TOP_BAR, "Top bar", &ui.top_bar_summary, on_top_bar_tap);
    if (layouts) {
      ui.divider = box(ui.list);
      if (ui.divider) {
        lv_obj_add_style(ui.divider, &styles().divider, LV_PART_MAIN);
        place(ui.divider, INNER_X, 4 + LIST_ROW_HEIGHT, INNER_WIDTH, 1);
      }
      ui.layouts_row =
          list_row(ui.list, 5 + LIST_ROW_HEIGHT, ICON_LAYOUTS, "Layouts", &ui.layouts_value, on_layouts_tap);
      ui.layouts_revision = layouts::revision();
      set_text(ui.layouts_value, layouts::active_name());
    }
  }
  render(s);
}

void on_close(CloseReason) {
  SettingsSheet &s = sheet();
  // A finger still on a slider when the sheet goes: end the preview.
  if (s.ui.warmth.dragging) display_follow::preview_warmth(display_follow::NO_VALUE);
  s.ui = Ui{};
}

uint32_t on_tick(uint32_t) {
  render(sheet());
  return TICK_MS;
}

// ---------------------------------------------------------------------------
// "top_bar": what the clock bar shows
// ---------------------------------------------------------------------------

struct TopBarRow {
  Setting setting;
  const char *text;
};

constexpr std::array<TopBarRow, 7> TOP_BAR_ROWS{{
    {Setting::SCREEN_CLOCK_BAR_TIME, "Show time"},
    {Setting::SCREEN_CLOCK_BAR_SECONDS, "Show seconds"},
    {Setting::SCREEN_CLOCK_BAR_AM_PM, "Show AM / PM"},
    {Setting::SCREEN_CLOCK_BAR_TIME_CENTERED, "Centre the time"},
    {Setting::SCREEN_CLOCK_BAR_WEATHER, "Show weather"},
    {Setting::SCREEN_CLOCK_BAR_NOW_PLAYING, "Now-playing icon"},
    {Setting::SCREEN_NETWORK_STATUS_ICON, "Network icon"},
}};
constexpr int32_t TOP_BAR_ROW_PITCH = 52;

struct TopBarSheet {
  std::array<Toggle, TOP_BAR_ROWS.size()> toggles{};
};

TopBarSheet &top_bar() {
  static TopBarSheet instance;
  return instance;
}

void render_top_bar() {
  TopBarSheet &t = top_bar();
  for (size_t i = 0; i < TOP_BAR_ROWS.size(); ++i) show_toggle(t.toggles[i], setting_on(TOP_BAR_ROWS[i].setting));
}

void on_top_bar_toggle(lv_event_t *event) {
  const auto index = reinterpret_cast<uintptr_t>(lv_event_get_user_data(event));
  if (index >= TOP_BAR_ROWS.size()) return;
  Toggle &toggle = top_bar().toggles[index];
  const bool on = !toggle.on;
  show_toggle(toggle, on);
  // The bar itself changes under the sheet (the switch's own actions) and is
  // seen as soon as the sheet closes.
  save_switch(TOP_BAR_ROWS[index].setting, on);
  tick_soon();
}

void build_top_bar(lv_obj_t *root) {
  TopBarSheet &t = top_bar();
  t = TopBarSheet{};
  top_row(root, "Top bar");
  const int32_t height = 6 + TOP_BAR_ROW_PITCH * static_cast<int32_t>(TOP_BAR_ROWS.size()) + 6;
  lv_obj_t *list = settings_card(root, CONTENT_TOP, height);
  if (!list) return;
  for (size_t i = 0; i < TOP_BAR_ROWS.size(); ++i) {
    const int32_t centre = 6 + TOP_BAR_ROW_PITCH * static_cast<int32_t>(i) + TOP_BAR_ROW_PITCH / 2;
    build_toggle(list, t.toggles[i], INNER_X, centre, INNER_WIDTH, TOP_BAR_ROWS[i].text, on_top_bar_toggle,
                 reinterpret_cast<void *>(static_cast<uintptr_t>(i)));
    if (i == 0) continue;
    lv_obj_t *divider = box(list);
    if (divider) {
      lv_obj_add_style(divider, &styles().divider, LV_PART_MAIN);
      place(divider, INNER_X, 6 + TOP_BAR_ROW_PITCH * static_cast<int32_t>(i), INNER_WIDTH, 1);
    }
  }
  render_top_bar();
}

void on_top_bar_close(CloseReason) { top_bar() = TopBarSheet{}; }

uint32_t on_top_bar_tick(uint32_t) {
  render_top_bar();
  return 1000;
}

}  // namespace

void bind_settings(const SettingsBindings &b) { bindings() = b; }

void register_settings_sheets() {
  SheetDef def;
  def.name = "settings";
  def.background = Background::COOL;
  def.build = build;
  def.on_close = on_close;
  def.on_tick = on_tick;
  def.tick_period_ms = TICK_MS;
  sheet().id = register_sheet(def);

  SheetDef child;
  child.name = "top_bar";
  child.background = Background::COOL;
  child.build = build_top_bar;
  child.on_close = on_top_bar_close;
  child.on_tick = on_top_bar_tick;
  child.tick_period_ms = 1000;
  register_sheet(child);
}

}  // namespace espdesktop::sheets
