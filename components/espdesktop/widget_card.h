#pragma once

// The `widget` card type (fork add-on, spec D1): drawing. The card grid calls
// these from button_grid_basic_action_driver.h; the rules without LVGL are in
// widget_card_logic.h.
//
// Kinds that are shown with the card's own icon and label (tools and every kind
// that is not built yet) need nothing here. A kind with its own drawing has an
// entry in the table in widget_card.cpp (build / layout / update) and one .cpp
// file of its own (widget_now_playing.cpp). Everything runs on the main loop.

#include <string>

#include "esphome/components/lvgl/lvgl_esphome.h"

#include "widget_card_logic.h"

namespace espdesktop::widgets {

// True when the kind draws its own content (the card's icon and label are
// hidden); false for the kinds shown as an ordinary icon + label card (tools,
// timer, the kinds not built yet).
bool draws_own_content(Kind kind);

// Builds the kind's content under the card's button (the grid deletes it with
// the card's other dynamic children when the card is rebuilt). `label` is the
// card's own label: kinds shown as an icon + label card whose text changes
// (timer) write it. Does nothing for kinds without an entry in the table.
void build(lv_obj_t *button, Kind kind, const std::string &options, lv_obj_t *label = nullptr);

struct LayoutFonts {
  const lv_font_t *title{nullptr};  // the card label font
  const lv_font_t *small{nullptr};  // the display's small text font
  const lv_font_t *icon{nullptr};   // the 44 px card icon font
};

// Sizes and places the content for the card's span (after the grid laid the
// card out).
void layout(lv_obj_t *button, const LayoutFonts &fonts, int row_span, int col_span);

// Called from EspDesktopApp::loop: updates what changed, only on the screen
// that is shown, never while a sheet covers it.
void loop(bool ui_ready);

// Fork build: the 13 px font of the "SPOTIFY · PLAYING" line (bound from
// common/device/now_playing_popup.yaml). Without it the small text font is used.
void bind_status_font(const lv_font_t *font);

// Fork build: what the clock and date widgets need from the YAML side (bound
// from common/device/sheets.yaml; compiled modules cannot use id()). Existing
// font roles only (devices/.../device/fonts.yaml); a null font is skipped.
// Without the binding the clocks use the card fonts and the 24-hour time.
struct ClockBindings {
  const lv_font_t *digits_huge{nullptr};  // Roboto Light 110, digits and colon only
  const lv_font_t *huge{nullptr};         // Roboto Light 70
  const lv_font_t *display{nullptr};      // Roboto Light 60
  const lv_font_t *display_small{nullptr};  // Roboto Light 40
  const lv_font_t *title{nullptr};        // Roboto Light 34
  const lv_font_t *body{nullptr};         // Roboto 22
  const lv_font_t *small{nullptr};        // Roboto 18
  bool (*use_12h)(){nullptr};             // the panel's clock format is "12h"
};
void bind_clock(const ClockBindings &bindings);

// Fork build: the 24 px status icon font (it has every weather glyph of
// weather_logic.h), bound from common/device/sheets.yaml. Without it the
// weather widget draws its small icons with the card icon font.
void bind_small_icon_font(const lv_font_t *font);

}  // namespace espdesktop::widgets
