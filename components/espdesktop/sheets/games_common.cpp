#include "games_common.h"

#include <array>

#include "esphome/core/log.h"
#include "esphome/components/espdesktop/debug_remote.h"

#ifdef USE_ESP32
#include <esp_random.h>
#include <nvs.h>
#endif

namespace espdesktop::sheets::games {
namespace {

constexpr const char *const TAG = "games";
constexpr const char *const NVS_NAMESPACE = "espdesktop_game";
constexpr const char *const KEYS[] = {"merge_best", "snake_best", "pairs_best"};
constexpr int32_t SWIPE_MIN_PX = 24;
constexpr int32_t TAP_SLOP_PX = 12;

struct Bests {
  std::array<uint32_t, static_cast<size_t>(BestKey::COUNT)> values{};
  bool loaded{false};
};

Bests &bests() {
  static Bests instance;
  return instance;
}

GameFonts &fonts_store() {
  static GameFonts instance;
  return instance;
}

void load(Bests &b) {
  if (b.loaded) return;
  b.loaded = true;
#ifdef USE_ESP32
  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) return;  // nothing stored yet
  for (size_t i = 0; i < b.values.size(); ++i) {
    uint32_t value = 0;
    if (nvs_get_u32(handle, KEYS[i], &value) == ESP_OK) b.values[i] = value;
  }
  nvs_close(handle);
#endif
}

// One press on a board at a time (one finger; the debug pointer and the
// touch screen do not press together).
struct Press {
  uint32_t swipes{0};  // since boot (debug state)
  uint32_t taps{0};
  lv_obj_t *obj{nullptr};
  lv_point_t start{};
  bool armed{false};
  bool swiped{false};
};

Press &press() {
  static Press instance;
  return instance;
}

struct BoardHandlers {
  SwipeHandler on_swipe{nullptr};
  PointHandler on_tap{nullptr};
};

void on_board_event(lv_event_t *event) {
  lv_obj_t *obj = lv_event_get_current_target_obj(event);
  auto *handlers = static_cast<BoardHandlers *>(lv_event_get_user_data(event));
  if (!obj || !handlers) return;
  Press &p = press();
  lv_indev_t *indev = lv_indev_active();
  switch (lv_event_get_code(event)) {
    case LV_EVENT_PRESSED:
      p.obj = obj;
      p.armed = accepts_press();
      p.swiped = false;
      if (indev) lv_indev_get_point(indev, &p.start);
      break;
    case LV_EVENT_PRESSING: {
      if (p.obj != obj || !p.armed || p.swiped || !indev) break;
      lv_point_t now{};
      lv_indev_get_point(indev, &now);
      const Swipe s = classify_swipe(now.x - p.start.x, now.y - p.start.y, SWIPE_MIN_PX);
      if (s == Swipe::NONE) break;
      p.swiped = true;
      ++p.swipes;
      if (handlers->on_swipe) handlers->on_swipe(s);
      break;
    }
    case LV_EVENT_RELEASED: {
      if (p.obj != obj) break;
      const bool pending = p.armed && !p.swiped && accepts_press();
      p.obj = nullptr;
      p.armed = false;
      if (!pending || !indev) break;
      lv_point_t end{};
      lv_indev_get_point(indev, &end);
      const int32_t dx = end.x - p.start.x, dy = end.y - p.start.y;
      // A quick flick can end before LVGL reported it moving: judge it from
      // where it ended.
      const Swipe s = classify_swipe(dx, dy, SWIPE_MIN_PX);
      if (s != Swipe::NONE) {
        ++p.swipes;
        if (handlers->on_swipe) handlers->on_swipe(s);
        break;
      }
      if (dx > TAP_SLOP_PX || dx < -TAP_SLOP_PX || dy > TAP_SLOP_PX || dy < -TAP_SLOP_PX) break;
      ++p.taps;
      if (handlers->on_tap) handlers->on_tap(end.x, end.y);
      break;
    }
    case LV_EVENT_PRESS_LOST:
      if (p.obj == obj) {
        p.obj = nullptr;
        p.armed = false;
      }
      break;
    case LV_EVENT_DELETE:
      if (p.obj == obj) {
        p.obj = nullptr;
        p.armed = false;
      }
      delete handlers;
      break;
    default:
      break;
  }
}

struct DebugEntry {
  const char *name{nullptr};
  void (*describe)(std::string &json){nullptr};
};

std::array<DebugEntry, 4> &debug_entries() {
  static std::array<DebugEntry, 4> instance{};
  return instance;
}

void describe_games(std::string &json) {
  json += "{\"swipes\":" + std::to_string(press().swipes) + ",\"taps\":" + std::to_string(press().taps);
  bool first = false;
  for (const DebugEntry &e : debug_entries()) {
    if (!e.name) continue;
    if (!first) json += ',';
    first = false;
    json += '"';
    json += e.name;
    json += "\":";
    e.describe(json);
  }
  json += '}';
}

}  // namespace

