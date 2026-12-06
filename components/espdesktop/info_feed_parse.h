#pragma once

// Info feed (phase P3): the decoded info.* messages (companion_protocol_generated.h
// already checked types, ranges, lengths and item counts) turned into the plain
// structs of info_state.h. These add the checks the schema cannot express and
// drop the whole message on any doubt ("drop on error", like now_playing):
//   - weather: day offsets are whole numbers -1 / 0 / 1, each at most once;
//     every temperature is finite; at most 3 days and 6 hours;
//   - calendar: event days 1..31; dates and months well formed;
//   - trading: `selected` / `timeframe` inside their lists (0 with an empty list);
//     prices finite;
//   - display: nothing beyond the schema.
// Host tested by tests/firmware/info_state_test.cpp with the contract's example
// messages and hostile input.

#include <cmath>
#include <cstdint>
#include <memory>
#include <variant>

#include "companion_protocol_generated.h"
#include "info_state.h"

namespace espdesktop::info {

inline bool whole_in(double value, double low, double high) {
  return std::isfinite(value) && value >= low && value <= high && std::floor(value) == value;
}

inline bool convert(const companion_protocol::InfoWeather &in, Weather &out) {
  out = Weather{};
  if (in.days.size() > 3 || in.hours.size() > 6) return false;
  if (in.unit != "C" && in.unit != "F") return false;
  if (!std::isfinite(in.temp) || !std::isfinite(in.feelsLike) || in.code > 99) return false;
  out.updated = in.updated;
  out.location.set(in.location);
  out.unit = in.unit[0];
  out.temp = whole_temperature(in.temp);
  out.feels_like = whole_temperature(in.feelsLike);
  out.code = static_cast<uint8_t>(in.code);
  out.is_day = in.isDay;
  for (const auto &day : in.days) {
    if (!whole_in(day.offset, -1, 1)) return false;
    const int index = static_cast<int>(day.offset) + 1;
    if (out.have_day[index]) return false;
    if (!std::isfinite(day.high) || !std::isfinite(day.low) || day.code > 99) return false;
    if (day.rain && *day.rain > 100) return false;
    WeatherDay &d = out.days[index];
    d.offset = static_cast<int8_t>(index - 1);
    d.high = whole_temperature(day.high);
    d.low = whole_temperature(day.low);
    d.code = static_cast<uint8_t>(day.code);
    d.rain = day.rain ? static_cast<int8_t>(*day.rain) : NO_RAIN;
    out.have_day[index] = true;
  }
  for (const auto &hour : in.hours) {
    if (hour.hour > 23 || hour.code > 99 || !std::isfinite(hour.temp)) return false;
    WeatherHour &h = out.hours[out.hour_count++];
    h.time = hour.time;
    h.hour = static_cast<uint8_t>(hour.hour);
    h.temp = whole_temperature(hour.temp);
    h.code = static_cast<uint8_t>(hour.code);
    h.is_day = hour.isDay;
  }
  return true;
}

inline bool valid_date(uint32_t yyyymmdd) {
  const uint32_t month = (yyyymmdd / 100) % 100, day = yyyymmdd % 100;
  return yyyymmdd >= 19700101 && yyyymmdd <= 99991231 && month >= 1 && month <= 12 && day >= 1 && day <= 31;
}

inline bool convert(const companion_protocol::InfoCalendar &in, Calendar &out) {
  out = Calendar{};
  if (!valid_date(in.today)) return false;
  const uint32_t month = in.month % 100;
  if (in.month < 197001 || in.month > 999912 || month < 1 || month > 12) return false;
  if (in.eventDays.size() > 31 || in.events.size() > out.events.size()) return false;
  out.updated = in.updated;
  out.today = in.today;
  out.month = in.month;
  if (in.calendars) {
    if (*in.calendars > 8) return false;
    out.calendars = static_cast<int8_t>(*in.calendars);
  }
  for (uint32_t day : in.eventDays) {
    if (day < 1 || day > 31) return false;
    out.event_days |= 1u << (day - 1);
  }
  for (const auto &event : in.events) {
    if (!valid_date(event.date) || event.color > 7 || event.title.empty()) return false;
    CalendarEvent &e = out.events[out.event_count++];
    e.title.set(event.title);
    e.date = event.date;
    e.start = event.start;
    e.has_end = event.end.has_value();
    e.end = event.end.value_or(0);
    e.all_day = event.allDay;
    e.color = static_cast<uint8_t>(event.color);
  }
  return true;
}

inline uint8_t percent_or_none(const std::optional<uint32_t> &value) {
  return value && *value <= 100 ? static_cast<uint8_t>(*value) : NO_PERCENT;
}

inline bool convert(const companion_protocol::InfoClaudeUsage &in, ClaudeUsage &out) {
  out = ClaudeUsage{};
  for (const auto *p : {&in.sessionPercent, &in.weekPercent, &in.modelWeekPercent})
    if (p->has_value() && **p > 100) return false;
  out.updated = in.updated;
  out.session_percent = percent_or_none(in.sessionPercent);
  out.session_resets_at = in.sessionResetsAt.value_or(0);
  out.week_percent = percent_or_none(in.weekPercent);
  out.week_resets_at = in.weekResetsAt.value_or(0);
  if (in.modelWeekLabel) out.model_week_label.set(*in.modelWeekLabel);
  out.model_week_percent = percent_or_none(in.modelWeekPercent);
  out.model_week_resets_at = in.modelWeekResetsAt.value_or(0);
  return true;
}

inline bool convert(const companion_protocol::InfoPerf &in, Perf &out) {
  out = Perf{};
  auto take = [](const std::optional<uint32_t> &value, uint32_t limit, uint32_t &slot) {
    if (!value) return true;
    if (*value > limit) return false;
    slot = *value;
    return true;
  };
  if (!take(in.cpuPercent, 100, out.cpu_percent) || !take(in.cpuTemp, 150, out.cpu_temp) ||
      !take(in.gpuPercent, 100, out.gpu_percent) || !take(in.gpuTemp, 150, out.gpu_temp) ||
      !take(in.gpuMemUsedMb, 1048576, out.gpu_mem_used_mb) || !take(in.gpuMemTotalMb, 1048576, out.gpu_mem_total_mb) ||
      !take(in.memUsedMb, 16777216, out.mem_used_mb) || !take(in.memTotalMb, 16777216, out.mem_total_mb) ||
      !take(in.netDownKBps, 100000000, out.net_down_kbps) || !take(in.netUpKBps, 100000000, out.net_up_kbps) ||
      !take(in.fanRpm, 100000, out.fan_rpm) || !take(in.diskPercent, 100, out.disk_percent))
    return false;
  if (in.cpuName) out.cpu_name.set(*in.cpuName);
  if (in.gpuName) out.gpu_name.set(*in.gpuName);
  return true;
}

inline bool convert(const companion_protocol::InfoTrading &in, Trading &out) {
  out = Trading{};
  if (in.symbols.size() > out.symbols.size() || in.timeframes.size() > out.timeframes.size() ||
      in.candles.size() > out.candles.size())
    return false;
  if (in.symbols.empty() ? in.selected != 0 : in.selected >= in.symbols.size()) return false;
  if (in.timeframes.empty() ? in.timeframe != 0 : in.timeframe >= in.timeframes.size()) return false;
  out.updated = in.updated;
  for (const auto &symbol : in.symbols) {
    TradingSymbol &s = out.symbols[out.symbol_count++];
    s.id.set(symbol.id);
    s.label.set(symbol.label);
  }
  out.selected = static_cast<uint8_t>(in.selected);
  for (const auto &timeframe : in.timeframes) out.timeframes[out.timeframe_count++].set(timeframe);
  out.timeframe = static_cast<uint8_t>(in.timeframe);
  if (in.timeframeName) out.timeframe_name.set(*in.timeframeName);
  out.name.set(in.name);
  out.price.set(in.price);
  out.change.set(in.change);
  out.change_percent.set(in.changePercent);
  out.up = in.up;
  for (const auto &candle : in.candles) {
    if (!std::isfinite(candle.o) || !std::isfinite(candle.h) || !std::isfinite(candle.l) || !std::isfinite(candle.c))
      return false;
    Candle &c = out.candles[out.candle_count++];
    c.o = static_cast<float>(candle.o);
    c.h = static_cast<float>(candle.h);
    c.l = static_cast<float>(candle.l);
    c.c = static_cast<float>(candle.c);
  }
  return true;
}

inline bool convert(const companion_protocol::InfoDisplay &in, Display &out) {
  out = Display{};
  if (in.brightness) {
    if (*in.brightness > 100) return false;
    out.brightness = *in.brightness;
  }
  if (in.nightLightActive) out.night_light_active = *in.nightLightActive ? 1 : 0;
  if (in.nightLightKelvin) {
    if (*in.nightLightKelvin < 1000 || *in.nightLightKelvin > 25000) return false;
    out.night_light_kelvin = *in.nightLightKelvin;
  }
  if (in.nightLightWarmth) {
    if (*in.nightLightWarmth > 100) return false;
    out.night_light_warmth = *in.nightLightWarmth;
  }
  return true;
}

// Result of dispatch(): NOT_INFO for every other message type.
enum class ParseResult : uint8_t { NOT_INFO, OK, REJECTED };

template <typename Out, typename In, typename Sink> ParseResult take(const In &in, Sink &sink) {
  // On the heap: a trading message is 1.3 KB and the caller is a task with a
  // small stack. The sink usually moves the pointer into a deferred call.
  auto out = std::make_shared<Out>();
  if (!out || in.generation == 0 || !convert(in, *out)) return ParseResult::REJECTED;
  sink(in.generation, std::shared_ptr<const Out>(std::move(out)));
  return ParseResult::OK;
}

// Converts an info.* message and hands it to `sink(generation, shared_ptr<const
// T>)` (a generic lambda: T is Weather, Calendar, ClaudeUsage, Perf, Trading or
// Display). The sink is not called for a rejected message.
template <typename Sink> ParseResult dispatch(const companion_protocol::Message &message, Sink &&sink) {
  if (const auto *m = std::get_if<companion_protocol::InfoWeather>(&message)) return take<Weather>(*m, sink);
  if (const auto *m = std::get_if<companion_protocol::InfoCalendar>(&message)) return take<Calendar>(*m, sink);
  if (const auto *m = std::get_if<companion_protocol::InfoClaudeUsage>(&message)) return take<ClaudeUsage>(*m, sink);
  if (const auto *m = std::get_if<companion_protocol::InfoPerf>(&message)) return take<Perf>(*m, sink);
  if (const auto *m = std::get_if<companion_protocol::InfoTrading>(&message)) return take<Trading>(*m, sink);
  if (const auto *m = std::get_if<companion_protocol::InfoDisplay>(&message)) return take<Display>(*m, sink);
  return ParseResult::NOT_INFO;
}

}  // namespace espdesktop::info
