#pragma once

// Warm light and "follow the computer" (fork add-on, phase P8): the glue
// around display_follow_logic.h. Main loop only.
//
//   - The panel settings display_warmth, display_warmth_follow and
//     display_brightness_follow reach this module through set_*(), called by
//     their bind_panel_scalar publishers (common/addon/backlight_schedule.yaml).
//   - loop() (from EspDesktopApp::loop) follows the `display` info feed, tints
//     the screen through the RGB driver's warm filter (only on displays that
//     have it: components/mipi_rgb/warm_filter.h) and asks the backlight to
//     apply itself again when the followed brightness moves.
//   - backlight_apply_brightness asks brightness_override() for the followed
//     level before it uses the manual / day-night level.
//   - The settings sheet previews slider values while a finger drags them
//     (nothing is saved until the finger lifts).
// Debug builds: "display" in GET /api/v1/debug/state and
// POST /api/v1/debug/info display=<brightness>,<night 0|1>,<warmth> | live.

#include <cstdint>

#include "display_follow_logic.h"

namespace espdesktop::display_follow {

struct Bindings {
  // Runs the backlight_apply_brightness script.
  void (*apply_brightness)(){nullptr};
  // Sets the backlight to `fraction` (0.1..1) at once without saving anything
  // (the settings sheet's brightness slider while it is dragged).
  void (*preview_brightness)(float fraction){nullptr};
};

// Called once at boot. Registers the panel as a consumer of the `display`
// info feed (the companion then sends it).
void bind(const Bindings &bindings);

void set_manual_warmth(uint32_t value);
void set_follow_warmth(bool on);
void set_follow_brightness(bool on);
uint32_t manual_warmth();
bool follow_warmth();
bool follow_brightness();

void loop(uint32_t now_ms);

// True when this display can tint (the RGB panel driver with two frame
// buffers); elsewhere the warm-light setting is kept but does nothing.
bool warmth_supported();
// The tint on screen now (0..100).
uint32_t current_warmth();

// For backlight_apply_brightness: true, with the percent in `percent`, while
// the panel follows the computer's brightness.
bool brightness_override(float &percent);
bool brightness_following();
uint32_t followed_brightness();

// The settings sheet's sliders while dragged. preview_warmth(NO_VALUE) ends
// the warmth preview. preview_brightness() sets the backlight directly.
void preview_warmth(uint32_t value);
void preview_brightness(uint32_t percent);

// Debug builds: replace the feed with "b,n,w" (see parse_override) or go back
// to the live feed with "live". Any thread; applied on the next loop pass.
// False when the text is malformed.
bool debug_override(const char *text);

}  // namespace espdesktop::display_follow
