#pragma once

// Info feed (fork add-on, phase P3): the firmware side around info_state.h.
// Main loop only, except register_consumer() (boot) and the feature list the
// companion HTTP task reads (info_state.h consumer_mask(), atomic).
//
//   - store(): the one Store (in PSRAM when there is some).
//   - loop(): forgets what must not outlive the companion session; called from
//     EspDesktopApp::loop on every pass (cheap).
//   - request(kind, verb, arg): action.invoke "info.<kind>.<verb>[.<arg>]" to
//     the companion; false when it is not connected or the id is malformed.
//   - epoch_now(): the panel's Unix time, 0 before NTP.
//   - weather_stale(): the weather slot is older than 2 hours.
// Debug builds: "info" in GET /api/v1/debug/state (per kind: have, consumer,
// generation, revision, age_s).

#include <cstdint>

#include "info_state.h"

namespace espdesktop::info {

Store &store();
void loop(uint32_t now_ms);
bool request(Kind kind, const char *verb, const char *argument = nullptr);
uint32_t epoch_now();
bool weather_stale();

// Debug builds (POST /api/v1/debug/info weather=...): 0 back to normal,
// 1 forget the weather (as after a fresh boot), 2 treat it as older than 2
// hours. Applied on the next main-loop pass; any thread.
void debug_weather(int what);

}  // namespace espdesktop::info
