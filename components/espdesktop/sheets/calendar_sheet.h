#pragma once

// The calendar sheet (phase P7, mock-up 10), sheet "calendar": a month grid
// that works on the panel alone (previous / next month), dots on days with
// events and the next three events from the companion's calendar feed.
// Opened by the date, clock and analog clock widgets and the "Calendar" tile
// of the tools launcher. Registering it asks the companion for the calendar
// (auth.accepted feature "info:calendar").

namespace espdesktop::sheets {

void register_calendar_sheet();

// Panel setting `calendar_week_start` ("monday" default, "sunday"), bound
// from common/device/sheets.yaml.
void set_calendar_week_starts_monday(bool monday);

}  // namespace espdesktop::sheets
