#include "redraw_stats.h"

#if defined(ESPDESKTOP_DEBUG_REMOTE) && defined(USE_LVGL) && defined(USE_WEBSERVER)

#include <array>
#include <cstdio>
#include <cstdlib>
#include <mutex>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "debug_remote.h"
#include "lvgl.h"

namespace espdesktop::redraw {
namespace {

constexpr const char *const TAG = "redraw";
constexpr size_t SOURCES = static_cast<size_t>(Source::COUNT);
constexpr size_t FIXES = static_cast<size_t>(Fix::COUNT);
constexpr const char *SOURCE_NAMES[SOURCES] = {"other", "metrics", "focus", "catalogue", "values",
                                               "cards", "clock", "widgets", "sheets", "icons"};
constexpr const char *FIX_NAMES[FIXES] = {"cover", "metrics", "sliders", "values"};

struct State {
  Bindings bindings;
  bool registered{false};
  Source current{Source::OTHER};
  std::array<uint32_t, SOURCES> requests{};
  std::array<uint32_t, SOURCES> areas{};
  std::array<uint64_t, SOURCES> pixels{};
  std::array<bool, FIXES> fixes{true, true, true, true};
  // LVGL frames that drew something, and how long they took.
  uint32_t frames{0};
  uint64_t frame_us{0};
  uint32_t frame_max_us{0};
  uint32_t frame_start{0};
  bool pending{false};
  bool counting{false};
  // Focus replay (debug hook).
  FocusApplier focus_applier{nullptr};
  std::mutex mutex;  // guards the three below (HTTP task <-> main loop)
  bool focus_queued{false};
  std::vector<std::string> focus_ids;
  std::vector<std::string> real_focus;
  std::string last_injected;
  uint32_t injections{0};
};

State &state() {
  static State s;
  return s;
}

void on_display_event(lv_event_t *event) {
  State &s = state();
  switch (lv_event_get_code(event)) {
    case LV_EVENT_INVALIDATE_AREA: {
      const auto *area = static_cast<const lv_area_t *>(lv_event_get_param(event));
      if (!area) break;
      const size_t i = static_cast<size_t>(s.current);
      ++s.areas[i];
      s.pixels[i] += static_cast<uint64_t>(lv_area_get_width(area)) * static_cast<uint64_t>(lv_area_get_height(area));
      s.pending = true;
      break;
    }
    case LV_EVENT_REFR_START:
      s.counting = s.pending;
      s.pending = false;
      s.frame_start = static_cast<uint32_t>(esphome::micros());
      break;
    case LV_EVENT_REFR_READY:
      if (s.counting) {
        const uint32_t took = static_cast<uint32_t>(esphome::micros()) - s.frame_start;
        ++s.frames;
        s.frame_us += took;
        if (took > s.frame_max_us) s.frame_max_us = took;
      }
      s.counting = false;
      break;
    default:
      break;
  }
}

void append(std::string &json, const char *text) { json += text; }

void append_number(std::string &json, const char *key, unsigned long long value, bool comma = true) {
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%s\"%s\":%llu", comma ? "," : "", key, value);
  json += buffer;
}

void append_ids(std::string &json, const std::vector<std::string> &ids) {
  json += "[";
  for (size_t i = 0; i < ids.size(); ++i) {
    if (i) json += ",";
    json += "\"";
    for (char c : ids[i])
      if (c != '"' && c != '\\' && static_cast<unsigned char>(c) >= 0x20) json.push_back(c);
    json += "\"";
  }
  json += "]";
}

void describe_json(std::string &json) {
  State &s = state();
  json += "{";
  append_number(json, "uptime_ms", esphome::millis(), false);
  json += ",\"fixes\":{";
  append_number(json, "rects", s.bindings.max_rects ? s.bindings.max_rects() : 0, false);
  for (size_t i = 0; i < FIXES; ++i) {
    json += ",\"";
    json += FIX_NAMES[i];
    json += s.fixes[i] ? "\":true" : "\":false";
  }
  json += "}";
  append_number(json, "frames", s.frames);
  append_number(json, "render_ms_total", s.frame_us / 1000);
  append_number(json, "render_max_us", s.frame_max_us);
  s.frame_max_us = 0;
  uint64_t total = 0;
  for (uint64_t px : s.pixels) total += px;
  append_number(json, "invalidated_px", total);
  for (const char *group : {"requests", "areas", "px"}) {
    json += ",\"";
    json += group;
    json += "\":{";
    for (size_t i = 0; i < SOURCES; ++i) {
      const unsigned long long value = group[0] == 'r' ? s.requests[i] : group[0] == 'a' ? s.areas[i] : s.pixels[i];
      append_number(json, SOURCE_NAMES[i], value, i != 0);
    }
    json += "}";
  }
  if (s.bindings.present_stats) {
    const PresentNumbers p = s.bindings.present_stats();
    json += ",\"present\":{";
    append_number(json, "presented", p.presented, false);
    append_number(json, "written_px", p.written_px);
    append_number(json, "copied_px", p.copied_px);
    append_number(json, "union_px", p.union_px);
    append_number(json, "copy_ms_total", p.copy_us / 1000);
    append_number(json, "copy_max_us", p.copy_max_us);
    append_number(json, "copied_max_px", p.copied_max_px);
    append_number(json, "union_max_px", p.union_max_px);
    append_number(json, "rects_max", p.rects_max);
    json += "}";
  }
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    json += ",\"focus\":{\"real\":";
    append_ids(json, s.real_focus);
    append_number(json, "injections", s.injections);
    json += ",\"injected\":\"";
    json += s.last_injected;
    json += "\"}";
  }
  json += "}";
}

