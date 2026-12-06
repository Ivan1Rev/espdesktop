#pragma once

// Spotify now-playing (fork feature): follows the song the computer's Spotify
// plays and shows it in the "now_playing" sheet (cover as the full-screen
// background with a frosted-glass panel, title, artist / album, a seek bar
// that seeks, lyrics / previous / play-pause / next / like) and in its
// "now_playing_queue" sheet (the "Up next" list) and in its "now_playing_lyrics"
// sheet (time-synced lyrics with a small player strip, phase P5).
//
// The sheets are written against the sheet framework and live with it in
// components/espdesktop/sheets/now_playing_sheet.cpp, so this feature needs
// both packages: common/device/now_playing_popup.yaml (it defines
// ESPDESKTOP_NOW_PLAYING_POPUP and gives the artwork slot and the fonts) and
// common/device/sheets.yaml. Without them every function here does nothing.
// Rules that do not need LVGL are in now_playing_policy.h; data arrives through
// now_playing_state.h from the Companion transport.
//
// The sheet opens when something asks for it: an app card whose option
// app_sheet is "now_playing", the debug endpoint, a later widget, all through
// espdesktop::sheets::open_by_name("now_playing"). It opens by itself on a
// new song only while the panel setting now_playing_auto_open is on.

#include <cstdint>

#include "esphome/core/defines.h"
#ifdef USE_LVGL
#include "esphome/components/lvgl/lvgl_esphome.h"
#endif

namespace esphome::artwork_image {
class ArtworkImage;
}

namespace espdesktop::now_playing {

#ifdef USE_LVGL
// Supplied once from YAML (compiled modules cannot use id()).
struct PopupBindings {
  // font_icon_popup: play, pause, skip-next and skip-previous for the three
  // middle controls. Every other font is a role of the sheet framework.
  const lv_font_t *transport_font{nullptr};
  // font_icon_popup_small: play, pause and skip-next at 26 px for the small
  // player strip of the lyrics view (phase P5).
  const lv_font_t *transport_font_small{nullptr};
  const lv_font_t *title_bold_font{nullptr};  // the title on the bare cover; body font when null
  esphome::artwork_image::ArtworkImage *artwork{nullptr};  // 480 x 480 RGB565, the sheet's background
  bool (*auto_open)(){nullptr};        // panel setting now_playing_auto_open
  void (*playing_changed)(){nullptr};  // playing() changed: the clock bar lays its icons out again
};

void popup_bind(const PopupBindings &bindings);
#endif

// Called from EspDesktopApp::loop. ui_ready is false while the grid scene is
// rebuilding; state is still consumed but widgets are left alone.
void popup_loop(bool ui_ready);

// True while a song is playing on the computer (not paused, not stopped).
bool playing();

// The current song's cover in small, for a now-playing widget or a view's
// header. Read it from the main loop and compare `revision` on every pass
// that draws: the two thumbnail buffers take turns, so a pointer stays good
// until the cover after the next one. Once made, the buffers are never freed.
struct CoverSummary {
  bool available{false};              // the current song's cover is decoded
  const uint8_t *thumbnail{nullptr};  // 120 x 120 RGB565 (28,800 bytes), nullptr without a cover
  bool big_endian{false};             // byte order of the thumbnail's pixels
  uint32_t average_rgb{0};            // 0xRRGGBB of the whole cover
  uint32_t revision{0};               // moves whenever anything above changes
};
CoverSummary cover_summary();

}  // namespace espdesktop::now_playing
