#pragma once

// Debug remote (fork feature): lets a computer on the local network see and
// operate the panel without anyone standing in front of it.
//
//   GET  /api/v1/debug/screenshot   the visible frame, raw RGB565 little-endian
//   POST /api/v1/debug/touch        queue a tap / hold / swipe on a virtual pointer
//   GET  /api/v1/debug/touch        {"busy":..,"last":..,"done":..}
//   GET  /api/v1/debug/state        heap, screen, modal and display state
//   POST /api/v1/debug/sheet        {"open":"<name>"} / {"back":true} / {"close":true} / {"system_close":true}
//   GET  /api/v1/debug/sheet        the sheets description (also "ext.sheets" in state)
//
// Compiled in only when ESPDESKTOP_DEBUG_REMOTE is defined (by
// common/device/debug_remote.yaml). Without the flag nothing below exists
// except register_state_section(), which is then an empty inline function so
// other modules can call it without their own #ifdef.
//
// Pure logic (parsing, gesture state machine, pixel mapping, JSON) lives in
// debug_remote_logic.h and is host tested.

#include <cstddef>
#include <cstdint>
#include <string>

#include "esphome/core/defines.h"

namespace esphome::lvgl {
class LvglComponent;
}
namespace esphome::web_server_idf {
class AsyncWebServer;
}

namespace espdesktop::debug_remote {

// Appends exactly one JSON value (normally an object) to `json`. Runs on the
// main loop while GET /api/v1/debug/state is answered, so it may read LVGL and
// application state directly. Keep it small and allocation-light.
using StateSectionWriter = void (*)(std::string &json);

#if defined(ESPDESKTOP_DEBUG_REMOTE) && defined(USE_LVGL) && defined(USE_WEBSERVER)

// Supplied once from YAML (compiled modules cannot use id()).
struct Bindings {
  esphome::lvgl::LvglComponent *lvgl{nullptr};
  int native_width{0};   // frame buffer size, before LVGL's software rotation
  int native_height{0};
  bool frame_big_endian{true};  // frame buffer stores the RGB565 high byte first
  // Any task: copy the scanned-out frame; false when a buffer swap overlapped.
  bool (*snapshot_frame)(uint16_t *pixels, size_t pixel_count){nullptr};
  // Main loop only: copy the scanned-out frame between two renders.
  bool (*copy_frame)(uint16_t *pixels, size_t pixel_count){nullptr};
  // Main loop: what the real touch screen does when a finger lands and lifts
  // (its on_touch / on_release automations). x, y are native panel pixels.
  void (*touch_down)(int x, int y){nullptr};
  void (*touch_up)(){nullptr};
};

void bind(const Bindings &bindings);

// Called from EspDesktopApp::loop: runs queued gestures and answers requests
// from the HTTP task that need the main loop.
void loop();

void register_endpoints(esphome::web_server_idf::AsyncWebServer &server);

// Adds "name": <value> under "ext" in GET /api/v1/debug/state. `name` must be
// a string literal made of [a-z0-9_]. At most 12 sections; main loop only.
void register_state_section(const char *name, StateSectionWriter writer);

#else

inline void register_state_section(const char *, StateSectionWriter) {}

#endif

}  // namespace espdesktop::debug_remote
