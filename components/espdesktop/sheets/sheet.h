#pragma once

// Full-screen sheets (fork add-on): the framework every sheet is written
// against. A sheet is a 480 x 480 pop-up on LVGL's system layer that covers
// the clock bar: the tools launcher, the calculator, the timer, and the sheets
// later phases add.
//
// Writing a sheet (one .cpp/.h per sheet in this directory):
//   1. Keep its state in plain structs (a static instance). Its widgets exist
//      only while it is on screen: build() creates them under `root` every
//      time the sheet appears, and the host deletes `root` when it goes away.
//   2. Fill a SheetDef and pass it to register_sheet() from a
//      register_<name>_sheet() function; add that call to
//      register_builtin_sheets() in sheet_host.cpp.
//   3. Use the builders in sheet_ui.h (top row, glass panel, round button,
//      chip, key button) so every sheet looks the same, and bind_tap() for
//      everything that can be tapped: it applies the shared tap guards.
//   4. Navigate with open() / back() / close_all(); they take effect on the
//      next loop pass, so they are safe to call from a tap handler.
//
// What the host gives every sheet (sheet_host.cpp, rules in sheet_logic.h):
// one sheet on screen at a time, a back stack of three, the shared modal slot
// (ControlModalKind::SHEET, so stock modals, the Spotify pop-up and sheets
// never fight), stepping aside for the screensaver / night / display off /
// stock modals and coming back afterwards, tap guards, the left-edge back
// swipe, 1 Hz style ticks only while visible, and the debug endpoint.
//
// Everything here runs on the main loop.

#include <cstddef>
#include <cstdint>

#include "esphome/components/lvgl/lvgl_esphome.h"

#include "esphome/components/espdesktop/sheets_api.h"
#include "sheet_gradient.h"
#include "sheet_logic.h"

namespace espdesktop::sheets {

inline constexpr size_t MAX_SHEETS = 24;

struct SheetDef {
  // Lower-case identifier: card taps, the debug endpoint and the state JSON
  // use it. Must be a string literal ([a-z0-9_], at most 24 characters).
  const char *name{nullptr};
  // One vertical two-colour gradient per sheet: sheet_gradient.h.
  Background background{Background::COOL};
  // Creates the widgets under `root` (480 x 480, gradient already set). Runs
  // every time the sheet appears: opened, returned to, or resumed.
  void (*build)(lv_obj_t *root){nullptr};
  // Optional. After build(), before the first frame.
  void (*on_open)(OpenReason reason){nullptr};
  // Optional. Just before `root` and everything under it is deleted: forget
  // every widget pointer here.
  void (*on_close)(CloseReason reason){nullptr};
  // Optional. Runs only while the sheet is on screen, first one
  // tick_period_ms after it appeared. Change only the labels whose text
  // changed. Returns the delay in ms until the next call, or 0 for
  // tick_period_ms.
  uint32_t (*on_tick)(uint32_t now_ms){nullptr};
  uint32_t tick_period_ms{1000};
  // Optional. Runs about four times a second whether or not the sheet is open
  // or the display is on (a countdown that must notice it reached zero). Never
  // touch widgets here unless is_shown() says they exist.
  void (*on_background)(uint32_t now_ms){nullptr};
};

// Font roles of the 480 x 480 panel, bound from YAML (compiled modules cannot
// use id()). All of them are existing roles except icon_small.
struct Fonts {
  const lv_font_t *small{nullptr};          // Roboto 18: titles, labels, chips
  const lv_font_t *body{nullptr};           // Roboto 22: keys, buttons
  const lv_font_t *title{nullptr};          // Roboto Light 34
  const lv_font_t *display_small{nullptr};  // Roboto Light 40
  const lv_font_t *display{nullptr};        // Roboto Light 60: calculator result
  const lv_font_t *number{nullptr};         // Roboto Light 44, only "0123456789.-°/%: dhms"
  const lv_font_t *number_large{nullptr};   // Roboto Light 110, only "0123456789.-°/%:"
  const lv_font_t *icon{nullptr};           // 44 px, every icon of product/v2/icons.json
  const lv_font_t *icon_small{nullptr};     // 24 px, only the glyphs listed in common/device/sheets.yaml
  const lv_font_t *huge{nullptr};           // Roboto Light 70 (phase P3: the weather sheet's temperature)
  const lv_font_t *icon_status{nullptr};    // 24 px status icons: Wi-Fi, battery, every weather glyph
};

struct Bindings {
  Fonts fonts{};
  void (*wake)(){nullptr};               // runs the screensaver wake script
  bool (*night_active)(){nullptr};       // panel night schedule is active now
  void (*refresh_clock_bar)(){nullptr};  // rewrites the clock-bar time once
  const char *(*clock_bar_text)(){nullptr};  // what the clock-bar time label shows (debug state)
};

// Called once from the boot handler in common/device/sheets.yaml.
void bind(const Bindings &bindings);

// Returns the sheet's id, or NO_SHEET when the definition is unusable, the
// name is taken or the registry is full.
SheetId register_sheet(const SheetDef &def);
SheetId find_sheet(const char *name);
const char *sheet_name(SheetId id);

// Puts the sheet on top of the back stack. A sheet that is already on the
// stack is returned to; a fourth level replaces the third. Returns false for
// an unknown id.
bool open(SheetId id);
// Opens the sheet without a touch: wakes the idle screensaver (never the
// night schedule or a display that is off) and appears once the touch screen
// has been idle for 1.5 s. Does nothing when the sheet is already in front.
void alert(SheetId id);
// back() and close_all() are declared in sheets_api.h.

SheetId current();           // top of the back stack, NO_SHEET when none
size_t depth();              // sheets on the back stack
bool on_stack(SheetId id);
bool is_shown(SheetId id);   // its widgets are on screen now
// Runs the shown sheet's on_tick on the next loop pass (after a tap changed
// what it has to count).
void tick_soon();

// A game board of the shown sheet takes swipes in every direction: a swipe
// that starts on `obj` (or inside it) is not the left-edge back gesture. Call
// from build(); forgotten when the sheet's widgets go away.
void claim_swipes(lv_obj_t *obj);

// For a widget that handles its own presses instead of bind_tap() (a slider).
// True when a press that begins now counts: the sheet in front has been on
// screen for 400 ms and is not about to be replaced.
bool accepts_press();
// Whatever is pressed right now does nothing when it is released (the thing
// it would have acted on is gone, for example the song changed).
void cancel_presses();

const Fonts &fonts();

}  // namespace espdesktop::sheets
