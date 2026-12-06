#pragma once

// Info feed (fork add-on, V2 spec D3, phase P3): the latest data the Linux
// companion sends about the computer and the world, one slot per kind.
//
// Six optional companion -> panel messages (product/v2/companion_capabilities.json,
// fixtures in compatibility/fixtures/companion_protocol_v4.json): info.weather,
// info.calendar, info.claude_usage, info.perf, info.trading, info.display. The
// companion sends a kind only when the panel lists `info:<kind>` in
// auth.accepted.features; a kind is listed when a screen of this firmware
// registered itself as its consumer (register_consumer(), at boot).
//
// Flow: companion.cpp decodes a message on its HTTP task, converts it with
// info_feed_parse.h into the plain struct of its kind and defers the store
// write to the main loop. Widgets and sheets read the store on the main loop
// and redraw when the slot's `revision` differs from the one they drew.
//
// Rules (host tested in tests/firmware/info_state_test.cpp):
//   - `revision` counts the messages this panel accepted for the kind (never 0
//     once data arrived); it is the "dirty" test for screens. `generation` is
//     the companion's own counter, kept for the debug state only and dropped
//     when the session ends (the contract asks for that).
//   - Session ended: perf and display describe the computer right now and are
//     forgotten at once; calendar, Claude usage and trading are forgotten 5
//     minutes later (a short reconnect keeps them); the weather keeps its last
//     value and only becomes "stale".
//   - Weather is stale when its `updated` time is more than 2 hours old (by the
//     panel's clock; by the time it arrived while the panel has no clock).
//   - Perf is unknown when no sample arrived for 10 s.
//
// No LVGL and no ESPHome here.

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace espdesktop::info {

enum class Kind : uint8_t { WEATHER, CALENDAR, CLAUDE_USAGE, PERF, TRADING, DISPLAY };
inline constexpr size_t KIND_COUNT = 6;

inline const char *kind_name(Kind kind) {
  switch (kind) {
    case Kind::WEATHER: return "weather";
    case Kind::CALENDAR: return "calendar";
    case Kind::CLAUDE_USAGE: return "claude_usage";
    case Kind::PERF: return "perf";
    case Kind::TRADING: return "trading";
    case Kind::DISPLAY: return "display";
  }
  return "weather";
}

inline bool kind_from_name(const std::string &name, Kind &out) {
  for (size_t i = 0; i < KIND_COUNT; ++i) {
    const Kind kind = static_cast<Kind>(i);
    if (name == kind_name(kind)) {
      out = kind;
      return true;
    }
  }
  return false;
}

inline constexpr uint32_t DISCONNECT_FORGET_MS = 5u * 60u * 1000u;
inline constexpr uint32_t WEATHER_STALE_SECONDS = 2u * 60u * 60u;
inline constexpr uint32_t PERF_SILENCE_MS = 10u * 1000u;
// A panel->companion request id: info.<kind>.<verb>[.<arg>], at most 96 bytes.
inline constexpr size_t MAX_ACTION_ID_BYTES = 96;

// ---------------------------------------------------------------------------
// Consumers -> auth.accepted.features
// ---------------------------------------------------------------------------

// One bit per kind. Written at boot on the main loop, read by the companion
// HTTP task when it answers auth.request.
inline std::atomic<uint32_t> &consumer_mask() {
  static std::atomic<uint32_t> mask{0};
  return mask;
}

// A screen of this firmware can show `kind`: the panel asks the companion for
// it. Call once at boot (sheet / widget registration).
inline void register_consumer(Kind kind) { consumer_mask().fetch_or(1u << static_cast<uint32_t>(kind)); }

inline bool has_consumer(Kind kind) { return (consumer_mask().load() >> static_cast<uint32_t>(kind)) & 1u; }

inline constexpr const char *FEATURE_PREFIX = "info:";
// auth.accepted.features allows at most 16 entries of 1..32 bytes.
inline constexpr size_t MAX_FEATURES = 16;
inline constexpr size_t MAX_FEATURE_BYTES = 32;

// Appends `"info:<kind>"` entries (JSON strings, comma separated, after
// `existing` entries already in the array) for every registered kind, without
// passing the protocol's limits. Returns the number appended.
inline size_t append_feature_entries(std::string &json_array_body, size_t existing, uint32_t mask) {
  size_t added = 0;
  for (size_t i = 0; i < KIND_COUNT; ++i) {
    if (!((mask >> i) & 1u)) continue;
    if (existing + added >= MAX_FEATURES) break;
    const std::string feature = std::string(FEATURE_PREFIX) + kind_name(static_cast<Kind>(i));
    if (feature.size() > MAX_FEATURE_BYTES) continue;
    if (existing + added > 0) json_array_body += ",";
    json_array_body += "\"" + feature + "\"";
    ++added;
  }
  return added;
}

// "info.weather.refresh", "info.trading.symbol.2". Empty when a part is not of
// the contract's form (verb: [a-z][a-z0-9_]{0,23}; argument: [A-Za-z0-9_-]{1,32}).
inline std::string action_id(Kind kind, const char *verb, const char *argument = nullptr) {
  auto verb_ok = [](const char *text) {
    if (!text || !*text || !(text[0] >= 'a' && text[0] <= 'z')) return false;
    size_t n = 0;
    for (const char *c = text; *c; ++c, ++n) {
      if (n >= 24) return false;
      if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_')) return false;
    }
    return true;
  };
  auto argument_ok = [](const char *text) {
    if (!text || !*text) return false;
    size_t n = 0;
    for (const char *c = text; *c; ++c, ++n) {
      if (n >= 32) return false;
      if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_' ||
            *c == '-'))
        return false;
    }
    return true;
  };
  if (!verb_ok(verb)) return {};
  std::string id = std::string("info.") + kind_name(kind) + "." + verb;
  if (argument) {
    if (!argument_ok(argument)) return {};
    id += ".";
    id += argument;
  }
  return id.size() <= MAX_ACTION_ID_BYTES ? id : std::string();
}