std::vector<std::string> split_ids(const std::string &value) {
  std::vector<std::string> ids;
  size_t start = 0;
  while (start <= value.size()) {
    const size_t comma = value.find(',', start);
    const std::string id = value.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
    if (!id.empty()) ids.push_back(id);
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
  return ids;
}

bool printable_id(const std::string &id) {
  if (id.empty() || id.size() > 96) return false;
  for (char c : id)
    if (static_cast<unsigned char>(c) < 0x21 || static_cast<unsigned char>(c) > 0x7e || c == '|' || c == '"' ||
        c == '\\')
      return false;
  return true;
}

}  // namespace

void bind(const Bindings &bindings) { state().bindings = bindings; }

void register_debug() {
  State &s = state();
  if (s.registered) return;
  lv_display_t *display = lv_display_get_default();
  if (!display) return;
  s.registered = true;
  lv_display_add_event_cb(display, on_display_event, LV_EVENT_ALL, nullptr);
  debug_remote::register_state_section("redraw", describe_json);
}

void count(Source source) { ++state().requests[static_cast<size_t>(source)]; }

Source enter(Source source) {
  State &s = state();
  const Source previous = s.current;
  s.current = source;
  return previous;
}

void leave(Source previous) { state().current = previous; }

bool fix_enabled(Fix fix) { return state().fixes[static_cast<size_t>(fix)]; }

void bind_focus_applier(FocusApplier apply) { state().focus_applier = apply; }

void note_real_focus(const std::vector<std::string> &ids) {
  State &s = state();
  std::lock_guard<std::mutex> lock(s.mutex);
  s.real_focus = ids;
}

bool debug_command(const std::string &key, const std::string &value, std::string &error) {
  State &s = state();
  if (key == "redraw") {
    const size_t comma = value.find(',');
    const std::string name = value.substr(0, comma);
    const std::string arg = comma == std::string::npos ? std::string() : value.substr(comma + 1);
    if (name == "rects") {
      const int count = std::atoi(arg.c_str());
      if (count < 1 || count > 8 || !s.bindings.set_max_rects) {
        error = "redraw=rects,<1..8>";
        return false;
      }
      s.bindings.set_max_rects(static_cast<size_t>(count));  // read between frames on the loop
      return true;
    }
    for (size_t i = 0; i < FIXES; ++i) {
      if (name != FIX_NAMES[i]) continue;
      if (arg != "0" && arg != "1") break;
      s.fixes[i] = arg == "1";
      return true;
    }
    error = "redraw=<rects|cover|metrics|sliders|values>,<value>";
    return false;
  }
  if (key == "focus") {
    std::lock_guard<std::mutex> lock(s.mutex);
    if (value == "restore") {
      s.focus_ids = s.real_focus;
    } else if (value == "none") {
      s.focus_ids.clear();
    } else {
      auto ids = split_ids(value);
      if (ids.empty() || ids.size() > 8) {
        error = "focus=<id>[,<id>..] | none | restore";
        return false;
      }
      for (const auto &id : ids) {
        if (!printable_id(id)) {
          error = "focus ids must be printable ASCII";
          return false;
        }
      }
      s.focus_ids = std::move(ids);
    }
    s.last_injected = value;
    s.focus_queued = true;
    return true;
  }
  error = "unknown redraw command";
  return false;
}

void loop() {
  State &s = state();
  std::vector<std::string> ids;
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.focus_queued) return;
    s.focus_queued = false;
    ids = s.focus_ids;
    ++s.injections;
  }
  if (s.focus_applier) {
    ESP_LOGI(TAG, "Replaying focus.changed (%u ids)", static_cast<unsigned>(ids.size()));
    s.focus_applier(std::move(ids));
  }
}

}  // namespace espdesktop::redraw

#endif
