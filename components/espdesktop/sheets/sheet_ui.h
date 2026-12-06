#pragma once

// Shared builders, so every sheet looks the same (the "glass" style of the
// approved mock-ups) and none of them styles a widget by hand.
//
// Rules the builders follow, and sheets must keep:
// - Nothing animates and nothing has a shadow or a transition.
// - Translucent fills are static; a state change (pressed, checked, disabled)
//   redraws only that one widget.
// - A label inside a button, chip or key takes its colour from the button, so
//   checked / disabled states recolour it without extra code.
// - Every pointer may be nullptr (out of memory): all helpers accept that.

#include <cstdint>

#include "sheet.h"

namespace espdesktop::sheets {

// Geometry of the 480 x 480 sheet.
inline constexpr int32_t SHEET_SIDE = 480;
inline constexpr int32_t TOP_ROW_X = 14;
inline constexpr int32_t TOP_ROW_Y = 12;
inline constexpr int32_t TOP_ROW_HEIGHT = 44;
inline constexpr int32_t ROUND_BUTTON_SIZE = 44;
inline constexpr int32_t CONTENT_X = 12;       // content column below the top row
inline constexpr int32_t CONTENT_TOP = 66;
inline constexpr int32_t CONTENT_WIDTH = 456;
inline constexpr int32_t CONTENT_BOTTOM = 468;
inline constexpr int32_t GLASS_RADIUS = 26;
inline constexpr int32_t KEY_RADIUS = 22;
inline constexpr int32_t CHIP_HEIGHT = 36;
inline constexpr int32_t CHIP_PADDING = 14;

// Colours.
inline constexpr uint32_t COLOR_TEXT = 0xFFFFFF;
inline constexpr uint32_t COLOR_TEXT_DARK = 0x111111;
inline constexpr uint32_t COLOR_GREEN = 0x34D17B;   // up / OK
inline constexpr uint32_t COLOR_RED = 0xFF5E57;     // down
inline constexpr uint32_t COLOR_AMBER = 0xFFB340;   // warning
inline constexpr uint32_t COLOR_ORANGE = 0xFF9F0A;  // calculator operators
inline constexpr uint8_t OPA_SECONDARY = 173;       // secondary text: white at 68 %

// Glyphs of fonts().icon_small (24 px). A glyph that is not listed in
// common/device/sheets.yaml draws as an empty box: add it there first.
inline constexpr const char *ICON_CHEVRON_DOWN = "\U000F0140";  // close a first-level sheet
inline constexpr const char *ICON_CHEVRON_LEFT = "\U000F0141";  // back from a deeper sheet
inline constexpr const char *ICON_CLOSE = "\U000F0156";
inline constexpr const char *ICON_REFRESH = "\U000F0450";
inline constexpr const char *ICON_PLUS = "\U000F0415";
inline constexpr const char *ICON_MINUS = "\U000F0374";
inline constexpr const char *ICON_BACKSPACE = "\U000F0B5C";
inline constexpr const char *ICON_HEART = "\U000F02D1";
inline constexpr const char *ICON_HEART_OUTLINE = "\U000F02D5";
inline constexpr const char *ICON_QUEUE = "\U000F0411";       // playlist-play: up next
inline constexpr const char *ICON_LYRICS = "\U000F0CB8";      // playlist-music
inline constexpr const char *ICON_MUSIC_NOTE = "\U000F0387";  // also the clock-bar now-playing icon

// Glyphs of fonts().icon (44 px): the card icon set, product/v2/icons.json.
inline constexpr const char *ICON_CALCULATOR = "\U000F00EC";
inline constexpr const char *ICON_TIMER = "\U000F051B";

enum class TextTone : uint8_t {
  INHERIT,    // the colour of the parent (white on a sheet, the button's colour inside one)
  SECONDARY,  // the same at 68 %
  DARK,       // on solid white
};

// A plain container: no style, not clickable, not scrollable.
lv_obj_t *box(lv_obj_t *parent);
lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, const char *text, TextTone tone = TextTone::INHERIT);
// One line of `width` pixels, centred or right-aligned, "..." when too long.
void single_line(lv_obj_t *label, int32_t width, lv_text_align_t align);

