#pragma once

// Redraw measurements (fork, phase P11). Debug builds only: what the screen
// redraws, which part of the firmware asked for it, and what the RGB driver
// copies between its two frame buffers after each present. Shown as
// "ext.redraw" in GET /api/v1/debug/state.
//
// Without ESPDESKTOP_DEBUG_REMOTE every function below is an empty inline
// function (and every A/B switch reads "on"), so call sites need no #ifdef.
//
//   espdesktop::redraw::Scope scope(espdesktop::redraw::Source::CLOCK);
//     -> every area LVGL invalidates while `scope` lives is counted for CLOCK.
//   espdesktop::redraw::count(Source::METRICS);
//     -> one refresh request / run of that source.
//
// A/B switches (debug builds, POST /api/v1/debug/info redraw=<name>,<0|1>)
// turn single P11 fixes off again on the running panel, so the stock
// behaviour can be measured against the fixed one with the same image.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#if __has_include("esphome/core/defines.h")
#include "esphome/core/defines.h"
#endif

namespace espdesktop::redraw {

enum class Source : uint8_t {
  OTHER = 0,   // touch, navigation, anything outside a scope
  METRICS,     // system_metrics -> metric cards
  FOCUS,       // focus.changed -> card highlight
  CATALOGUE,   // catalogue pages -> card labels / availability
  VALUES,      // value.state (volume, mute) -> sliders, mute cards
  CARDS,       // a card refresh asked for by several of the above at once
  CLOCK,       // clock-bar time tick
  WIDGETS,     // widget cards (clocks, weather, performance ...)
  SHEETS,      // full-screen sheets (their tick, building them)
  ICONS,       // app icon refresh
  COUNT,
};

enum class Fix : uint8_t {
  COVER = 0,   // hide the screen under a full-screen sheet
  METRICS,     // metrics refresh only the metric cards
  SLIDERS,     // skip unchanged slider values
  VALUES,      // an unchanged value.state asks for no refresh
  COUNT,
};

// What the display driver reports (MipiRgb::PresentStats, copied by YAML).
struct PresentNumbers {
  uint32_t presented{0};
  uint64_t written_px{0};
  uint64_t copied_px{0};
  uint64_t union_px{0};
  uint64_t copy_us{0};
  uint32_t copy_max_us{0};
  uint32_t copied_max_px{0};
  uint32_t union_max_px{0};
  uint32_t rects_max{0};
};

struct Bindings {
  PresentNumbers (*present_stats)(){nullptr};
  void (*set_max_rects)(size_t count){nullptr};
  size_t (*max_rects)(){nullptr};
};

#if defined(ESPDESKTOP_DEBUG_REMOTE) && defined(USE_LVGL) && defined(USE_WEBSERVER)

void bind(const Bindings &bindings);
// Main loop, after the display exists: adds the LVGL display callback and
// the "redraw" state section. Safe to call every pass.
void register_debug();
void count(Source source);
Source enter(Source source);
void leave(Source previous);
bool fix_enabled(Fix fix);

// Debug hook "focus": replays a focus.changed on the main loop without the
// computer doing anything. `apply` receives the action ids (empty = nothing
// in front). The firmware keeps the last REAL focus message so "restore"
// puts it back.
using FocusApplier = void (*)(std::vector<std::string> ids);
void bind_focus_applier(FocusApplier apply);
void note_real_focus(const std::vector<std::string> &ids);
// HTTP task: "redraw=<name>,<0|1>", "focus=<id>[,<id>..]", "focus=none",
// "focus=restore". Returns false (and an error text) for bad input.
bool debug_command(const std::string &key, const std::string &value, std::string &error);
// Main loop: applies a queued focus replay.
void loop();

class Scope {
 public:
  explicit Scope(Source source) : previous_(enter(source)) {}
  ~Scope() { leave(previous_); }
  Scope(const Scope &) = delete;
  Scope &operator=(const Scope &) = delete;

 private:
  Source previous_;
};

#else

inline void bind(const Bindings &) {}
inline void register_debug() {}
inline void count(Source) {}
inline constexpr bool fix_enabled(Fix) { return true; }
using FocusApplier = void (*)(std::vector<std::string> ids);
inline void bind_focus_applier(FocusApplier) {}
inline void note_real_focus(const std::vector<std::string> &) {}
inline void loop() {}

class Scope {
 public:
  explicit Scope(Source) {}
};

#endif

}  // namespace espdesktop::redraw
