// Host tests for the info feed (phase P3): the parsers of the six info.*
// messages (contract examples, a real message, hostile input), the store's
// session / staleness rules, the auth.accepted feature list, the request ids,
// and the weather wording / icons / formatting.

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>

#include <ArduinoJson.h>

#include "info_feed_parse.h"
#include "info_state.h"
#include "weather_logic.h"

using namespace espdesktop;

static int failures = 0;

#define CHECK(condition)                                                \
  do {                                                                  \
    if (!(condition)) {                                                 \
      std::cerr << __FILE__ << ":" << __LINE__ << ": " #condition "\n"; \
      ++failures;                                                       \
    }                                                                   \
  } while (false)

// Runs one wire message through the generated decoder and the info parser.
// Returns the parse result; a message the decoder refuses counts as REJECTED
// (companion.cpp never sees it), JSON that does not parse as REJECTED too.
struct Received {
  info::ParseResult result{info::ParseResult::REJECTED};
  info::Store store;
};

static info::ParseResult feed(const std::string &wire, info::Store &store, uint32_t now_ms = 1000) {
  ArduinoJson::JsonDocument document;
  if (deserializeJson(document, wire)) return info::ParseResult::REJECTED;
  const auto decoded = companion_protocol::decode(document.as<ArduinoJson::JsonObjectConst>(),
                                                  companion_protocol::Direction::MAC_TO_PANEL,
                                                  companion_protocol::SessionState::CONNECTED);
  if (!decoded) return info::ParseResult::REJECTED;
  return info::dispatch(*decoded, [&store, now_ms](uint32_t generation, auto data) {
    store.set(*data, generation, now_ms);
  });
}

static const char *WEATHER_EXAMPLE =
    R"({"protocol":4,"type":"info.weather","generation":7,"updated":1796207580,"location":"London","unit":"C","temp":24,"feelsLike":25,"code":0,"isDay":true,"days":[{"offset":-1,"high":25,"low":17,"code":2,"rain":0},{"offset":0,"high":26,"low":18,"code":0,"rain":0},{"offset":1,"high":23,"low":17,"code":61,"rain":60}],"hours":[{"time":1796205600,"hour":14,"temp":24,"code":0,"isDay":true},{"time":1796212800,"hour":16,"temp":26,"code":0,"isDay":true},{"time":1796220000,"hour":18,"temp":24,"code":2,"isDay":false},{"time":1796227200,"hour":20,"temp":21,"code":3,"isDay":false},{"time":1796234400,"hour":22,"temp":20,"code":3,"isDay":false},{"time":1796241600,"hour":0,"temp":19,"code":0,"isDay":false}]})";

static const char *WEATHER_REAL =
    R"({"protocol":4,"type":"info.weather","generation":1,"updated":1796225774,"location":"London","unit":"C","temp":27,"feelsLike":29,"code":0,"isDay":false,"days":[{"offset":-1,"high":31,"low":24,"code":0,"rain":0},{"offset":0,"high":30,"low":24,"code":0,"rain":0},{"offset":1,"high":30,"low":25,"code":0,"rain":0}],"hours":[{"time":1796223600,"hour":19,"temp":27,"code":0,"isDay":false},{"time":1796230800,"hour":21,"temp":26,"code":0,"isDay":false},{"time":1796238000,"hour":23,"temp":26,"code":0,"isDay":false},{"time":1796245200,"hour":1,"temp":25,"code":0,"isDay":false},{"time":1796252400,"hour":3,"temp":25,"code":0,"isDay":false},{"time":1796259600,"hour":5,"temp":25,"code":0,"isDay":false}]})";

static const char *CALENDAR_EXAMPLE =
    R"({"protocol":4,"type":"info.calendar","generation":7,"updated":1796207580,"today":20261202,"month":202612,"eventDays":[2,3,9,14,18,25],"events":[{"title":"Dentist","date":20261202,"start":1796214600,"end":1796217300,"allDay":false,"color":0},{"title":"Gym","date":20261202,"start":1796223600,"end":1796227200,"allDay":false,"color":1},{"title":"Market open notes","date":20261203,"start":1796304600,"allDay":false,"color":2}]})";