// ---------------------------------------------------------------------------
// The data of each kind (plain, fixed size; texts are cut to the contract's
// byte limits on a character boundary)
// ---------------------------------------------------------------------------

template <size_t N> struct Text {
  char text[N + 1]{};
  const char *c_str() const { return text; }
  bool empty() const { return text[0] == '\0'; }
  // Copies at most N bytes without splitting a UTF-8 character; control
  // characters become spaces.
  void set(const std::string &value) {
    size_t n = value.size() < N ? value.size() : N;
    while (n > 0 && n < value.size() && (static_cast<unsigned char>(value[n]) & 0xC0) == 0x80) --n;
    for (size_t i = 0; i < n; ++i) {
      const unsigned char c = static_cast<unsigned char>(value[i]);
      text[i] = c < 0x20 || c == 0x7F ? ' ' : static_cast<char>(c);
    }
    text[n] = '\0';
  }
};

// A whole number in -150..150 (temperatures), from a validated double.
inline int16_t whole_temperature(double value) {
  if (!std::isfinite(value)) return 0;
  double rounded = std::floor(value + 0.5);
  if (rounded < -150) rounded = -150;
  if (rounded > 150) rounded = 150;
  return static_cast<int16_t>(rounded);
}

inline constexpr int8_t NO_RAIN = -1;

struct WeatherDay {
  int8_t offset{0};  // -1 yesterday, 0 today, 1 tomorrow
  int16_t high{0};
  int16_t low{0};
  uint8_t code{0};
  int8_t rain{NO_RAIN};  // percent, NO_RAIN when unknown
};

struct WeatherHour {
  uint32_t time{0};
  uint8_t hour{0};
  int16_t temp{0};
  uint8_t code{0};
  bool is_day{true};
};

struct Weather {
  uint32_t updated{0};
  Text<48> location{};
  char unit{'C'};
  int16_t temp{0};
  int16_t feels_like{0};
  uint8_t code{0};
  bool is_day{true};
  // Indexed by offset + 1: yesterday, today, tomorrow. `have_day` says which
  // ones arrived.
  std::array<WeatherDay, 3> days{};
  std::array<bool, 3> have_day{};
  std::array<WeatherHour, 6> hours{};
  uint8_t hour_count{0};

  const WeatherDay *day(int offset) const {
    if (offset < -1 || offset > 1 || !have_day[offset + 1]) return nullptr;
    return &days[offset + 1];
  }
};

struct CalendarEvent {
  Text<64> title{};
  uint32_t date{0};
  uint32_t start{0};
  uint32_t end{0};
  bool has_end{false};
  bool all_day{false};
  uint8_t color{0};
};

