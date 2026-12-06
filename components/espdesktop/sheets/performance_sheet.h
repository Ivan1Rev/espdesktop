#pragma once

// The "This PC" sheet (phase P7, mock-up 09), sheet "performance": the last 60
// seconds of CPU, GPU, memory and network as area graphs, plus disk, download,
// upload and fan in a strip. Opened by the performance widget. Registering it
// asks the companion for the perf feed (auth.accepted feature "info:perf").

namespace espdesktop::sheets {

void register_performance_sheet();

}  // namespace espdesktop::sheets