static const char *CLAUDE_EXAMPLE =
    R"({"protocol":4,"type":"info.claude_usage","generation":7,"updated":1796207580,"sessionPercent":42,"sessionResetsAt":1796215620,"weekPercent":68,"weekResetsAt":1796533200,"modelWeekLabel":"Fable","modelWeekPercent":81,"modelWeekResetsAt":1796533200})";

static const char *PERF_EXAMPLE =
    R"({"protocol":4,"type":"info.perf","generation":7,"cpuPercent":37,"cpuTemp":61,"cpuName":"Ryzen 5 5600X","gpuPercent":52,"gpuTemp":71,"gpuMemUsedMb":6246,"gpuMemTotalMb":12288,"gpuName":"RTX 3060","memUsedMb":11469,"memTotalMb":31994,"netDownKBps":12698,"netUpKBps":819,"fanRpm":1180,"diskPercent":64})";

static const char *TRADING_EXAMPLE =
    R"({"protocol":4,"type":"info.trading","generation":7,"updated":1796207580,"symbols":[{"id":"XAUUSD","label":"XAUUSD"},{"id":"SPY","label":"SPY"}],"selected":1,"timeframes":["15m","1H","4H","1D","1W"],"timeframe":1,"timeframeName":"1 hour","name":"Gold","price":"4,218.60","change":"+31.40","changePercent":"+0.75%","up":true,"candles":[{"o":4187.2,"h":4188.3,"l":4186.1,"c":4187.7},{"o":-1.5,"h":4190.5,"l":-4185.1,"c":4187.0}]})";

static const char *DISPLAY_EXAMPLE =
    R"({"protocol":4,"type":"info.display","generation":7,"brightness":72,"nightLightActive":true,"nightLightKelvin":4900,"nightLightWarmth":40})";

static std::string replace(std::string text, const std::string &from, const std::string &to) {
  const size_t at = text.find(from);
  if (at == std::string::npos) {
    std::cerr << "test bug: '" << from << "' not found\n";
    ++failures;
    return text;
  }
  return text.replace(at, from.size(), to);
}