void place(lv_obj_t *obj, int32_t x, int32_t y);
void place(lv_obj_t *obj, int32_t x, int32_t y, int32_t width, int32_t height);
// These write only when the value differs, so calling them on every tick
// never redraws anything by itself.
void set_text(lv_obj_t *label, const char *text);
void set_hidden(lv_obj_t *obj, bool hidden);
void set_checked(lv_obj_t *obj, bool checked);
void set_enabled(lv_obj_t *obj, bool enabled);
void set_font(lv_obj_t *label, const lv_font_t *font);

int32_t text_width(const lv_font_t *font, const char *text);
int32_t line_height(const lv_font_t *font);

// Makes `obj` tappable. The handler runs on release, only for a press that
// began at least 400 ms after the sheet appeared and only while the sheet is
// still the one in front. lv_event_get_user_data() gives `user_data`.
using TapHandler = void (*)(lv_event_t *event);
void bind_tap(lv_obj_t *obj, TapHandler handler, void *user_data = nullptr);

struct TopRow {
  lv_obj_t *left{nullptr};      // close (first level) or back (deeper)
  lv_obj_t *title{nullptr};
  lv_obj_t *subtitle{nullptr};  // nullptr without a subtitle
  lv_obj_t *right{nullptr};     // nullptr without a right button
};

// The row every sheet starts with (y 12, height 44): round close / back
// button on the left (it calls back()), centred title with an optional
// subtitle, optional round button on the right. Pass "" as the title to place
// something else in the middle; the middle is free from x 66 to x 414.
TopRow top_row(lv_obj_t *root, const char *title, const char *subtitle = nullptr, const char *right_icon = nullptr,
               TapHandler right_tap = nullptr, void *right_user_data = nullptr);

// Rounded translucent panel with a hairline border. `dark` is the dark glass
// of the launcher tiles.
lv_obj_t *glass_panel(lv_obj_t *parent, int32_t x, int32_t y, int32_t width, int32_t height, bool dark = false);
// A dark glass panel that can be tapped (pressed feedback included).
lv_obj_t *glass_tile(lv_obj_t *parent, int32_t x, int32_t y, int32_t width, int32_t height, TapHandler tap,
                     void *user_data = nullptr);
// 44 px circle with a 24 px icon. `primary` is solid white with a dark icon.
lv_obj_t *round_button(lv_obj_t *parent, const char *icon, TapHandler tap, void *user_data = nullptr,
                       bool primary = false);
// The same for a button that sits on a picture: a dark see-through disc, so
// the white icon reads on a bright picture too.
lv_obj_t *round_button_on_picture(lv_obj_t *parent, const char *icon, TapHandler tap, void *user_data = nullptr);
// A sheet that paints its own background (a picture, a flat colour) hides the
// gradient its root was created with, so it is not drawn underneath for nothing.
void set_gradient_hidden(lv_obj_t *root, bool hidden);
// Pill, as wide as its text. set_checked() makes it the active one (solid
// white, dark text); set_enabled(false) dims it.
lv_obj_t *chip(lv_obj_t *parent, const char *text, TapHandler tap, void *user_data = nullptr);
// The width chip() gives a chip with this text (for laying out a row).
int32_t chip_width(const char *text);

enum class KeyStyle : uint8_t {
  GLASS,    // digits
  LIGHT,    // function keys
  ACCENT,   // orange operators
  PRIMARY,  // solid white, dark text: the main action of a sheet
};

// A rounded key with a text or an icon in the middle. `font` defaults to
// fonts().body; pass fonts().icon_small with an ICON_* glyph. The caller
// places and sizes it.
lv_obj_t *key_button(lv_obj_t *parent, const char *text, KeyStyle style, TapHandler tap, void *user_data = nullptr,
                     const lv_font_t *font = nullptr);
// The label inside a round button, chip, key or the first label of a tile.
lv_obj_t *button_label(lv_obj_t *button);

}  // namespace espdesktop::sheets
