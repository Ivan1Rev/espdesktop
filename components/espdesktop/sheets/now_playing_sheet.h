#pragma once

// The Spotify sheets: "now_playing" (the player: cover as the background,
// frosted panel, seek bar, controls) and "now_playing_queue" (Up next), plus
// the service behind them (declared in
// components/espdesktop/now_playing_popup.h). In a build without the Spotify
// package (ESPDESKTOP_NOW_PLAYING_POPUP) registering does nothing.

namespace espdesktop::now_playing {

// Called by the sheet host when it registers the built-in sheets.
void register_now_playing_sheets();

}  // namespace espdesktop::now_playing
