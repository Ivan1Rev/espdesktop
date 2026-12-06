#pragma once

// Bridge to the full-screen sheets add-on (fork feature).
//
// The add-on lives in components/espdesktop/sheets, a component of its own
// that only the V2 build YAMLs load (builds/guition-esp32-s3-4848s040.factory.yaml
// and builds/spotify-popup.yaml, through
// common/device/sheets.yaml). Loading it defines ESPDESKTOP_SHEETS for every
// translation unit. The rest of the firmware reaches the add-on only through
// the functions below; in a build without it they are empty inline stubs, so
// callers need no #ifdef and stock builds contain none of the sheet code.
//
// All of these run on the main loop only.

#include <cstdint>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace espdesktop::sheets {

// The countdown of the timer sheet, for the timer widget card. The model
// lives in sheets/timer_sheet.cpp and keeps counting while the sheet is
// closed; this is a read-only look at it (as of its last update, at most a
// quarter of a second old).
struct TimerStatus {
  enum class Phase : uint8_t { IDLE, RUNNING, PAUSED, FINISHED };
  Phase phase{Phase::IDLE};
  uint32_t seconds_left{0};  // whole seconds, rounded up like the sheet shows them
};

// Panel setting screen_pull_down_settings (phase P8): a downward swipe from
// the clock bar of a home page opens the settings sheet. Written by its
// publisher in common/config/display.yaml, read by button_grid_navigation.h.
inline bool &pull_down_settings_enabled() {
  static bool enabled = false;
  return enabled;
}

// The default app pop-up (phase P6, card option app_sheet=default): what a
// tap on an app card hands to the "app" sheet. Built by the card code
// (button_grid_basic_action_driver.h), which alone knows the card, its
// shortcut page and how to send their actions.
struct AppSheetTile {
  std::string label;
  std::string glyph;  // one glyph of the 44 px card icon font
};

inline constexpr int APP_TILE_FRONT = -1;  // "Bring to front": the app's own action again
inline constexpr int APP_TILE_CLOSE = -2;  // "Close window": window.close.<app id>

struct AppSheetRequest {
  std::string app_id;  // the card's action id, e.g. linux.obsidian
  std::string name;    // the card's label
  std::string glyph;   // card icon glyph, shown when there is no app picture
  // The app's picture, RGB565A8, icon_side x icon_side, from malloc / heap_caps
  // (PSRAM). The sheet owns it from here on and frees it.
  uint8_t *icon{nullptr};
  int icon_side{0};
  bool have_average{false};
  uint32_t average_rgb{0};  // the picture's average colour: the sheet's tint
  bool action_sent{false};  // this tap sent the app's action ("Opened on your computer")
  std::vector<AppSheetTile> shortcuts;  // at most 4, from the app's shortcut page
  std::function<bool(int tile)> invoke;  // shortcut index, APP_TILE_FRONT or APP_TILE_CLOSE
  std::function<bool()> focused;          // the companion reports this app in front
  std::function<bool()> can_close;        // the companion offers "Close window" for it
};

// Debug / tests: "app_<slot>" opens the default app sheet for home slot
// <slot> without sending anything; the card code installs the opener.
using AppSheetSlotOpener = bool (*)(int slot);

#ifdef ESPDESKTOP_SHEETS

inline constexpr bool AVAILABLE = true;

// Called from EspDesktopApp::loop. ui_ready is false while the grid scene is
// rebuilding; timers keep counting but widgets are left alone.
void loop(bool ui_ready);

// Opens the sheet registered under `name` ("tools", "calculator", "timer",
// ...) on top of the back stack. Returns false, and does nothing, when no
// such sheet is registered. The sheet appears on the next loop pass.
bool open_by_name(const char *name);
bool is_registered(const char *name);

// Leaves the top sheet (the one below it returns, or the screen that was
// showing). Returns false when no sheet was open.
bool back();
// Closes every sheet. Returns false when no sheet was open.
bool close_all();

// Name of the top sheet of the back stack, nullptr when none is open.
const char *current_name();

// Appends one JSON object describing the sheets (debug remote).
void describe_json(std::string &json);

TimerStatus timer_status();

// Shows the default app sheet for this request (on the next loop pass).
// False when the sheet is not registered.
bool open_app_sheet(AppSheetRequest request);
bool app_sheet_available();
void set_app_sheet_slot_opener(AppSheetSlotOpener opener);

#else

inline constexpr bool AVAILABLE = false;

inline void loop(bool) {}
inline bool open_by_name(const char *) { return false; }
inline bool is_registered(const char *) { return false; }
inline bool back() { return false; }
inline bool close_all() { return false; }
inline const char *current_name() { return nullptr; }
inline void describe_json(std::string &json) { json += "{\"available\":false}"; }
inline TimerStatus timer_status() { return {}; }
inline bool open_app_sheet(AppSheetRequest request) {
  std::free(request.icon);
  return false;
}
inline bool app_sheet_available() { return false; }
inline void set_app_sheet_slot_opener(AppSheetSlotOpener) {}

#endif

}  // namespace espdesktop::sheets