struct Calendar {
  uint32_t updated{0};
  uint32_t today{0};
  uint32_t month{0};
  uint32_t event_days{0};  // bit d-1 set: day d of `month` has an event
  std::array<CalendarEvent, 6> events{};
  uint8_t event_count{0};
  int8_t calendars{-1};  // calendars set up on the computer, 0..8; -1 = not sent (older companion)
};

inline constexpr uint8_t NO_PERCENT = 0xFF;

struct ClaudeUsage {
  uint32_t updated{0};
  uint8_t session_percent{NO_PERCENT};
  uint32_t session_resets_at{0};
  uint8_t week_percent{NO_PERCENT};
  uint32_t week_resets_at{0};
  Text<24> model_week_label{};
  uint8_t model_week_percent{NO_PERCENT};
  uint32_t model_week_resets_at{0};
};

inline constexpr uint32_t NO_VALUE = 0xFFFFFFFFu;

struct Perf {
  uint32_t cpu_percent{NO_VALUE};
  uint32_t cpu_temp{NO_VALUE};
  Text<32> cpu_name{};
  uint32_t gpu_percent{NO_VALUE};
  uint32_t gpu_temp{NO_VALUE};
  uint32_t gpu_mem_used_mb{NO_VALUE};
  uint32_t gpu_mem_total_mb{NO_VALUE};
  Text<32> gpu_name{};
  uint32_t mem_used_mb{NO_VALUE};
  uint32_t mem_total_mb{NO_VALUE};
  uint32_t net_down_kbps{NO_VALUE};
  uint32_t net_up_kbps{NO_VALUE};
  uint32_t fan_rpm{NO_VALUE};
  uint32_t disk_percent{NO_VALUE};
};

struct TradingSymbol {
  Text<24> id{};
  Text<12> label{};
};

struct Candle {
  float o{0}, h{0}, l{0}, c{0};
};

struct Trading {
  uint32_t updated{0};
  std::array<TradingSymbol, 12> symbols{};
  uint8_t symbol_count{0};
  uint8_t selected{0};
  std::array<Text<8>, 8> timeframes{};
  uint8_t timeframe_count{0};
  uint8_t timeframe{0};
  Text<24> timeframe_name{};
  Text<48> name{};
  Text<24> price{};
  Text<24> change{};
  Text<16> change_percent{};
  bool up{false};
  std::array<Candle, 40> candles{};
  uint8_t candle_count{0};
};

struct Display {
  uint32_t brightness{NO_VALUE};
  int8_t night_light_active{-1};  // -1 unknown, 0 off, 1 on
  uint32_t night_light_kelvin{NO_VALUE};
  uint32_t night_light_warmth{NO_VALUE};
};

// ---------------------------------------------------------------------------
// The store
// ---------------------------------------------------------------------------

template <typename T> struct Slot {
  T data{};
  bool have{false};
  uint32_t generation{0};   // the companion's counter (0 after the session ended)
  uint32_t revision{0};     // accepted messages on this panel, 0 = never
  uint32_t received_ms{0};  // millis() when the last one arrived
};

struct SlotSummary {
  bool have{false};
  uint32_t generation{0};
  uint32_t revision{0};
  uint32_t received_ms{0};
};

class Store {
 public:
  Slot<Weather> weather;
  Slot<Calendar> calendar;
  Slot<ClaudeUsage> claude_usage;
  Slot<Perf> perf;
  Slot<Trading> trading;
  Slot<Display> display;

  // Overloads for info_feed_parse.h's dispatch().
  void set(const Weather &value, uint32_t generation, uint32_t now_ms) { set_weather(value, generation, now_ms); }
  void set(const Calendar &value, uint32_t generation, uint32_t now_ms) { set_calendar(value, generation, now_ms); }
  void set(const ClaudeUsage &value, uint32_t generation, uint32_t now_ms) {
    set_claude_usage(value, generation, now_ms);
  }
  void set(const Perf &value, uint32_t generation, uint32_t now_ms) { set_perf(value, generation, now_ms); }
  void set(const Trading &value, uint32_t generation, uint32_t now_ms) { set_trading(value, generation, now_ms); }
  void set(const Display &value, uint32_t generation, uint32_t now_ms) { set_display(value, generation, now_ms); }
  void set_weather(const Weather &value, uint32_t generation, uint32_t now_ms) {
    weather.data = value;
    accept(weather, generation, now_ms);
  }
  void set_calendar(const Calendar &value, uint32_t generation, uint32_t now_ms) {
    calendar.data = value;
    accept(calendar, generation, now_ms);
  }
  void set_claude_usage(const ClaudeUsage &value, uint32_t generation, uint32_t now_ms) {
    claude_usage.data = value;
    accept(claude_usage, generation, now_ms);
  }
  void set_perf(const Perf &value, uint32_t generation, uint32_t now_ms) {
    perf.data = value;
    accept(perf, generation, now_ms);
  }
  void set_trading(const Trading &value, uint32_t generation, uint32_t now_ms) {
    trading.data = value;
    accept(trading, generation, now_ms);
  }
  void set_display(const Display &value, uint32_t generation, uint32_t now_ms) {
    display.data = value;
    accept(display, generation, now_ms);
  }

