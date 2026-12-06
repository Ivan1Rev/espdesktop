#pragma once

// The settings sheet (phase P8, mock-up 11) and its "Top bar" child sheet.
//
// "settings": brightness (slider + "Match my computer screen"), warm light
// (slider + "Follow computer night light"), and a list with "Top bar" (opens
// "top_bar") and "Layouts" (opens "layouts" once a later phase registers that
// sheet; the row is hidden until then). Opened by the settings widget and by
// a downward swipe from the clock bar (panel setting
// screen_pull_down_settings).
//
// Every value is written the way the web editor writes it: panel settings
// through EspDesktopApp::edit_panel_scalar, the brightness through
// edit_manual_brightness (which also switches the brightness mode to manual).
// Compiled modules cannot use id(), so common/device/sheets.yaml binds those.
// Sliders show their value live while dragged (at most five times a second)
// and save once when the finger lifts; toggles save at once.

#include <cstdint>

#include "esphome/components/espdesktop/panel_settings_generated.h"

namespace espdesktop::sheets {

struct SettingsBindings {
  // EspDesktopApp::edit_panel_scalar(setting, value).
  void (*save_scalar)(espdesktop::panel_settings::ScalarSetting setting, const char *value){nullptr};
  // The state of the switch entity that shows a switch setting (false for
  // settings it does not know).
  bool (*switch_on)(espdesktop::panel_settings::ScalarSetting setting){nullptr};
  // EspDesktopApp::edit_manual_brightness(percent / 100).
  void (*save_manual_brightness)(uint32_t percent){nullptr};
};

void bind_settings(const SettingsBindings &bindings);

void register_settings_sheets();

}  // namespace espdesktop::sheets