static void test_contract_examples() {
  info::Store store;
  CHECK(feed(WEATHER_EXAMPLE, store, 5000) == info::ParseResult::OK);
  const auto &w = store.weather;
  CHECK(w.have && w.generation == 7 && w.revision == 1 && w.received_ms == 5000);
  CHECK(std::strcmp(w.data.location.c_str(), "London") == 0);
  CHECK(w.data.unit == 'C' && w.data.temp == 24 && w.data.feels_like == 25 && w.data.code == 0 && w.data.is_day);
  CHECK(w.data.updated == 1796207580u);
  CHECK(w.data.day(-1) && w.data.day(-1)->high == 25 && w.data.day(-1)->low == 17 && w.data.day(-1)->code == 2);
  CHECK(w.data.day(0) && w.data.day(0)->high == 26 && w.data.day(0)->rain == 0);
  CHECK(w.data.day(1) && w.data.day(1)->code == 61 && w.data.day(1)->rain == 60);
  CHECK(w.data.day(2) == nullptr && w.data.day(-2) == nullptr);
  CHECK(w.data.hour_count == 6 && w.data.hours[0].hour == 14 && w.data.hours[5].hour == 0);
  CHECK(w.data.hours[2].is_day == false && w.data.hours[3].temp == 21);

  CHECK(feed(WEATHER_REAL, store, 6000) == info::ParseResult::OK);
  CHECK(store.weather.revision == 2 && store.weather.generation == 1 && store.weather.data.temp == 27);
  CHECK(!store.weather.data.is_day);

  CHECK(feed(CALENDAR_EXAMPLE, store) == info::ParseResult::OK);
  CHECK(store.calendar.have && store.calendar.data.event_count == 3 && store.calendar.data.month == 202612);
  CHECK(store.calendar.data.event_days == ((1u << 1) | (1u << 2) | (1u << 8) | (1u << 13) | (1u << 17) | (1u << 24)));
  CHECK(store.calendar.data.events[0].has_end && !store.calendar.data.events[2].has_end);
  CHECK(std::strcmp(store.calendar.data.events[2].title.c_str(), "Market open notes") == 0);

  CHECK(feed(CLAUDE_EXAMPLE, store) == info::ParseResult::OK);
  CHECK(store.claude_usage.data.session_percent == 42 && store.claude_usage.data.model_week_percent == 81);
  CHECK(std::strcmp(store.claude_usage.data.model_week_label.c_str(), "Fable") == 0);

  CHECK(feed(PERF_EXAMPLE, store) == info::ParseResult::OK);
  CHECK(store.perf.data.cpu_percent == 37 && store.perf.data.gpu_mem_total_mb == 12288);
  CHECK(std::strcmp(store.perf.data.gpu_name.c_str(), "RTX 3060") == 0);
  // A perf message with nothing readable is valid.
  CHECK(feed(R"({"protocol":4,"type":"info.perf","generation":8})", store) == info::ParseResult::OK);
  CHECK(store.perf.data.cpu_percent == info::NO_VALUE && store.perf.data.cpu_name.empty());

  CHECK(feed(TRADING_EXAMPLE, store) == info::ParseResult::OK);
  CHECK(store.trading.data.symbol_count == 2 && store.trading.data.selected == 1);
  CHECK(store.trading.data.timeframe_count == 5 && store.trading.data.candle_count == 2);
  CHECK(store.trading.data.candles[1].o < 0 && store.trading.data.up);

  CHECK(feed(DISPLAY_EXAMPLE, store) == info::ParseResult::OK);
  CHECK(store.display.data.brightness == 72 && store.display.data.night_light_active == 1);
  CHECK(feed(R"({"protocol":4,"type":"info.display","generation":9})", store) == info::ParseResult::OK);
  CHECK(store.display.data.night_light_active == -1 && store.display.data.brightness == info::NO_VALUE);

  // Other messages are not info messages.
  CHECK(feed(R"({"protocol":4,"type":"session.lock","locked":true})", store) != info::ParseResult::OK);
}

