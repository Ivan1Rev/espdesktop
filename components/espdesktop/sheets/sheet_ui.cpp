#include "sheet_ui.h"

#include <cstring>

#include "sheet_gradient.h"
#include "sheet_internal.h"

namespace espdesktop::sheets {
namespace {

constexpr lv_style_selector_t MAIN = static_cast<lv_style_selector_t>(LV_PART_MAIN);
constexpr lv_style_selector_t PRESSED = MAIN | static_cast<lv_style_selector_t>(LV_STATE_PRESSED);
constexpr lv_style_selector_t CHECKED = MAIN | static_cast<lv_style_selector_t>(LV_STATE_CHECKED);
constexpr lv_style_selector_t CHECKED_PRESSED = CHECKED | static_cast<lv_style_selector_t>(LV_STATE_PRESSED);
constexpr lv_style_selector_t DISABLED = MAIN | static_cast<lv_style_selector_t>(LV_STATE_DISABLED);
constexpr lv_style_selector_t CHECKED_DISABLED = CHECKED | static_cast<lv_style_selector_t>(LV_STATE_DISABLED);

// Opacity in percent of the mock-ups' rgba() values.
constexpr lv_opa_t opa(int percent) { return static_cast<lv_opa_t>((percent * 255 + 50) / 100); }

// Shared styles, created at the first sheet and kept: a sheet's widgets only
// point at them, which keeps building and deleting a sheet cheap.
struct Styles {
  bool ready{false};
  lv_style_t glass;
  lv_style_t glass_dark;
  lv_style_t tile_pressed;
  lv_style_t round;
  lv_style_t round_pressed;
  lv_style_t round_primary;
  lv_style_t round_primary_pressed;
  lv_style_t round_dark;
  lv_style_t round_dark_pressed;
  lv_style_t chip;
  lv_style_t chip_pressed;
  lv_style_t chip_checked;
  lv_style_t chip_checked_pressed;
  lv_style_t chip_checked_disabled;
  lv_style_t key;
  lv_style_t key_pressed;
  lv_style_t key_light;
  lv_style_t key_light_pressed;
  lv_style_t key_accent;
  lv_style_t key_accent_pressed;
  lv_style_t key_primary;
  lv_style_t key_primary_pressed;
  lv_style_t disabled;
};

void fill(lv_style_t &style, uint32_t rgb, lv_opa_t fill_opa) {
  lv_style_init(&style);
  lv_style_set_bg_color(&style, lv_color_hex(rgb));
  lv_style_set_bg_opa(&style, fill_opa);
}

void outline(lv_style_t &style, uint32_t rgb, lv_opa_t border_opa) {
  lv_style_set_border_color(&style, lv_color_hex(rgb));
  lv_style_set_border_opa(&style, border_opa);
  lv_style_set_border_width(&style, 1);
}

void text(lv_style_t &style, uint32_t rgb, lv_opa_t text_opa = LV_OPA_COVER) {
  lv_style_set_text_color(&style, lv_color_hex(rgb));
  lv_style_set_text_opa(&style, text_opa);
}

Styles &styles() {
  static Styles s;
  if (s.ready) return s;
  s.ready = true;

  // .glass: white 13 %, border white 24 %, radius 26.
  fill(s.glass, 0xFFFFFF, opa(13));
  outline(s.glass, 0xFFFFFF, opa(24));
  lv_style_set_radius(&s.glass, GLASS_RADIUS);
  // .glass.dk: #121218 at 40 %.
  fill(s.glass_dark, 0x121218, opa(40));
  outline(s.glass_dark, 0xFFFFFF, opa(24));
  lv_style_set_radius(&s.glass_dark, GLASS_RADIUS);
  fill(s.tile_pressed, 0xFFFFFF, opa(18));

  // .rb: 44 px circle, white 16 %, border white 26 %.
  fill(s.round, 0xFFFFFF, opa(16));
  outline(s.round, 0xFFFFFF, opa(26));
  lv_style_set_radius(&s.round, LV_RADIUS_CIRCLE);
  text(s.round, COLOR_TEXT);
  fill(s.round_pressed, 0xFFFFFF, opa(34));
  fill(s.round_primary, 0xFFFFFF, LV_OPA_COVER);
  outline(s.round_primary, 0xFFFFFF, LV_OPA_COVER);
  lv_style_set_radius(&s.round_primary, LV_RADIUS_CIRCLE);
  text(s.round_primary, COLOR_TEXT_DARK);
  fill(s.round_primary_pressed, 0xD0D0D0, LV_OPA_COVER);
  // On a picture: #121218 at 50 %, border white 22 %.
  fill(s.round_dark, 0x121218, opa(50));
  outline(s.round_dark, 0xFFFFFF, opa(22));
  lv_style_set_radius(&s.round_dark, LV_RADIUS_CIRCLE);
  text(s.round_dark, COLOR_TEXT);
  fill(s.round_dark_pressed, 0x121218, opa(80));

  // .chip: pill, white 12 %, border white 20 %, text white 85 %.
  fill(s.chip, 0xFFFFFF, opa(12));
  outline(s.chip, 0xFFFFFF, opa(20));
  lv_style_set_radius(&s.chip, LV_RADIUS_CIRCLE);
  text(s.chip, COLOR_TEXT, opa(85));
  fill(s.chip_pressed, 0xFFFFFF, opa(26));
  // .chip.a: solid white, dark text.
  fill(s.chip_checked, 0xFFFFFF, LV_OPA_COVER);
  outline(s.chip_checked, 0xFFFFFF, LV_OPA_COVER);
  text(s.chip_checked, COLOR_TEXT_DARK);
  fill(s.chip_checked_pressed, 0xD0D0D0, LV_OPA_COVER);
  outline(s.chip_checked_pressed, 0xD0D0D0, LV_OPA_COVER);
  text(s.chip_checked_pressed, COLOR_TEXT_DARK);
  fill(s.chip_checked_disabled, 0xFFFFFF, opa(55));
  outline(s.chip_checked_disabled, 0xFFFFFF, opa(0));
  text(s.chip_checked_disabled, COLOR_TEXT_DARK);

  // .key: radius 22, white 14 %, border white 22 %.
  fill(s.key, 0xFFFFFF, opa(14));
  outline(s.key, 0xFFFFFF, opa(22));
  lv_style_set_radius(&s.key, KEY_RADIUS);
  text(s.key, COLOR_TEXT);
  fill(s.key_pressed, 0xFFFFFF, opa(32));
  // .key.g: white 30 %.
  fill(s.key_light, 0xFFFFFF, opa(30));
  outline(s.key_light, 0xFFFFFF, opa(22));
  lv_style_set_radius(&s.key_light, KEY_RADIUS);
  text(s.key_light, COLOR_TEXT);
  fill(s.key_light_pressed, 0xFFFFFF, opa(50));
  // .key.o: solid orange.
  fill(s.key_accent, COLOR_ORANGE, LV_OPA_COVER);
  outline(s.key_accent, COLOR_ORANGE, LV_OPA_COVER);
  lv_style_set_radius(&s.key_accent, KEY_RADIUS);
  text(s.key_accent, COLOR_TEXT);
  fill(s.key_accent_pressed, 0xFFC469, LV_OPA_COVER);
  outline(s.key_accent_pressed, 0xFFC469, LV_OPA_COVER);
  fill(s.key_primary, 0xFFFFFF, LV_OPA_COVER);
  outline(s.key_primary, 0xFFFFFF, LV_OPA_COVER);
  lv_style_set_radius(&s.key_primary, KEY_RADIUS);
  text(s.key_primary, COLOR_TEXT_DARK);
  fill(s.key_primary_pressed, 0xD0D0D0, LV_OPA_COVER);
  outline(s.key_primary_pressed, 0xD0D0D0, LV_OPA_COVER);

  // Any button that is switched off: barely there, text at 35 %.
  lv_style_init(&s.disabled);
  lv_style_set_bg_opa(&s.disabled, opa(6));
  lv_style_set_border_opa(&s.disabled, opa(12));
  lv_style_set_text_opa(&s.disabled, opa(35));
  return s;
}

// ---------------------------------------------------------------------------
// Background gradient: a dithered strip (sheet_gradient.h), 16 pixels wide and
// as tall as the sheet, tiled across the root by an image widget. It lives in
// PSRAM (15 KB) only while the sheet is on screen, and redrawing any part of
// the sheet copies just the tiles under that part.
// ---------------------------------------------------------------------------

void on_gradient_deleted(lv_event_t *event) {
  auto *strip = static_cast<lv_draw_buf_t *>(lv_event_get_user_data(event));
  if (strip) lv_draw_buf_destroy(strip);
}

void add_gradient(lv_obj_t *root, Background background) {
  lv_draw_buf_t *strip = lv_draw_buf_create(GRADIENT_TILE_WIDTH, SHEET_SIDE, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
  if (!strip || !strip->data || static_cast<size_t>(strip->header.stride) < GRADIENT_TILE_WIDTH * sizeof(uint16_t)) {
    if (strip) lv_draw_buf_destroy(strip);
    return;
  }
  const Gradient colours = gradient(background);
  uint16_t row_pixels[GRADIENT_TILE_WIDTH];
  for (uint32_t row = 0; row < static_cast<uint32_t>(SHEET_SIDE); ++row) {
    gradient_row(colours, row, SHEET_SIDE - 1, row_pixels, GRADIENT_TILE_WIDTH);
    std::memcpy(strip->data + static_cast<size_t>(row) * strip->header.stride, row_pixels, sizeof(row_pixels));
  }
  lv_obj_t *image = lv_image_create(root);
  if (!image) {
    lv_draw_buf_destroy(strip);
    return;
  }
  lv_obj_remove_style_all(image);
  lv_obj_set_clickable(image, false);
  lv_image_set_src(image, strip);
  lv_image_set_inner_align(image, LV_IMAGE_ALIGN_TILE);
  lv_obj_set_pos(image, 0, 0);
  lv_obj_set_size(image, SHEET_SIDE, SHEET_SIDE);
  // The strip goes when its image goes (with the sheet's root).
  lv_obj_add_event_cb(image, on_gradient_deleted, LV_EVENT_DELETE, strip);
}

lv_obj_t *plain(lv_obj_t *parent) {
  lv_obj_t *obj = parent ? lv_obj_create(parent) : nullptr;
  if (!obj) return nullptr;
  lv_obj_remove_style_all(obj);
  lv_obj_set_scrollable(obj, false);
  lv_obj_set_scroll_on_focus(obj, false);
  lv_obj_set_clickable(obj, false);
  return obj;
}

// Centred label that takes its colour from the button around it.
lv_obj_t *centred_label(lv_obj_t *button, const lv_font_t *font, const char *content) {
  lv_obj_t *child = label(button, font, content);
  if (child) lv_obj_center(child);
  return child;
}

void on_back_tap(lv_event_t *) { back(); }

}  // namespace

namespace internal {

lv_obj_t *create_root(lv_obj_t *layer, Background background) {
  lv_obj_t *root = plain(layer);
  if (!root) return nullptr;
  lv_obj_set_size(root, SHEET_SIDE, SHEET_SIDE);
  lv_obj_align(root, LV_ALIGN_CENTER, 0, 0);
  // An opaque plain background first, so LVGL knows that nothing below the
  // sheet needs drawing (and as the fallback when memory is short).
  lv_obj_set_style_bg_color(root, lv_color_hex(gradient(background).bottom), MAIN);
  lv_obj_set_style_bg_opa(root, LV_OPA_COVER, MAIN);
  add_gradient(root, background);
  // add_gradient() made the strip the root's first child (or nothing, when
  // memory was short): set_gradient_hidden() relies on that.
  // Inherited by every label that does not say otherwise.
  lv_obj_set_style_text_color(root, lv_color_hex(COLOR_TEXT), MAIN);
  // Nothing below the sheet may be touched through it.
  lv_obj_set_clickable(root, true);
  return root;
}

}  // namespace internal

lv_obj_t *box(lv_obj_t *parent) { return plain(parent); }

lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, const char *content, TextTone tone) {
  lv_obj_t *obj = parent ? lv_label_create(parent) : nullptr;
  if (!obj) return nullptr;
  if (font) lv_obj_set_style_text_font(obj, font, MAIN);
  switch (tone) {
    case TextTone::SECONDARY:
      lv_obj_set_style_text_opa(obj, OPA_SECONDARY, MAIN);
      break;
    case TextTone::DARK:
      lv_obj_set_style_text_color(obj, lv_color_hex(COLOR_TEXT_DARK), MAIN);
      break;
    case TextTone::INHERIT:
      break;
  }
  lv_label_set_text(obj, content ? content : "");
  return obj;
}

void single_line(lv_obj_t *obj, int32_t width, lv_text_align_t align) {
  if (!obj) return;
  lv_label_set_long_mode(obj, LV_LABEL_LONG_MODE_DOTS);
  lv_obj_set_size(obj, width, line_height(lv_obj_get_style_text_font(obj, LV_PART_MAIN)));
  lv_obj_set_style_text_align(obj, align, MAIN);
}

void place(lv_obj_t *obj, int32_t x, int32_t y) {
  if (obj) lv_obj_set_pos(obj, x, y);
}

void place(lv_obj_t *obj, int32_t x, int32_t y, int32_t width, int32_t height) {
  if (!obj) return;
  lv_obj_set_pos(obj, x, y);
  lv_obj_set_size(obj, width, height);
}

void set_text(lv_obj_t *obj, const char *content) {
  if (!obj) return;
  if (!content) content = "";
  const char *current = lv_label_get_text(obj);
  if (current && std::strcmp(current, content) == 0) return;
  lv_label_set_text(obj, content);
}

void set_hidden(lv_obj_t *obj, bool hidden) {
  if (obj && lv_obj_is_hidden(obj) != hidden) lv_obj_set_hidden(obj, hidden);
}

void set_checked(lv_obj_t *obj, bool checked) {
  if (obj && lv_obj_is_checked(obj) != checked) lv_obj_set_state(obj, LV_STATE_CHECKED, checked);
}

void set_enabled(lv_obj_t *obj, bool enabled) {
  if (obj && lv_obj_is_disabled(obj) == enabled) lv_obj_set_state(obj, LV_STATE_DISABLED, !enabled);
}

void set_font(lv_obj_t *obj, const lv_font_t *font) {
  if (!obj || !font || lv_obj_get_style_text_font(obj, LV_PART_MAIN) == font) return;
  lv_obj_set_style_text_font(obj, font, MAIN);
}

int32_t text_width(const lv_font_t *font, const char *content) {
  if (!font || !content || !*content) return 0;
  lv_point_t size{};
  lv_text_get_size(&size, content, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
  return size.x;
}

int32_t line_height(const lv_font_t *font) { return font ? lv_font_get_line_height(font) : 0; }

TopRow top_row(lv_obj_t *root, const char *title, const char *subtitle, const char *right_icon, TapHandler right_tap,
               void *right_user_data) {
  TopRow row;
  if (!root) return row;
  row.left = round_button(root, depth() > 1 ? ICON_CHEVRON_LEFT : ICON_CHEVRON_DOWN, on_back_tap);
  place(row.left, TOP_ROW_X, TOP_ROW_Y);

  const lv_font_t *font = fonts().small;
  const int32_t text_height = line_height(font);
  const int32_t middle_x = TOP_ROW_X + ROUND_BUTTON_SIZE + 8;
  const int32_t middle_width = SHEET_SIDE - 2 * middle_x;
  const bool two_lines = subtitle != nullptr;
  const int32_t block_height = two_lines ? 2 * text_height : text_height;
  const int32_t block_top = TOP_ROW_Y + (TOP_ROW_HEIGHT - block_height) / 2;
  row.title = label(root, font, title);
  single_line(row.title, middle_width, LV_TEXT_ALIGN_CENTER);
  place(row.title, middle_x, block_top);
  if (two_lines) {
    row.subtitle = label(root, font, subtitle, TextTone::SECONDARY);
    single_line(row.subtitle, middle_width, LV_TEXT_ALIGN_CENTER);
    place(row.subtitle, middle_x, block_top + text_height);
  }
  if (right_icon) {
    row.right = round_button(root, right_icon, right_tap, right_user_data);
    place(row.right, SHEET_SIDE - TOP_ROW_X - ROUND_BUTTON_SIZE, TOP_ROW_Y);
  }
  return row;
}

lv_obj_t *glass_panel(lv_obj_t *parent, int32_t x, int32_t y, int32_t width, int32_t height, bool dark) {
  lv_obj_t *panel = plain(parent);
  if (!panel) return nullptr;
  Styles &s = styles();
  lv_obj_add_style(panel, dark ? &s.glass_dark : &s.glass, MAIN);
  place(panel, x, y, width, height);
  return panel;
}

lv_obj_t *glass_tile(lv_obj_t *parent, int32_t x, int32_t y, int32_t width, int32_t height, TapHandler tap,
                     void *user_data) {
  lv_obj_t *tile = glass_panel(parent, x, y, width, height, true);
  if (!tile) return nullptr;
  lv_obj_add_style(tile, &styles().tile_pressed, PRESSED);
  bind_tap(tile, tap, user_data);
  return tile;
}

lv_obj_t *round_button(lv_obj_t *parent, const char *icon, TapHandler tap, void *user_data, bool primary) {
  lv_obj_t *button = plain(parent);
  if (!button) return nullptr;
  Styles &s = styles();
  lv_obj_add_style(button, primary ? &s.round_primary : &s.round, MAIN);
  lv_obj_add_style(button, primary ? &s.round_primary_pressed : &s.round_pressed, PRESSED);
  lv_obj_add_style(button, &s.disabled, DISABLED);
  lv_obj_set_size(button, ROUND_BUTTON_SIZE, ROUND_BUTTON_SIZE);
  // A little forgiveness around a small target.
  lv_obj_set_ext_click_area(button, 6);
  centred_label(button, fonts().icon_small, icon);
  bind_tap(button, tap, user_data);
  return button;
}

lv_obj_t *round_button_on_picture(lv_obj_t *parent, const char *icon, TapHandler tap, void *user_data) {
  lv_obj_t *button = plain(parent);
  if (!button) return nullptr;
  Styles &s = styles();
  lv_obj_add_style(button, &s.round_dark, MAIN);
  lv_obj_add_style(button, &s.round_dark_pressed, PRESSED);
  lv_obj_set_size(button, ROUND_BUTTON_SIZE, ROUND_BUTTON_SIZE);
  lv_obj_set_ext_click_area(button, 6);
  centred_label(button, fonts().icon_small, icon);
  bind_tap(button, tap, user_data);
  return button;
}

void set_gradient_hidden(lv_obj_t *root, bool hidden) {
  if (!root || lv_obj_get_child_count(root) == 0) return;
  lv_obj_t *strip = lv_obj_get_child(root, 0);
  // Only the tiled gradient image: a root built without one has the sheet's
  // own first widget here.
  if (!strip || !lv_obj_check_type(strip, &lv_image_class) ||
      lv_image_get_inner_align(strip) != LV_IMAGE_ALIGN_TILE)
    return;
  set_hidden(strip, hidden);
}

lv_obj_t *chip(lv_obj_t *parent, const char *content, TapHandler tap, void *user_data) {
  lv_obj_t *button = plain(parent);
  if (!button) return nullptr;
  Styles &s = styles();
  lv_obj_add_style(button, &s.chip, MAIN);
  lv_obj_add_style(button, &s.chip_pressed, PRESSED);
  lv_obj_add_style(button, &s.chip_checked, CHECKED);
  lv_obj_add_style(button, &s.chip_checked_pressed, CHECKED_PRESSED);
  lv_obj_add_style(button, &s.disabled, DISABLED);
  lv_obj_add_style(button, &s.chip_checked_disabled, CHECKED_DISABLED);
  lv_obj_set_size(button, chip_width(content), CHIP_HEIGHT);
  centred_label(button, fonts().small, content);
  bind_tap(button, tap, user_data);
  return button;
}

int32_t chip_width(const char *content) { return text_width(fonts().small, content) + 2 * CHIP_PADDING; }

lv_obj_t *key_button(lv_obj_t *parent, const char *content, KeyStyle style, TapHandler tap, void *user_data,
                     const lv_font_t *font) {
  lv_obj_t *button = plain(parent);
  if (!button) return nullptr;
  Styles &s = styles();
  switch (style) {
    case KeyStyle::GLASS:
      lv_obj_add_style(button, &s.key, MAIN);
      lv_obj_add_style(button, &s.key_pressed, PRESSED);
      break;
    case KeyStyle::LIGHT:
      lv_obj_add_style(button, &s.key_light, MAIN);
      lv_obj_add_style(button, &s.key_light_pressed, PRESSED);
      break;
    case KeyStyle::ACCENT:
      lv_obj_add_style(button, &s.key_accent, MAIN);
      lv_obj_add_style(button, &s.key_accent_pressed, PRESSED);
      break;
    case KeyStyle::PRIMARY:
      lv_obj_add_style(button, &s.key_primary, MAIN);
      lv_obj_add_style(button, &s.key_primary_pressed, PRESSED);
      break;
  }
  lv_obj_add_style(button, &s.disabled, DISABLED);
  centred_label(button, font ? font : fonts().body, content);
  bind_tap(button, tap, user_data);
  return button;
}

lv_obj_t *button_label(lv_obj_t *button) {
  if (!button) return nullptr;
  const uint32_t children = lv_obj_get_child_count(button);
  for (uint32_t i = 0; i < children; ++i) {
    lv_obj_t *child = lv_obj_get_child(button, static_cast<int32_t>(i));
    if (child && lv_obj_check_type(child, &lv_label_class)) return child;
  }
  return nullptr;
}

}  // namespace espdesktop::sheets
