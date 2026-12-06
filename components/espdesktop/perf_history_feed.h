#pragma once

// Performance history (fork add-on, phase P7): the one History of this panel
// and the loop that fills it (rules in perf_history.h). Main loop only.
//
//   - history(): what the performance widget and sheet draw from.
//   - loop(): called from info::loop() on every main-loop pass (cheap: it reads
//     the stock system_metrics generation and the store's perf revision and
//     copies data only when one changed).
// Debug builds: "perf" in GET /api/v1/debug/state (count, revision, the newest
// values, whether the network value is the download rate).

#include <cstdint>

#include "perf_history.h"

namespace espdesktop::perf_history {

const History &history();
void loop(uint32_t now_ms);

}  // namespace espdesktop::perf_history