static void test_hostile_input() {
  info::Store store;
  const std::string w = WEATHER_EXAMPLE;
  // Truncated JSON.
  CHECK(feed(w.substr(0, w.size() / 2), store) == info::ParseResult::REJECTED);
  CHECK(feed("", store) == info::ParseResult::REJECTED);
  CHECK(feed("{", store) == info::ParseResult::REJECTED);
  // Wrong types.
  CHECK(feed(replace(w, "\"temp\":24", "\"temp\":\"24\""), store) == info::ParseResult::REJECTED);
  CHECK(feed(replace(w, "\"isDay\":true", "\"isDay\":1"), store) == info::ParseResult::REJECTED);
  CHECK(feed(replace(w, "\"days\":[", "\"days\":{\"x\":["), store) == info::ParseResult::REJECTED);
  CHECK(feed(replace(w, "\"location\":\"London\"", "\"location\":null"), store) == info::ParseResult::REJECTED);
  // Missing fields.
  CHECK(feed(replace(w, "\"location\":\"London\",", ""), store) == info::ParseResult::REJECTED);
  CHECK(feed(replace(w, "\"generation\":7,", ""), store) == info::ParseResult::REJECTED);
  // Out of range / oversized.
  CHECK(feed(replace(w, "\"temp\":24", "\"temp\":151"), store) == info::ParseResult::REJECTED);
  CHECK(feed(replace(w, "\"code\":0,\"isDay\":true,\"days\"", "\"code\":100,\"isDay\":true,\"days\""), store) ==
        info::ParseResult::REJECTED);
  CHECK(feed(replace(w, "\"location\":\"London\"", "\"location\":\"" + std::string(49, 'x') + "\""), store) ==
        info::ParseResult::REJECTED);
  CHECK(feed(replace(w, "\"unit\":\"C\"", "\"unit\":\"K\""), store) == info::ParseResult::REJECTED);
  CHECK(feed(replace(w, "\"generation\":7", "\"generation\":0"), store) == info::ParseResult::REJECTED);
  // Four days (the schema allows three).
  CHECK(feed(replace(w, "\"days\":[", "\"days\":[{\"offset\":0,\"high\":1,\"low\":0,\"code\":0},"), store) ==
        info::ParseResult::REJECTED);
  // What only the parser can catch: a day offset that is not whole, a day twice.
  CHECK(feed(replace(w, "\"offset\":-1", "\"offset\":-0.5"), store) == info::ParseResult::REJECTED);
  CHECK(feed(replace(w, "\"offset\":-1", "\"offset\":0"), store) == info::ParseResult::REJECTED);
  // Nothing of the above reached the store.
  CHECK(!store.weather.have && store.weather.revision == 0);
  // A partial forecast is still accepted (guards, not demands).
  CHECK(feed(replace(w, "{\"offset\":-1,\"high\":25,\"low\":17,\"code\":2,\"rain\":0},", ""), store) ==
        info::ParseResult::OK);
  CHECK(store.weather.have && store.weather.data.day(-1) == nullptr && store.weather.data.day(0) != nullptr);
  // Temperatures that are not whole numbers are rounded.
  CHECK(feed(replace(w, "\"temp\":24", "\"temp\":23.6"), store) == info::ParseResult::OK);
  CHECK(store.weather.data.temp == 24);
  CHECK(feed(replace(w, "\"temp\":24", "\"temp\":-3.5"), store) == info::ParseResult::OK);
  CHECK(store.weather.data.temp == -3);

  // Calendar: a selected index outside the list, a bad month.
  const std::string c = CALENDAR_EXAMPLE;
  CHECK(feed(replace(c, "\"month\":202612", "\"month\":202613"), store) == info::ParseResult::REJECTED);
  CHECK(feed(replace(c, "\"today\":20261202", "\"today\":20261200"), store) == info::ParseResult::REJECTED);
  CHECK(feed(replace(c, "\"eventDays\":[2,", "\"eventDays\":[32,"), store) == info::ParseResult::REJECTED);
  CHECK(!store.calendar.have);
  // Calendar: optional number of calendars (C2). Absent = -1, 0..8 kept.
  CHECK(feed(c, store) == info::ParseResult::OK);
  CHECK(store.calendar.data.calendars == -1);
  CHECK(feed(replace(c, "\"month\":202612", "\"month\":202612,\"calendars\":0"), store) == info::ParseResult::OK);
  CHECK(store.calendar.data.calendars == 0);
  CHECK(feed(replace(c, "\"month\":202612", "\"month\":202612,\"calendars\":3"), store) == info::ParseResult::OK);
  CHECK(store.calendar.data.calendars == 3);
  CHECK(feed(replace(c, "\"month\":202612", "\"month\":202612,\"calendars\":9"), store) ==
        info::ParseResult::REJECTED);
  // Trading: selected / timeframe out of the lists.
  const std::string t = TRADING_EXAMPLE;
  CHECK(feed(replace(t, "\"selected\":1", "\"selected\":2"), store) == info::ParseResult::REJECTED);
  CHECK(feed(replace(t, "\"timeframe\":1", "\"timeframe\":5"), store) == info::ParseResult::REJECTED);
  CHECK(feed(replace(t, "\"o\":4187.2", "\"o\":\"x\""), store) == info::ParseResult::REJECTED);
  CHECK(!store.trading.have);
  // Display / perf / usage ranges.
  CHECK(feed(replace(DISPLAY_EXAMPLE, "\"brightness\":72", "\"brightness\":101"), store) ==
        info::ParseResult::REJECTED);
  CHECK(feed(replace(PERF_EXAMPLE, "\"cpuPercent\":37", "\"cpuPercent\":-1"), store) == info::ParseResult::REJECTED);
  CHECK(feed(replace(CLAUDE_EXAMPLE, "\"weekPercent\":68", "\"weekPercent\":true"), store) ==
        info::ParseResult::REJECTED);
  // A control character in a text is replaced, not passed on.
  info::Text<8> text;
  text.set(std::string("a\x01" "b"));
  CHECK(std::strcmp(text.c_str(), "a b") == 0);
  // Cut on a character boundary: "ab" + 3-byte "€" into 4 bytes keeps "ab".
  text.set("ab\xE2\x82\xAC\xE2\x82\xAC");
  info::Text<4> four;
  four.set("ab\xE2\x82\xAC");
  CHECK(std::strcmp(four.c_str(), "ab") == 0);
}

