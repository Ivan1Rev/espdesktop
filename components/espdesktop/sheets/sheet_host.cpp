// The sheet host: registry, the one sheet on screen, the shared modal slot,
// tap guards, the left-edge back swipe, ticks and the debug description.
// Behaviour lives in sheet_logic.h (host tested); this file applies it to
// LVGL and to the firmware's services.

#include "sheet.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <string>

#include "app_sheet.h"
#include "calculator_sheet.h"
#include "calendar_sheet.h"
#include "game_scores_sheet.h"
#include "layouts_sheet.h"
#include "merge_sheet.h"
#include "pairs_sheet.h"
#include "snake_sheet.h"
#include "tictactoe_sheet.h"
#include "claude_usage_sheet.h"
#include "now_playing_sheet.h"
#include "performance_sheet.h"
#include "sheet_internal.h"
#include "sheet_ui.h"
#include "timer_sheet.h"
#include "tools_sheet.h"
#include "trading_sheet.h"
#include "weather_sheet.h"
#include "settings_sheet.h"

#include "esphome/components/espdesktop/button_grid.h"
#include "esphome/components/espdesktop/debug_remote.h"
#include "esphome/components/espdesktop/now_playing_policy.h"
#include "esphome/components/espdesktop/redraw_stats.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace espdesktop::sheets {
namespace {

constexpr const char *const TAG = "sheets";

constexpr uint32_t CHECK_INTERVAL_MS = 50;        // how often the display situation is looked at
constexpr uint32_t BACKGROUND_INTERVAL_MS = 250;  // on_background rate
constexpr uint32_t DEFAULT_TICK_MS = 1000;
constexpr size_t MAX_POINTERS = 4;
constexpr size_t MAX_NAME_BYTES = 24;

// A press on one pointer device, for the left-edge back swipe.
struct PointerPress {
  lv_indev_t *indev{nullptr};
  lv_point_t start{};
  bool armed{false};
};

struct Host {
  Bindings bindings{};
  bool bound{false};
  std::array<SheetDef, MAX_SHEETS> defs{};
  size_t count{0};
  Navigator nav{};
  lv_obj_t *root{nullptr};  // the shown sheet's widgets; nullptr when none
  // A game board under `root` that takes swipes (claim_swipes()); a swipe
  // that starts on it is never "back". Forgotten with the root.
  lv_obj_t *swipe_surface{nullptr};
  bool press_armed{false};
  bool tick_soon{false};
  uint32_t next_tick_ms{0};
  uint32_t last_check_ms{0};
  uint32_t last_background_ms{0};
  bool clock_bar_was_covered{false};
  uint32_t presentations{0};
  // How long the last sheet took to appear: building its widgets, and from
  // the request to the first finished frame (debug state; the redraw budget).
  lv_display_t *frame_display{nullptr};
  bool frame_pending{false};
  uint32_t open_started_ms{0};
  uint32_t build_ms{0};
  uint32_t open_frame_ms{0};
  std::array<PointerPress, MAX_POINTERS> pointers{};
  // P11: the screen (and the top layer) hidden while a sheet covers them, so
  // LVGL does not draw the home page under every sheet update.
  lv_obj_t *covered_screen{nullptr};
  bool covered_top{false};
};

Host &host() {
  static Host instance;
  return instance;
}

bool valid_name(const char *name) {
  if (name == nullptr || *name == '\0') return false;
  size_t length = 0;
  for (const char *p = name; *p; ++p, ++length) {
    const bool allowed = (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_';
    if (!allowed || length >= MAX_NAME_BYTES) return false;
  }
  return true;
}

const char *reason_name(OpenReason reason) {
  switch (reason) {
    case OpenReason::OPENED:
      return "opened";
    case OpenReason::RETURNED:
      return "returned";
    case OpenReason::RESUMED:
      return "resumed";
  }
  return "?";
}

const char *reason_name(CloseReason reason) {
  switch (reason) {
    case CloseReason::CLOSED:
      return "closed";
    case CloseReason::COVERED:
      return "covered";
    case CloseReason::SUSPENDED:
      return "stepped aside";
  }
  return "?";
}

// ---------------------------------------------------------------------------
// The display situation
// ---------------------------------------------------------------------------

Conditions current_conditions(const Host &h, uint32_t now) {
  Conditions conditions;
  conditions.now_ms = now;
  conditions.display = DisplayState::BUSY;
  if (const auto *core = espdesktop::active_espdesktop_app_core()) {
    const auto &lifecycle = core->display_lifecycle();
    const auto transition = lifecycle.controller().resolve();
    // The night test only matters while the display is not active. Same
    // policy as the Spotify pop-up (now_playing_policy.h).
    const bool night = transition.target_mode != DisplayMode::ACTIVE && h.bindings.night_active &&
        h.bindings.night_active();
    switch (now_playing::classify_display(transition.target_mode, transition.winning_source,
                                          lifecycle.allows_focus_navigation(), night)) {
      case now_playing::DisplayState::READY:
        conditions.display = DisplayState::READY;
        break;
      case now_playing::DisplayState::BUSY:
        conditions.display = DisplayState::BUSY;
        break;
      case now_playing::DisplayState::WAKEABLE:
        conditions.display = DisplayState::WAKEABLE;
        break;
      case now_playing::DisplayState::ASLEEP:
        conditions.display = DisplayState::ASLEEP;
        break;
    }
  }
  conditions.touch_idle_ms = lv_display_get_inactive_time(nullptr);
  lv_obj_t *screen = lv_screen_active();
  const auto &screens = navigation_grid_screens();
  conditions.grid_screen = screen && std::find(screens.begin(), screens.end(), screen) != screens.end();
  // The Spotify pop-up is not in the way: a sheet takes the modal slot from
  // it, and the pop-up steps aside until the sheets are gone.
  const auto &active = control_modal_active();
  conditions.other_modal =
      (active.kind != ControlModalKind::NONE && active.kind != ControlModalKind::SHEET &&
       active.kind != ControlModalKind::NOW_PLAYING) ||
      control_modal_nested_active().overlay != nullptr;
  return conditions;
}

// ---------------------------------------------------------------------------
// The shared modal slot
// ---------------------------------------------------------------------------

void on_modal_force_closed() {
  // Navigation, a display takeover or another modal closed the active modal.
  // Leave the sheet as it is; the next loop pass registers it again or lets
  // it step aside.
  host().nav.system_closed();
}

void register_modal(Host &h) {
  control_modal_set_active(ControlModalKind::SHEET, h.root, on_modal_force_closed,
                           ControlModalDismissPolicy::DISMISS);
}

void keep_on_top(Host &h) {
  lv_obj_t *parent = h.root ? lv_obj_get_parent(h.root) : nullptr;
  if (!parent) return;
  const uint32_t children = lv_obj_get_child_count(parent);
  if (children > 0 && lv_obj_get_index(h.root) != static_cast<int32_t>(children - 1)) lv_obj_move_foreground(h.root);
}

// ---------------------------------------------------------------------------
// Touch: tap guards and the left-edge back swipe
// ---------------------------------------------------------------------------

// A press is armed only on a sheet that has been on screen for 400 ms; the
// action runs on release, so the pressed fill is the only feedback.
void on_tap_pressed(lv_event_t *) {
  Host &h = host();
  h.press_armed = h.nav.accepts_press(esphome::millis());
}

void on_tap_clicked(lv_event_t *event) {
  Host &h = host();
  const bool armed = h.press_armed;
  h.press_armed = false;
  if (!armed || !h.nav.accepts_press(esphome::millis())) return;
  lv_obj_t *target = lv_event_get_current_target_obj(event);
  if (!target) return;
  const auto handler = reinterpret_cast<TapHandler>(lv_obj_get_user_data(target));
  if (handler) handler(event);
}

PointerPress *pointer_press(Host &h, lv_indev_t *indev) {
  for (auto &press : h.pointers)
    if (press.indev == indev) return &press;
  return nullptr;
}

// Same gesture as the folder pages: a swipe to the right that starts in the
// left sixth of the screen goes back.
void on_pointer_event(lv_event_t *event) {
  Host &h = host();
  lv_indev_t *indev = lv_indev_active();
  PointerPress *press = indev ? pointer_press(h, indev) : nullptr;
  if (!press) return;
  switch (lv_event_get_code(event)) {
    case LV_EVENT_PRESSED:
      press->armed = h.root != nullptr && h.nav.accepts_press(esphome::millis());
      if (press->armed) lv_indev_get_point(indev, &press->start);
      break;
    case LV_EVENT_RELEASED:
      press->armed = false;
      break;
    case LV_EVENT_GESTURE: {
      const bool armed = press->armed;
      press->armed = false;
      if (!armed || !h.root || !h.nav.accepts_press(esphome::millis())) break;
      if (lv_indev_get_gesture_dir(indev) != LV_DIR_RIGHT) break;
      // Dragging a slider to the right is not "back", wherever it starts.
      if (lv_obj_t *pressed = lv_indev_get_active_obj(); pressed && lv_obj_check_type(pressed, &lv_slider_class))
        break;
      // Nor is a swipe on a game board.
      if (h.swipe_surface) {
        bool on_surface = false;
        for (lv_obj_t *o = lv_indev_get_active_obj(); o; o = lv_obj_get_parent(o)) {
          if (o == h.swipe_surface) {
            on_surface = true;
            break;
          }
        }
        if (on_surface) break;
      }
      lv_area_t area{};
      lv_obj_get_coords(h.root, &area);
      if (press->start.x < area.x1 || press->start.x - area.x1 > SHEET_SIDE / 6) break;
      // The key or tile under the finger must not act when it is released.
      lv_indev_wait_release(indev);
      h.press_armed = false;
      ESP_LOGD(TAG, "Left-edge swipe: back");
      back();
      break;
    }
    default:
      break;
  }
}

// Pointer devices can appear late (the debug remote's virtual pointer), so
// this runs at every presentation.
void register_pointers(Host &h) {
  lv_indev_t *indev = nullptr;
  while ((indev = lv_indev_get_next(indev)) != nullptr) {
    if (lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER || pointer_press(h, indev) != nullptr) continue;
    PointerPress *slot = pointer_press(h, nullptr);
    if (!slot) return;
    slot->indev = indev;
    lv_indev_add_event_cb(indev, on_pointer_event, LV_EVENT_PRESSED, nullptr);
    lv_indev_add_event_cb(indev, on_pointer_event, LV_EVENT_RELEASED, nullptr);
    lv_indev_add_event_cb(indev, on_pointer_event, LV_EVENT_GESTURE, nullptr);
  }
}

// A finger that was already down when the sheet appeared does nothing when
// it lifts, here or on the screen below.
void drop_running_presses(Host &h) {
  lv_indev_t *indev = nullptr;
  while ((indev = lv_indev_get_next(indev)) != nullptr) {
    if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER && lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED)
      lv_indev_wait_release(indev);
  }
  h.press_armed = false;
  for (auto &press : h.pointers) press.armed = false;
}

// ---------------------------------------------------------------------------
// Showing and hiding
// ---------------------------------------------------------------------------

void refresh_clock_bar(Host &h) {
  if (h.bindings.refresh_clock_bar) h.bindings.refresh_clock_bar();
}

// LVGL finished drawing a frame: the first one after a sheet was built is the
// frame that shows it.
void on_frame_ready(lv_event_t *) {
  Host &h = host();
  if (!h.frame_pending) return;
  h.frame_pending = false;
  h.open_frame_ms = esphome::millis() - h.open_started_ms;
  ESP_LOGD(TAG, "First frame %u ms after opening (widgets built in %u ms)", static_cast<unsigned>(h.open_frame_ms),
           static_cast<unsigned>(h.build_ms));
}

// Builds the top sheet of the stack. Never animates; LVGL paints the whole
// sheet once.
bool present(Host &h, uint32_t now) {
  const SheetId id = h.nav.current();
  if (id >= h.count) return false;
  const SheetDef &def = h.defs[id];
  const uint32_t started = esphome::millis();
  lv_obj_t *layer = lv_layer_sys();
  // The system layer keeps a sheet above the "Locked" overlay, like the
  // Spotify pop-up: a timer that rings must be seen and dismissed.
  lv_obj_t *root = layer ? internal::create_root(layer, def.background) : nullptr;
  if (!root) {
    ESP_LOGE(TAG, "Could not create the %s sheet", def.name);
    h.nav.close_all();
    return false;
  }
  const OpenReason reason = h.nav.open_reason();
  h.root = root;
  // Take the modal slot. Only the Spotify pop-up can hold it here (stock
  // modals keep a sheet waiting): it is told, and hides itself on its next
  // loop pass.
  const auto &active = control_modal_active();
  if (active.kind != ControlModalKind::NONE && active.kind != ControlModalKind::SHEET)
    control_modal_force_close_active();
  register_modal(h);
  // Before build(): depth() and is_shown() are already right inside it.
  h.nav.presented(id, now);
  def.build(root);
  if (def.on_open) def.on_open(reason);
  lv_obj_move_foreground(root);
  register_pointers(h);
  drop_running_presses(h);
  h.tick_soon = false;
  h.next_tick_ms = now + (def.tick_period_ms ? def.tick_period_ms : DEFAULT_TICK_MS);
  h.clock_bar_was_covered = true;
  ++h.presentations;
  if (lv_display_t *display = lv_obj_get_display(root); display != nullptr && display != h.frame_display) {
    lv_display_add_event_cb(display, on_frame_ready, LV_EVENT_REFR_READY, nullptr);
    h.frame_display = display;
  }
  h.open_started_ms = started;
  h.build_ms = esphome::millis() - started;
  h.frame_pending = true;
  ESP_LOGD(TAG, "Showing %s (%s, depth %u)", def.name, reason_name(reason),
           static_cast<unsigned>(h.nav.stack().depth()));
  return true;
}

// Deletes the shown sheet's widgets. Runs from the loop only, never from an
// LVGL callback of the tree, so a plain delete is safe.
void teardown(Host &h) {
  if (!h.root) {
    h.nav.hidden();
    return;
  }
  const SheetId id = h.nav.shown();
  const CloseReason reason = h.nav.close_reason();
  if (id < h.count) {
    if (h.defs[id].on_close) h.defs[id].on_close(reason);
    ESP_LOGD(TAG, "Hiding %s (%s)", h.defs[id].name, reason_name(reason));
  }
  lv_obj_t *root = h.root;
  h.root = nullptr;
  h.swipe_surface = nullptr;
  // The slot points at the root: release it first. Another modal that took
  // the slot in the meantime keeps it.
  if (control_modal_active().kind == ControlModalKind::SHEET) control_modal_clear_active(ControlModalKind::SHEET);
  lv_obj_delete(root);
  h.nav.hidden();
  h.press_armed = false;
  for (auto &press : h.pointers) press.armed = false;
}

void on_covered_screen_deleted(lv_event_t *) { host().covered_screen = nullptr; }

// P11: LVGL draws the active screen and the top layer under the system layer
// for every changed area, even where an opaque sheet covers all of it (a
// Merge move redrew the home page's cards: 100-345 ms). While a sheet is on
// screen both are hidden; everything is shown again in the pass that takes
// the sheet away (its root's deletion repaints the whole display anyway).
// Hidden objects ignore invalidations, so whatever changes underneath is
// drawn when they come back.
void apply_cover(Host &h) {
  const bool want = h.root != nullptr && h.nav.visible() && redraw::fix_enabled(redraw::Fix::COVER);
  lv_obj_t *screen = want ? lv_screen_active() : nullptr;
  if (h.covered_screen && h.covered_screen != screen) {
    lv_obj_remove_event_cb(h.covered_screen, on_covered_screen_deleted);
    lv_obj_remove_flag(h.covered_screen, LV_OBJ_FLAG_HIDDEN);
    h.covered_screen = nullptr;
  }
  if (screen && h.covered_screen != screen && !lv_obj_has_flag(screen, LV_OBJ_FLAG_HIDDEN)) {
    lv_obj_add_flag(screen, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(screen, on_covered_screen_deleted, LV_EVENT_DELETE, nullptr);
    h.covered_screen = screen;
  }
  lv_obj_t *top = lv_layer_top();
  if (top && want != h.covered_top) {
    if (want) lv_obj_add_flag(top, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(top, LV_OBJ_FLAG_HIDDEN);
    h.covered_top = want;
  }
}

void run_background(Host &h, uint32_t now) {
  if (!elapsed_at_least(now, h.last_background_ms, BACKGROUND_INTERVAL_MS)) return;
  h.last_background_ms = now;
  for (size_t i = 0; i < h.count; ++i)
    if (h.defs[i].on_background) h.defs[i].on_background(now);
}

// The per-second clock-bar tick is skipped while a sheet or the Spotify
// pop-up covers the bar (common/addon/time.yaml). Bring the time up to date
// once when the bar is uncovered.
void watch_clock_bar(Host &h) {
  const bool covered = control_modal_covers_clock_bar();
  if (h.clock_bar_was_covered && !covered) refresh_clock_bar(h);
  h.clock_bar_was_covered = covered;
}

void append_name(std::string &json, const Host &h, SheetId id) {
  if (id >= h.count) {
    json += "null";
    return;
  }
  json.push_back('"');
  json += h.defs[id].name;  // [a-z0-9_] only: nothing to escape
  json.push_back('"');
}

void register_builtin_sheets() {
  register_tools_sheet();
  // Phase P10: the four games, tiles of the tools launcher.
  register_merge_sheet();
  register_snake_sheet();
  register_tictactoe_sheet();
  register_pairs_sheet();
  // Phase P11: the games' best scores and their reset.
  register_game_scores_sheet();
  register_calculator_sheet();
  register_timer_sheet();
  // Phase P3: opened by the weather widget, not in the tools launcher.
  register_weather_sheet();
  // Phase P8: opened by the settings widget and the pull-down from the clock bar.
  register_settings_sheets();
  // Not in the tools launcher: it opens from a card, a widget or a new song.
  now_playing::register_now_playing_sheets();
  // Phase P6: app pop-ups, opened by app cards (option app_sheet).
  register_app_sheet();
  register_claude_usage_sheet();
  register_trading_sheet();
  // Phase P7: opened by the performance widget / by the date and clock
  // widgets and the tools launcher's Calendar tile.
  register_performance_sheet();
  register_calendar_sheet();
  // Phase P9: saved layouts (settings row "Layouts", the layouts widget).
  register_layouts_sheets();
}

}  // namespace

// ---------------------------------------------------------------------------
// sheet.h
// ---------------------------------------------------------------------------

void bind(const Bindings &bindings) {
  Host &h = host();
  h.bindings = bindings;
  const Fonts &f = bindings.fonts;
  h.bound = f.small && f.body && f.title && f.display_small && f.display && f.number && f.number_large && f.icon &&
      f.icon_small;
  if (h.bound && h.count == 0) register_builtin_sheets();
  debug_remote::register_state_section("sheets", [](std::string &json) { describe_json(json); });
  ESP_LOGI(TAG, "Sheets %s (%u registered)", h.bound ? "ready" : "missing fonts", static_cast<unsigned>(h.count));
}

SheetId register_sheet(const SheetDef &def) {
  Host &h = host();
  if (!valid_name(def.name) || def.build == nullptr) {
    ESP_LOGE(TAG, "Sheet definition rejected: %s", def.name ? def.name : "(no name)");
    return NO_SHEET;
  }
  if (find_sheet(def.name) != NO_SHEET || h.count == h.defs.size()) {
    ESP_LOGE(TAG, "Sheet %s not registered: %s", def.name, h.count == h.defs.size() ? "registry full" : "name taken");
    return NO_SHEET;
  }
  h.defs[h.count] = def;
  return static_cast<SheetId>(h.count++);
}

SheetId find_sheet(const char *name) {
  const Host &h = host();
  if (name == nullptr) return NO_SHEET;
  for (size_t i = 0; i < h.count; ++i)
    if (std::strcmp(h.defs[i].name, name) == 0) return static_cast<SheetId>(i);
  return NO_SHEET;
}

const char *sheet_name(SheetId id) {
  const Host &h = host();
  return id < h.count ? h.defs[id].name : nullptr;
}

bool open(SheetId id) {
  Host &h = host();
  if (id >= h.count) return false;
  h.nav.open(id);
  return true;
}

void alert(SheetId id) {
  Host &h = host();
  if (id < h.count) h.nav.alert(id);
}

SheetId current() { return host().nav.current(); }
size_t depth() { return host().nav.stack().depth(); }
bool on_stack(SheetId id) { return host().nav.stack().contains(id); }

bool is_shown(SheetId id) {
  const Host &h = host();
  return h.root != nullptr && h.nav.visible() && h.nav.shown() == id;
}

void tick_soon() { host().tick_soon = true; }

void claim_swipes(lv_obj_t *obj) {
  Host &h = host();
  if (h.root) h.swipe_surface = obj;
}

bool accepts_press() { return host().nav.accepts_press(esphome::millis()); }

void cancel_presses() { drop_running_presses(host()); }

const Fonts &fonts() { return host().bindings.fonts; }

void bind_tap(lv_obj_t *obj, TapHandler handler, void *user_data) {
  if (!obj) return;
  lv_obj_set_clickable(obj, true);
  // The handler rides in the object's user data, so one shared pair of
  // callbacks can apply the tap guards for every tappable widget.
  lv_obj_set_user_data(obj, reinterpret_cast<void *>(handler));
  lv_obj_add_event_cb(obj, on_tap_pressed, LV_EVENT_PRESSED, nullptr);
  lv_obj_add_event_cb(obj, on_tap_clicked, LV_EVENT_CLICKED, user_data);
}

// ---------------------------------------------------------------------------
// sheets_api.h
// ---------------------------------------------------------------------------

bool open_by_name(const char *name) {
  const SheetId id = find_sheet(name);
  // "app_<slot>": the default app pop-up of a home card (debug / tests).
  if (id == NO_SHEET) return open_app_sheet_by_slot_name(name);
  return open(id);
}
bool is_registered(const char *name) { return find_sheet(name) != NO_SHEET; }
bool back() { return host().nav.back(); }
bool close_all() { return host().nav.close_all(); }
const char *current_name() { return sheet_name(host().nav.current()); }

void describe_json(std::string &json) {
  const Host &h = host();
  json += "{\"available\":true,\"open\":";
  append_name(json, h, h.nav.current());
  json += ",\"shown\":";
  append_name(json, h, h.nav.shown());
  json += ",\"visible\":";
  json += h.root != nullptr && h.nav.visible() ? "true" : "false";
  json += ",\"depth\":" + std::to_string(h.nav.stack().depth());
  json += ",\"stack\":[";
  for (size_t i = 0; i < h.nav.stack().depth(); ++i) {
    if (i != 0) json.push_back(',');
    append_name(json, h, h.nav.stack().at(i));
  }
  json += "],\"alert\":";
  append_name(json, h, h.nav.pending_alert());
  json += ",\"presented\":" + std::to_string(h.presentations);
  json += ",\"build_ms\":" + std::to_string(h.build_ms);
  json += ",\"open_frame_ms\":" + std::to_string(h.open_frame_ms);
  json += ",\"covers_clock_bar\":";
  json += control_modal_covers_clock_bar() ? "true" : "false";
  json += ",\"clock_bar\":";
  const char *clock = h.bindings.clock_bar_text ? h.bindings.clock_bar_text() : nullptr;
  if (clock) {
    json.push_back('"');
    for (const char *p = clock; *p; ++p)
      if (*p != '"' && *p != '\\' && static_cast<unsigned char>(*p) >= 0x20) json.push_back(*p);
    json.push_back('"');
  } else {
    json += "null";
  }
  json += ",\"registered\":[";
  for (size_t i = 0; i < h.count; ++i) {
    if (i != 0) json.push_back(',');
    append_name(json, h, static_cast<SheetId>(i));
  }
  json += "]}";
}

void loop(bool ui_ready) {
  Host &h = host();
  if (!h.bound) return;
  const uint32_t now = esphome::millis();
  // Countdowns keep counting whatever the screen does.
  run_background(h, now);
  watch_clock_bar(h);
  if (!ui_ready || (!h.nav.wanted() && !h.nav.visible())) {
    if (!h.root && (h.covered_screen || h.covered_top)) apply_cover(h);
    return;
  }

  // Another modal replaced ours without closing it through the service.
  if (h.nav.registered() && control_modal_active().kind != ControlModalKind::SHEET) h.nav.system_closed();

  if (h.nav.dirty() || elapsed_at_least(now, h.last_check_ms, CHECK_INTERVAL_MS)) {
    h.last_check_ms = now;
    switch (h.nav.next(current_conditions(h, now))) {
      case Action::WAKE:
        ESP_LOGD(TAG, "Waking the display for an alert");
        if (h.bindings.wake) h.bindings.wake();
        break;
      case Action::SHOW:
        present(h, now);
        break;
      case Action::SWITCH:
        teardown(h);
        present(h, now);
        break;
      case Action::HIDE:
        teardown(h);
        // In the same frame that uncovers the bar.
        h.clock_bar_was_covered = control_modal_covers_clock_bar();
        if (!h.clock_bar_was_covered) refresh_clock_bar(h);
        break;
      case Action::REREGISTER:
        register_modal(h);
        h.nav.reregistered();
        break;
      case Action::NONE:
        break;
    }
  }

  apply_cover(h);
  if (!h.root || !h.nav.visible()) return;
  keep_on_top(h);
  const SheetId shown = h.nav.shown();
  if (shown >= h.count) return;
  const SheetDef &def = h.defs[shown];
  if (def.on_tick && (h.tick_soon || static_cast<int32_t>(now - h.next_tick_ms) >= 0)) {
    h.tick_soon = false;
    const uint32_t delay = def.on_tick(now);
    h.next_tick_ms = now + (delay ? delay : def.tick_period_ms ? def.tick_period_ms : DEFAULT_TICK_MS);
  }
}

}  // namespace espdesktop::sheets
