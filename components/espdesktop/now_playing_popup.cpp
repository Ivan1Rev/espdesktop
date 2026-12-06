#include "now_playing_popup.h"

// The now-playing sheets are implemented in
// components/espdesktop/sheets/now_playing_sheet.cpp: they are written against
// the sheet framework and compiled with it. (The first version of the pop-up,
// a hand-built sheet of its own, lived in this file until phase P4.) What is
// left here are the do-nothing versions for builds without the feature.

#if defined(ESPDESKTOP_NOW_PLAYING_POPUP) && !defined(ESPDESKTOP_SHEETS)
#error "common/device/now_playing_popup.yaml also needs common/device/sheets.yaml: the Spotify sheet is built on the sheet framework"
#endif

#if !defined(ESPDESKTOP_NOW_PLAYING_POPUP) || !defined(USE_LVGL)

namespace espdesktop::now_playing {
#ifdef USE_LVGL
void popup_bind(const PopupBindings &) {}
#endif
void popup_loop(bool) {}
bool playing() { return false; }
CoverSummary cover_summary() { return {}; }
}  // namespace espdesktop::now_playing

#endif