  // Debug hooks (info_feed.cpp): drop the weather / count a change so the
  // screens draw again.
  void forget_weather() { forget(weather); }
  void touch_weather() {
    if (++weather.revision == 0) weather.revision = 1;
  }

  // Called on every main-loop pass (cheap): follows the companion session and
  // forgets what must not outlive it.
  void tick(uint32_t now_ms, bool connected) {
    if (connected) {
      disconnected_ = false;
    } else if (!disconnected_) {
      disconnected_ = true;
      disconnected_at_ms_ = now_ms;
      weather.generation = calendar.generation = claude_usage.generation = 0;
      trading.generation = 0;
      forget(perf);
      forget(display);
    } else if (now_ms - disconnected_at_ms_ >= DISCONNECT_FORGET_MS) {
      forget(calendar);
      forget(claude_usage);
      forget(trading);
    }
    if (perf.have && now_ms - perf.received_ms >= PERF_SILENCE_MS) forget(perf);
  }

  // `epoch_now`: the panel's Unix time, 0 when it has none yet.
  bool weather_stale(uint32_t now_ms, uint32_t epoch_now) const {
    if (!weather.have) return false;
    if (epoch_now != 0 && weather.data.updated != 0) {
      if (epoch_now <= weather.data.updated) return false;
      return epoch_now - weather.data.updated > WEATHER_STALE_SECONDS;
    }
    return now_ms - weather.received_ms > WEATHER_STALE_SECONDS * 1000u;
  }

  SlotSummary summary(Kind kind) const {
    switch (kind) {
      case Kind::WEATHER: return summarize(weather);
      case Kind::CALENDAR: return summarize(calendar);
      case Kind::CLAUDE_USAGE: return summarize(claude_usage);
      case Kind::PERF: return summarize(perf);
      case Kind::TRADING: return summarize(trading);
      case Kind::DISPLAY: return summarize(display);
    }
    return {};
  }

  // `"weather":{"have":true,"generation":7,"revision":3,"age_s":12}` for every
  // kind (age -1 without data), the body of the debug state's "info" section.
  void describe_json(std::string &json, uint32_t now_ms) const {
    json += "{";
    for (size_t i = 0; i < KIND_COUNT; ++i) {
      const Kind kind = static_cast<Kind>(i);
      const SlotSummary s = summary(kind);
      if (i) json += ",";
      json += "\"";
      json += kind_name(kind);
      json += "\":{\"have\":";
      json += s.have ? "true" : "false";
      json += ",\"consumer\":";
      json += has_consumer(kind) ? "true" : "false";
      json += ",\"generation\":" + std::to_string(s.generation);
      json += ",\"revision\":" + std::to_string(s.revision);
      json += ",\"age_s\":" + (s.have ? std::to_string((now_ms - s.received_ms) / 1000u) : std::string("-1"));
      json += "}";
    }
    json += ",\"connected\":";
    json += disconnected_ ? "false" : "true";
    json += "}";
  }

 private:
  template <typename T> static void accept(Slot<T> &slot, uint32_t generation, uint32_t now_ms) {
    slot.have = true;
    slot.generation = generation;
    if (++slot.revision == 0) slot.revision = 1;
    slot.received_ms = now_ms;
  }
  template <typename T> static void forget(Slot<T> &slot) {
    if (!slot.have) return;
    slot.data = T{};
    slot.have = false;
    slot.generation = 0;
    // A change too: screens redraw their "no data" state.
    if (++slot.revision == 0) slot.revision = 1;
  }
  template <typename T> static SlotSummary summarize(const Slot<T> &slot) {
    return {slot.have, slot.generation, slot.revision, slot.received_ms};
  }

  bool disconnected_{true};
  uint32_t disconnected_at_ms_{0};
};

}  // namespace espdesktop::info