void register_debug(const char *name, void (*describe)(std::string &json)) {
  if (!name || !describe) return;
  bool any = false;
  for (DebugEntry &e : debug_entries()) {
    if (e.name) {
      any = true;
      continue;
    }
    e = {name, describe};
    if (!any) debug_remote::register_state_section("games", describe_games);
    return;
  }
}

void bind_fonts(const GameFonts &fonts) { fonts_store() = fonts; }

const GameFonts &game_fonts() { return fonts_store(); }

uint32_t best(BestKey key) {
  Bests &b = bests();
  load(b);
  const size_t i = static_cast<size_t>(key);
  return i < b.values.size() ? b.values[i] : 0;
}

void store_best(BestKey key, uint32_t value) {
  Bests &b = bests();
  load(b);
  const size_t i = static_cast<size_t>(key);
  if (i >= b.values.size() || b.values[i] == value) return;
  b.values[i] = value;
#ifdef USE_ESP32
  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
    ESP_LOGW(TAG, "Could not open NVS for the best score");
    return;
  }
  const bool ok = nvs_set_u32(handle, KEYS[i], value) == ESP_OK && nvs_commit(handle) == ESP_OK;
  nvs_close(handle);
  if (!ok) ESP_LOGW(TAG, "Could not save the best score");
  else ESP_LOGD(TAG, "Best %s = %u", KEYS[i], static_cast<unsigned>(value));
#endif
}

bool reset_bests() {
  Bests &b = bests();
  load(b);
  b.values.fill(0);
#ifdef USE_ESP32
  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
    ESP_LOGW(TAG, "Could not open NVS to reset the best scores");
    return false;
  }
  bool ok = true;
  for (const char *key : KEYS) {
    const esp_err_t err = nvs_erase_key(handle, key);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) ok = false;
  }
  ok = nvs_commit(handle) == ESP_OK && ok;
  nvs_close(handle);
  if (!ok) ESP_LOGW(TAG, "Could not reset the best scores");
  else ESP_LOGI(TAG, "Best scores reset");
  return ok;
#else
  return true;
#endif
}

uint32_t random32() {
#ifdef USE_ESP32
  return esp_random();
#else
  return 4;  // chosen by fair dice roll
#endif
}

void bind_swipes(lv_obj_t *obj, SwipeHandler on_swipe, PointHandler on_tap) {
  if (!obj) return;
  auto *handlers = new BoardHandlers{on_swipe, on_tap};
  lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_GESTURE_BUBBLE);
  lv_obj_add_event_cb(obj, on_board_event, LV_EVENT_PRESSED, handlers);
  lv_obj_add_event_cb(obj, on_board_event, LV_EVENT_PRESSING, handlers);
  lv_obj_add_event_cb(obj, on_board_event, LV_EVENT_RELEASED, handlers);
  lv_obj_add_event_cb(obj, on_board_event, LV_EVENT_PRESS_LOST, handlers);
  lv_obj_add_event_cb(obj, on_board_event, LV_EVENT_DELETE, handlers);
  claim_swipes(obj);
}

}  // namespace espdesktop::sheets::games
