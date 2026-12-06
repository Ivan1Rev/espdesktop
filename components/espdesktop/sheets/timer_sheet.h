#pragma once

// The timer / stopwatch sheet. Behaviour: timer_logic.h. Both keep running
// while the sheet is closed and while the display sleeps; when the countdown
// reaches zero the sheet opens by itself with "Time's up" (it wakes the idle
// screensaver, never the night schedule or a display that is off).

namespace espdesktop::sheets {

void register_timer_sheet();

}  // namespace espdesktop::sheets