static void test_store_rules() {
  info::Store store;
  // Boot: no companion yet.
  store.tick(0, false);
  CHECK(!store.weather.have);
  store.tick(10, true);
  CHECK(feed(WEATHER_EXAMPLE, store, 100) == info::ParseResult::OK);
  CHECK(feed(PERF_EXAMPLE, store, 100) == info::ParseResult::OK);
  CHECK(feed(DISPLAY_EXAMPLE, store, 100) == info::ParseResult::OK);
  CHECK(feed(CALENDAR_EXAMPLE, store, 100) == info::ParseResult::OK);
  CHECK(feed(TRADING_EXAMPLE, store, 100) == info::ParseResult::OK);
  CHECK(feed(CLAUDE_EXAMPLE, store, 100) == info::ParseResult::OK);
  // Perf goes unknown after 10 s without a sample.
  store.tick(9000, true);
  CHECK(store.perf.have);
  store.tick(10100, true);
  CHECK(!store.perf.have && store.perf.revision == 2);
  CHECK(feed(PERF_EXAMPLE, store, 10200) == info::ParseResult::OK);
  // Session ends: perf and display at once, generations dropped, the rest kept.
  const uint32_t weather_revision = store.weather.revision;
  store.tick(20000, false);
  CHECK(!store.perf.have && !store.display.have);
  CHECK(store.weather.have && store.weather.generation == 0 && store.weather.revision == weather_revision);
  CHECK(store.calendar.have && store.trading.have && store.claude_usage.have);
  store.tick(20000 + info::DISCONNECT_FORGET_MS - 1, false);
  CHECK(store.calendar.have);
  // A reconnect within 5 minutes keeps them.
  store.tick(20000 + 1000, true);
  store.tick(20000 + info::DISCONNECT_FORGET_MS + 10, true);
  CHECK(store.calendar.have);
  // 5 minutes after the next disconnect they are gone; the weather stays.
  store.tick(400000, false);
  store.tick(400000 + info::DISCONNECT_FORGET_MS, false);
  CHECK(!store.calendar.have && !store.trading.have && !store.claude_usage.have);
  CHECK(store.weather.have);
  // millis() wraps: still measured as a difference.
  info::Store wrap;
  wrap.tick(0xFFFFF000u, true);
  CHECK(feed(PERF_EXAMPLE, wrap, 0xFFFFF000u) == info::ParseResult::OK);
  wrap.tick(0x00000100u, true);
  CHECK(wrap.perf.have);

  // Weather staleness: by the panel's clock when it has one.
  info::Store s;
  CHECK(feed(WEATHER_EXAMPLE, s, 1000) == info::ParseResult::OK);
  const uint32_t updated = s.weather.data.updated;
  CHECK(!s.weather_stale(1000, updated + 60));
  CHECK(!s.weather_stale(1000, updated + info::WEATHER_STALE_SECONDS));
  CHECK(s.weather_stale(1000, updated + info::WEATHER_STALE_SECONDS + 1));
  CHECK(!s.weather_stale(1000, updated - 3600));  // panel clock behind: not stale
  // Without a clock: by the time it arrived.
  CHECK(!s.weather_stale(1000 + info::WEATHER_STALE_SECONDS * 1000u, 0));
  CHECK(s.weather_stale(1001 + info::WEATHER_STALE_SECONDS * 1000u, 0));
  info::Store empty;
  CHECK(!empty.weather_stale(0, updated));

  // The debug section.
  std::string json;
  s.describe_json(json, 3000);
  CHECK(json.find("\"weather\":{\"have\":true") != std::string::npos);
  CHECK(json.find("\"age_s\":2") != std::string::npos);
  CHECK(json.find("\"perf\":{\"have\":false") != std::string::npos);
  CHECK(json.find("\"age_s\":-1") != std::string::npos);
}

