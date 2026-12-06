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
#include <string>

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

#endif

}  // namespace espdesktop::sheets
