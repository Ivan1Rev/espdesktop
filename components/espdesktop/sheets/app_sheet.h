#pragma once

// The default app pop-up (phase P6, mock-up 16), sheet "app": opened by a tap
// on an app card whose option app_sheet is "default" (open_app_sheet() in
// sheets_api.h). The app's picture, name and whether it is in front on the
// computer; glass tiles for the first shortcuts of its shortcut page, "Bring
// to front" and, when the companion offers it, "Close window".

namespace espdesktop::sheets {

void register_app_sheet();

// "app_<slot>" (debug / tests): opens the sheet for that home slot through the
// opener the card code installed, without sending anything. False for any
// other name or when no opener is installed.
bool open_app_sheet_by_slot_name(const char *name);

}  // namespace espdesktop::sheets
