#pragma once

// Saved layouts on the panel (phase P9, mock-up 12). Three sheets, all on the
// green gradient:
//   "layouts"        the list: a glass tile per stored layout with a 3 x 3
//                    thumbnail of page 1, its name and "Active" or "N cards";
//                    tap = switch, hold (0.8 s) = delete; plus button and
//                    "Save current layout as..." open the name chooser.
//                    Up to four layouts show as big tiles (mock-up); five to
//                    eight as compact tiles, all at once (nothing scrolls, so
//                    nothing redraws more than once).
//   "layout_save"    the name chooser without a keyboard: Work, Trading,
//                    Gaming, Chill, Study, Music, Travel, Minimal, "Layout N".
//   "layout_confirm" "Switch to <name>?" (with every page's thumbnail and,
//                    when the live layout is not saved, the line saying so),
//                    "Delete <name>?" and "Replace <name>?".
// The work itself (layouts_api.h) runs on the next loop pass; after a switch
// every sheet closes and home page 1 shows the new layout.
// Opened from the settings sheet's "Layouts" row and the layouts widget.

namespace espdesktop::sheets {

void register_layouts_sheets();

}  // namespace espdesktop::sheets