static void test_features_and_requests() {
  std::string body;
  CHECK(info::append_feature_entries(body, 0, 0) == 0 && body.empty());
  CHECK(info::append_feature_entries(body, 0, 1u << static_cast<int>(info::Kind::WEATHER)) == 1);
  CHECK(body == "\"info:weather\"");
  body = "\"now_playing_popup\",\"now_playing_lyrics\"";
  CHECK(info::append_feature_entries(body, 2, 0x3F) == 6);
  CHECK(body ==
        "\"now_playing_popup\",\"now_playing_lyrics\",\"info:weather\",\"info:calendar\",\"info:claude_usage\","
        "\"info:perf\",\"info:trading\",\"info:display\"");
  // Never more than 16 entries in all.
  body = "x";
  CHECK(info::append_feature_entries(body, 15, 0x3F) == 1);
  CHECK(info::append_feature_entries(body, 16, 0x3F) == 0);
  // The registry.
  CHECK(!info::has_consumer(info::Kind::WEATHER));
  info::register_consumer(info::Kind::WEATHER);
  CHECK(info::has_consumer(info::Kind::WEATHER) && !info::has_consumer(info::Kind::PERF));
  CHECK(info::consumer_mask().load() == 1u);

  CHECK(info::action_id(info::Kind::WEATHER, "refresh") == "info.weather.refresh");
  CHECK(info::action_id(info::Kind::TRADING, "symbol", "2") == "info.trading.symbol.2");
  CHECK(info::action_id(info::Kind::CALENDAR, "month", "202701") == "info.calendar.month.202701");
  CHECK(info::action_id(info::Kind::CLAUDE_USAGE, "refresh") == "info.claude_usage.refresh");
  CHECK(info::action_id(info::Kind::WEATHER, "Refresh").empty());
  CHECK(info::action_id(info::Kind::WEATHER, "").empty());
  CHECK(info::action_id(info::Kind::WEATHER, "re.fresh").empty());
  CHECK(info::action_id(info::Kind::TRADING, "symbol", "").empty());
  CHECK(info::action_id(info::Kind::TRADING, "symbol", "a.b").empty());
  CHECK(info::action_id(info::Kind::TRADING, "symbol", std::string(33, 'a').c_str()).empty());
  CHECK(!info::action_id(info::Kind::TRADING, "symbol", std::string(32, 'a').c_str()).empty());
  info::Kind kind{};
  CHECK(info::kind_from_name("claude_usage", kind) && kind == info::Kind::CLAUDE_USAGE);
  CHECK(!info::kind_from_name("stocks", kind));
}

