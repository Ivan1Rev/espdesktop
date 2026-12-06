#pragma once

// The Claude usage sheet (phase P6, mock-up 07): the info feed's
// `claude_usage` kind (components/espdesktop/info_state.h). Opened by an app
// card with app_sheet=claude_usage. Registering it asks the companion for the
// usage (feature "info:claude_usage").

namespace espdesktop::sheets {

void register_claude_usage_sheet();

}  // namespace espdesktop::sheets
