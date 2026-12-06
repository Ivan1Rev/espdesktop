#pragma once

// Bridge to the saved-layouts add-on (fork feature, phase P9).
//
// The add-on (layouts.cpp, the /api/v1/layouts endpoints and the panel's
// "layouts" sheet) is compiled only when common/device/layouts.yaml adds
// ESPDESKTOP_LAYOUTS. Without it the functions below are empty inline stubs,
// so callers need no #ifdef and a stock build contains none of the code.
//
// Everything here runs on the main loop.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>

#include "layout_store.h"

namespace espdesktop::layouts {

struct Tile {
  uint8_t slot{0};
  char name[LAYOUT_NAME_MAX + 1]{};
  uint32_t bytes{0};
  Summary summary{};
};

struct Overview {
  bool available{false};   // storage found and readable
  size_t count{0};         // tiles used, in slot order
  std::array<Tile, MAX_LAYOUTS> tiles{};
  uint8_t active_slot{0};  // the stored layout the panel shows now, 0 when none
  uint8_t last_slot{0};    // the layout applied or saved last (0 when none)
  bool modified{false};    // the panel shows the last layout with unsaved changes
  bool current_saved{false};  // the live layout equals a stored layout
  size_t free_bytes{0};
  size_t capacity_bytes{0};
};

enum class Op : uint8_t { SAVE, APPLY, REMOVE };

// Called on the main loop when a queued operation has finished. `message` is
// a short sentence for the user (empty when ok).
using DoneCallback = void (*)(Op op, uint8_t slot, bool ok, const char *message);

// The name an unsaved layout is kept under before a switch replaces it.
inline constexpr const char *KEEP_NAME = "Main";

#ifdef ESPDESKTOP_LAYOUTS

inline constexpr bool AVAILABLE = true;

// Reads the store (and, once per configuration generation, the live layout).
bool overview(Overview *out);
// The active layout's name, "" when the live layout is not a stored one. For
// the settings sheet's "Layouts" row; "Main (changed)" style is not used: a
// modified layout shows its name followed by " *".
const char *active_name();
// Queues an operation; it runs on the next loop pass outside LVGL's event
// handling. SAVE stores the live layout under `slot` with `name`; APPLY
// switches to the layout in `slot` (keeping an unsaved live layout as
// KEEP_NAME first); REMOVE deletes `slot`. False when one is already queued.
bool request(Op op, uint8_t slot, const char *name = nullptr);
bool busy();
void set_done_callback(DoneCallback callback);
// The name APPLY would keep the live layout under, "" when nothing needs
// keeping (it is saved already). Set `no_room` when it cannot be kept.
const char *keep_name_for_switch(bool *no_room);
// Changes whenever the stored layouts or the active one change.
uint32_t revision();

// Calls `visit` with every stored layout document (v2), one at a time.
void visit_stored_documents(const std::function<void(const uint8_t *, size_t)> &visit);

// From EspDesktopApp::loop.
void loop(bool ui_ready);
// From common/device/layouts.yaml: shows home page 1 (after a switch).
void bind_go_home(void (*go_home)());

#else

inline constexpr bool AVAILABLE = false;

inline bool overview(Overview *out) {
  if (out) *out = Overview{};
  return false;
}
inline const char *active_name() { return ""; }
inline bool request(Op, uint8_t, const char * = nullptr) { return false; }
inline bool busy() { return false; }
inline void set_done_callback(DoneCallback) {}
inline const char *keep_name_for_switch(bool *no_room) {
  if (no_room) *no_room = false;
  return "";
}
inline uint32_t revision() { return 0; }
inline void visit_stored_documents(const std::function<void(const uint8_t *, size_t)> &) {}
inline void loop(bool) {}
inline void bind_go_home(void (*)()) {}

#endif

}  // namespace espdesktop::layouts