static void test_weather_wording() {
  using namespace espdesktop::weather;
  CHECK(std::strcmp(look(0, true).text, "Sunny") == 0 && look(0, true).sun && look(0, true).icon == ICON_SUNNY);
  CHECK(std::strcmp(look(0, false).text, "Clear") == 0 && !look(0, false).sun && look(0, false).icon == ICON_NIGHT);
  CHECK(std::strcmp(look(1, true).text, "Mostly sunny") == 0 && look(1, false).icon == ICON_NIGHT_PARTLY_CLOUDY);
  CHECK(std::strcmp(look(2, true).text, "Partly cloudy") == 0 && look(2, true).icon == ICON_PARTLY_CLOUDY);
  CHECK(std::strcmp(look(3, false).text, "Cloudy") == 0);
  CHECK(std::strcmp(look(45, true).text, "Fog") == 0 && std::strcmp(look(48, true).text, "Fog") == 0);
  CHECK(std::strcmp(look(53, true).text, "Drizzle") == 0);
  CHECK(std::strcmp(look(61, true).text, "Light rain") == 0 && std::strcmp(look(63, true).text, "Rain") == 0);
  CHECK(std::strcmp(look(65, true).text, "Heavy rain") == 0 && look(65, true).icon == ICON_POURING);
  CHECK(std::strcmp(look(71, true).text, "Light snow") == 0 && std::strcmp(look(77, true).text, "Snow") == 0);
  CHECK(std::strcmp(look(81, true).text, "Showers") == 0);
  CHECK(std::strcmp(look(85, true).text, "Snow showers") == 0);
  CHECK(std::strcmp(look(95, true).text, "Thunderstorm") == 0 && std::strcmp(look(99, false).text, "Thunderstorm") == 0);
  CHECK(std::strcmp(look(42, true).text, "") == 0 && look(42, true).icon == ICON_CLOUDY);

  info::Store store;
  CHECK(feed(WEATHER_EXAMPLE, store) == info::ParseResult::OK);
  const info::Weather &w = store.weather.data;
  CHECK(summary_line(w) == "Sunny \xC2\xB7 26\xC2\xB0 / 18\xC2\xB0");
  CHECK(range_line(w) == "26\xC2\xB0 / 18\xC2\xB0");
  CHECK(feels_line(w) == "Sunny \xC2\xB7 feels like 25\xC2\xB0");
  CHECK(degrees(-3) == "-3\xC2\xB0" && unit_suffix('F') == "\xC2\xB0" "F" && unit_suffix('C') == "\xC2\xB0" "C");
  CHECK(rain_line(60) == "Rain 60%" && rain_line(info::NO_RAIN).empty());
  CHECK(hour_label(0, 14, false) == "Now" && hour_label(1, 16, false) == "16:00" && hour_label(5, 0, false) == "00:00");
  CHECK(hour_label(1, 16, true) == "4 PM" && hour_label(2, 0, true) == "12 AM" && hour_label(3, 12, true) == "12 PM");
  CHECK(std::string(day_label(-1)) == "Yesterday" && std::string(day_label_caps(1)) == "TOMORROW");
  CHECK(age_text(3 * 3600 + 5) == "3 h old" && age_text(3 * 86400) == "3 d old" && age_text(600) == "10 min old");
  CHECK(stale_hint(w, true, 7200) == "2 h old");
  CHECK(stale_hint(w, false, 0) == "Sunny \xC2\xB7 26\xC2\xB0 / 18\xC2\xB0 \xC2\xB7 old");

  {
    const auto live = wide_lines(w, false, 0);
    CHECK(live.size() == 2 && live[0] == summary_line(w) && live[1] == "26\xC2\xB0 / 18\xC2\xB0");
    const auto old = wide_lines(w, true, 3 * 3600);
    CHECK(old.size() == 3 && old[0] == summary_line(w) + " \xC2\xB7 3 h old" &&
          old[1] == "26\xC2\xB0 / 18\xC2\xB0 \xC2\xB7 3 h old" && old[2] == "3 h old");
    CHECK(wide_lines(w, true, 0).back() == "Old data");
  }
  CHECK(widget_layout(136, 136) == WidgetLayout::COMPACT);
  CHECK(widget_layout(306, 136) == WidgetLayout::WIDE);
  CHECK(widget_layout(306, 290) == WidgetLayout::LARGE);
  CHECK(widget_layout(136, 290) == WidgetLayout::COMPACT);
  CHECK(widget_layout(150, 90) == WidgetLayout::COMPACT);  // too narrow for the wide block
  CHECK(shown_state(false, true) == Shown::NO_DATA && shown_state(true, true) == Shown::STALE &&
        shown_state(true, false) == Shown::LIVE);
}

int main() {
  test_contract_examples();
  test_hostile_input();
  test_store_rules();
  test_features_and_requests();
  test_weather_wording();
  if (failures) {
    std::cerr << failures << " failure(s)\n";
    return 1;
  }
  std::cout << "info_state_test: OK\n";
  return 0;
}
