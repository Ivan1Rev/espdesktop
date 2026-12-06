#pragma once

// The weather sheet (phase P3, mock-up 08): the info feed's weather
// (components/espdesktop/info_state.h) for the place set in the companion.
// Opened by the weather widget. Registering it also asks the companion for the
// weather (auth.accepted feature "info:weather").

namespace espdesktop::sheets {

void register_weather_sheet();

}  // namespace espdesktop::sheets
