#include "debug_remote.h"

#if defined(ESPDESKTOP_DEBUG_REMOTE) && defined(USE_LVGL) && defined(USE_WEBSERVER)

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "button_grid.h"
#include "debug_remote_logic.h"
#include "info_feed.h"
#include "display_follow.h"
#include "redraw_stats.h"
#include "reset_policy.h"
#include "sheets_api.h"
#include "src/indev/lv_indev_private.h"

#include "esphome/components/web_server_idf/web_server_idf.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include "esphome/core/version.h"

namespace espdesktop::debug_remote {
namespace {

constexpr const char *const TAG = "debug_remote";

constexpr const char *const PATH_SCREENSHOT = "/api/v1/debug/screenshot";
constexpr const char *const PATH_TOUCH = "/api/v1/debug/touch";
constexpr const char *const PATH_STATE = "/api/v1/debug/state";
constexpr const char *const PATH_SHEET = "/api/v1/debug/sheet";
// Phase P3: POST weather=forget|stale|live shows the weather screens without
// data / with old data (info_feed.h debug_weather()); answered at once.
constexpr const char *const PATH_INFO = "/api/v1/debug/info";

constexpr int SCREENSHOT_CHUNK_ROWS = 16;
constexpr int SNAPSHOT_ATTEMPTS = 8;
constexpr uint32_t SNAPSHOT_RETRY_MS = 15;
constexpr uint32_t LOOP_FRAME_TIMEOUT_MS = 2000;
constexpr uint32_t LOOP_STATE_TIMEOUT_MS = 1500;
constexpr size_t MAX_STATE_SECTIONS = 12;

// A frame copy the HTTP task asks the main loop to make. `pixels` belongs to
// the HTTP task; the loop writes it only while it holds Module::mutex, and the
// HTTP task clears the request under the same mutex before it frees them.
struct FrameRequest {
  uint16_t *pixels{nullptr};
  size_t pixel_count{0};
  bool done{false};
  bool ok{false};
};

struct StateSection {
  const char *name{nullptr};
  StateSectionWriter writer{nullptr};
};

struct Module {
  Bindings bindings{};
  std::atomic<bool> bound{false};
  // Set by the HTTP task after it changed something below; cleared by the loop.
  std::atomic<bool> attention{false};
  std::atomic<uint32_t> long_press_ms{0};

  std::mutex mutex;  // guards the block below (HTTP task and main loop)
  std::condition_variable ready;
  GesturePlayer player;
  FrameRequest frame;
  bool state_wanted{false};
  uint32_t state_serial{0};
  std::string state_json;
  // A sheet command (or, with verb NONE, a status request) for the main loop.
  bool sheet_wanted{false};
  SheetCommand sheet_command;
  uint32_t sheet_serial{0};
  bool sheet_ok{false};
  std::string sheet_result;  // the sheets description, or the error text

  // Main loop only.
  lv_indev_t *pointer{nullptr};
  bool pointer_failed{false};
  bool pointer_active{false};
  std::array<StateSection, MAX_STATE_SECTIONS> sections{};
  size_t section_count{0};
};

Module &module() {
  static Module instance;
  return instance;
}

// ---------------------------------------------------------------------------
// Virtual pointer (main loop)
// ---------------------------------------------------------------------------

void pointer_read(lv_indev_t *, lv_indev_data_t *data) {
  Module &m = module();
  data->state = LV_INDEV_STATE_RELEASED;
  if (!m.pointer_active) return;  // idle: LVGL keeps the last point
  PointerState state;
  {
    std::lock_guard<std::mutex> lock(m.mutex);
    state = m.player.read(esphome::millis());
  }
  // LVGL coordinates are the visible ones: ESPHome rotates outside LVGL.
  data->point.x = state.x;
  data->point.y = state.y;
  data->state = state.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

// Created on the first gesture, never deleted. It is a second LVGL pointer
// beside the real touch screen and copies that device's timing, so presses,
// clicks, long presses and gestures reach widgets exactly as from a finger.
bool ensure_pointer(Module &m) {
  if (m.pointer) return true;
  if (m.pointer_failed) return false;
  lv_display_t *display = m.bindings.lvgl->get_disp();
  lv_indev_t *pointer = display ? lv_indev_create() : nullptr;
  if (!pointer) {
    m.pointer_failed = true;
    ESP_LOGE(TAG, "Could not create the virtual pointer");
    return false;
  }
  lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
  lv_indev_set_display(pointer, display);
  lv_indev_t *other = nullptr;
  while ((other = lv_indev_get_next(other)) != nullptr) {
    if (other == pointer || lv_indev_get_type(other) != LV_INDEV_TYPE_POINTER) continue;
    lv_indev_set_long_press_time(pointer, other->long_press_time);
    lv_indev_set_long_press_repeat_time(pointer, other->long_press_repeat_time);
    lv_indev_set_double_click_time(pointer, other->double_click_time);
    lv_indev_set_scroll_limit(pointer, other->scroll_limit);
    lv_indev_set_scroll_throw(pointer, other->scroll_throw);
    lv_indev_set_gesture_min_distance(pointer, other->gesture_min_distance);
    lv_indev_set_gesture_min_velocity(pointer, other->gesture_min_velocity);
    break;
  }
  lv_indev_set_read_cb(pointer, pointer_read);
  m.pointer = pointer;
  m.long_press_ms.store(pointer->long_press_time, std::memory_order_release);
  // The grid attaches its "swipe from the left edge = back" callbacks to the
  // pointer devices that exist when a grid screen is registered. Register
  // again so this late device gets them too (idempotent for the screen).
  const auto &screens = navigation_grid_screens();
  if (!screens.empty()) navigation_register_grid_screen_gesture(screens.front());
  ESP_LOGI(TAG, "Virtual pointer created (long press %u ms)", static_cast<unsigned>(pointer->long_press_time));
  return true;
}

const char *mode_label(DisplayMode mode) {
  switch (mode) {
    case DisplayMode::ACTIVE:
      return "active";
    case DisplayMode::SETUP_DIMMED:
      return "setup_dim";
    case DisplayMode::DIMMED:
      return "dim";
    case DisplayMode::CLOCK:
      return "clock";
    case DisplayMode::DISPLAY_OFF:
      return "off";
  }
  return "unknown";
}

const char *modal_kind_name(ControlModalKind kind) {
  switch (kind) {
    case ControlModalKind::NONE:
      return "none";
    case ControlModalKind::MEDIA_VOLUME:
      return "media_volume";
    case ControlModalKind::CLIMATE:
      return "climate";
    case ControlModalKind::SWITCH_CONFIRMATION:
      return "switch_confirmation";
    case ControlModalKind::OBS_OUTPUT_CONFIRMATION:
      return "obs_output_confirmation";
    case ControlModalKind::OPTION_SELECT:
      return "option_select";
    case ControlModalKind::FAN_PRESET:
      return "fan_preset";
    case ControlModalKind::FAN_CONTROL:
      return "fan_control";
    case ControlModalKind::NETWORK_STATUS:
      return "network_status";
    case ControlModalKind::ALARM_PIN:
      return "alarm_pin";
    case ControlModalKind::ALARM_CONTROL:
      return "alarm_control";
    case ControlModalKind::IMAGE_CARD:
      return "image_card";
    case ControlModalKind::COVER_CONTROL:
      return "cover_control";
    case ControlModalKind::LIGHT_CONTROL:
      return "light_control";
    case ControlModalKind::MEDIA_CONTROL:
      return "media_control";
    case ControlModalKind::WEATHER_FORECAST:
      return "weather_forecast";
    case ControlModalKind::NOW_PLAYING:
      return "now_playing";
    case ControlModalKind::SHEET:
      return "sheet";
  }
  return "other";
}

// Main loop: navigation of the full-screen sheets add-on. `result` gets the
// sheets description, or the reason for a refusal. A request only changes the
// back stack; the sheet itself appears on the next pass of the sheet host.
bool run_sheet_command(const SheetCommand &command, std::string &result) {
  if (!sheets::AVAILABLE && command.verb != SheetVerb::NONE && command.verb != SheetVerb::SYSTEM_CLOSE) {
    result = "this firmware was built without the sheets add-on";
    return false;
  }
  switch (command.verb) {
    case SheetVerb::OPEN:
      if (!sheets::open_by_name(command.name.c_str())) {
        result = "unknown sheet: " + command.name;
        return false;
      }
      break;
    case SheetVerb::BACK:
      sheets::back();
      break;
    case SheetVerb::CLOSE:
      sheets::close_all();
      break;
    case SheetVerb::SYSTEM_CLOSE:
      // Exactly what grid navigation does before it changes the page.
      navigation_hide_modals();
      break;
    case SheetVerb::NONE:
      break;
  }
  sheets::describe_json(result);
  return true;
}

TouchStatus touch_status_locked(const Module &m) {
  TouchStatus status;
  status.busy = m.player.busy();
  status.last = m.player.last_id();
  status.done = m.player.done_id();
  status.queued = m.player.queued();
  status.long_press_ms = m.long_press_ms.load(std::memory_order_acquire);
  return status;
}

// Main loop: everything here reads LVGL and application state directly.
std::string build_state_json(Module &m) {
  StateSnapshot state;
#ifdef ESPHOME_PROJECT_VERSION
  state.firmware = ESPHOME_PROJECT_VERSION;
#else
  state.firmware = ESPHOME_VERSION;
#endif
  state.uptime_ms = esphome::millis_64();
  const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  const uint32_t external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  state.heap_free = heap_caps_get_free_size(internal);
  state.heap_largest = heap_caps_get_largest_free_block(internal);
  state.heap_min_free = heap_caps_get_minimum_free_size(internal);
  state.psram_free = heap_caps_get_free_size(external);
  state.psram_largest = heap_caps_get_largest_free_block(external);
  state.psram_min_free = heap_caps_get_minimum_free_size(external);

  auto *lvgl = m.bindings.lvgl;
  lv_obj_t *screen = lvgl->get_screen_active();
  const auto &screens = navigation_grid_screens();
  if (screen && std::find(screens.begin(), screens.end(), screen) != screens.end()) {
    state.subpage_slot = navigation_subpage_slot_for_screen(screen);
    state.screen_kind = state.subpage_slot > 0 && !navigation_is_home_screen(screen) ? "subpage" : "home";
  }
  state.home_page = navigation_current_home_index() + 1;
  state.home_pages = navigation_home_page_count();
  state.width = lvgl->get_width();
  state.height = lvgl->get_height();
  state.rotation = static_cast<int>(lvgl->get_rotation());

  const auto &modal = control_modal_active();
  state.modal_kind = modal_kind_name(modal.kind);
  state.modal_visible = modal.kind != ControlModalKind::NONE && modal.overlay != nullptr &&
      !lv_obj_has_flag(modal.overlay, LV_OBJ_FLAG_HIDDEN);
  state.nested_menu = control_modal_nested_active().overlay != nullptr;
  // The Spotify player or one of its views is on screen (they are sheets).
  const char *sheet = modal.kind == ControlModalKind::SHEET ? espdesktop::sheets::current_name() : nullptr;
  state.now_playing_open = state.modal_visible &&
      (modal.kind == ControlModalKind::NOW_PLAYING ||
       (sheet != nullptr && std::strncmp(sheet, "now_playing", 11) == 0));

  if (const auto *core = espdesktop::active_espdesktop_app_core()) {
    state.display_mode = mode_label(core->display().current_mode());
    const DisplayTransition target = core->display().resolve();
    state.display_target = mode_label(target.target_mode);
    state.display_source = display_request_source_name(target.winning_source);
  }
  state.lvgl_paused = lvgl->is_paused();
  state.inactive_ms = lv_display_get_inactive_time(lvgl->get_disp());

  for (size_t i = 0; i < m.section_count; ++i) {
    if (i != 0) state.ext.push_back(',');
    append_json_string(state.ext, m.sections[i].name);
    state.ext.push_back(':');
    const size_t before = state.ext.size();
    m.sections[i].writer(state.ext);
    if (state.ext.size() == before) state.ext += "null";
  }
  {
    std::lock_guard<std::mutex> lock(m.mutex);
    state.touch = touch_status_locked(m);
  }
  return render_state_json(state);
}

void fire_touch_down(Module &m, int x, int y) {
  if (!m.bindings.touch_down) return;
  const Point native = visible_to_native(static_cast<int>(m.bindings.lvgl->get_rotation()),
                                         m.bindings.native_width, m.bindings.native_height, x, y);
  m.bindings.touch_down(native.x, native.y);
}

void fire_touch_up(Module &m) {
  if (m.bindings.touch_up) m.bindings.touch_up();
  // What LVTouchListener::release() does for the real touch screen.
  m.bindings.lvgl->maybe_wakeup();
}

// ---------------------------------------------------------------------------
// HTTP task
// ---------------------------------------------------------------------------

void wake_loop(Module &m) {
  m.attention.store(true, std::memory_order_release);
  esphome::App.wake_loop_threadsafe();
}

void send_json(httpd_req_t *raw, const char *status, const std::string &body) {
  httpd_resp_set_status(raw, status);
  httpd_resp_set_type(raw, "application/json");
  httpd_resp_set_hdr(raw, "Cache-Control", "no-store");
  httpd_resp_send(raw, body.data(), body.size());
}

void send_error(httpd_req_t *raw, const char *status, const std::string &message) {
  std::string body = "{\"error\":";
  append_json_string(body, message);
  body.push_back('}');
  send_json(raw, status, body);
}

void send_method_not_allowed(httpd_req_t *raw, const char *allowed) {
  httpd_resp_set_status(raw, "405 Method Not Allowed");
  httpd_resp_set_hdr(raw, "Allow", allowed);
  httpd_resp_send(raw, nullptr, 0);
}

// Copies the frame that is being scanned out into `pixels`.
//
// First choice, no help from the main loop: the display driver only changes
// its front buffer inside MipiRgb::end_frame, and brackets that with a
// sequence counter. snapshot_frame() copies the front buffer and reports
// whether the counter stayed still, so a copy that raced a buffer swap is
// thrown away and repeated. Both buffers live for the whole uptime, so a
// racing read is never an invalid read, only a discarded one.
//
// Fallback (single frame buffer, or the picture changes on every frame): the
// main loop copies between two LVGL renders, like the stock display test.
bool capture_frame(Module &m, uint16_t *pixels, size_t pixel_count, const char *&method) {
  if (m.bindings.snapshot_frame) {
    for (int attempt = 0; attempt < SNAPSHOT_ATTEMPTS; ++attempt) {
      if (m.bindings.snapshot_frame(pixels, pixel_count)) {
        method = "direct";
        return true;
      }
      vTaskDelay(pdMS_TO_TICKS(SNAPSHOT_RETRY_MS));
    }
  }
  if (!m.bindings.copy_frame) return false;
  method = "loop";
  std::unique_lock<std::mutex> lock(m.mutex);
  m.frame = FrameRequest{pixels, pixel_count, false, false};
  lock.unlock();
  wake_loop(m);
  lock.lock();
  const bool done = m.ready.wait_for(lock, std::chrono::milliseconds(LOOP_FRAME_TIMEOUT_MS),
                                     [&m] { return m.frame.done; });
  const bool ok = done && m.frame.ok;
  m.frame = FrameRequest{};  // from here on the loop cannot touch `pixels`
  return ok;
}

class DebugRemoteHandler final : public esphome::web_server_idf::AsyncWebHandler {
 public:
  bool canHandle(esphome::web_server_idf::AsyncWebServerRequest *request) const override {
    const auto method = request->method();
    if (method != HTTP_GET && method != HTTP_POST) return false;
    char path[esphome::web_server_idf::AsyncWebServerRequest::URL_BUF_SIZE];
    const auto url = request->url_to(path);
    return url == PATH_SCREENSHOT || url == PATH_TOUCH || url == PATH_STATE || url == PATH_SHEET || url == PATH_INFO;
  }

  // A JSON body arrives here in pieces before handleRequest (one HTTP task,
  // one request at a time). Form and query input never comes through here.
  size_t maximumBodySize() const override { return body_.size(); }
  bool canReceiveBody(esphome::web_server_idf::AsyncWebServerRequest *) override {
    body_size_ = 0;
    body_valid_ = false;
    return true;
  }
  void handleBody(esphome::web_server_idf::AsyncWebServerRequest *, uint8_t *data, size_t len, size_t index,
                  size_t total) override {
    if (index == 0) {
      body_size_ = 0;
      body_valid_ = total <= body_.size();
    }
    if (!body_valid_ || data == nullptr || index != body_size_ || len > body_.size() - body_size_) {
      body_valid_ = false;
      return;
    }
    std::memcpy(body_.data() + body_size_, data, len);
    body_size_ += len;
  }

  void handleRequest(esphome::web_server_idf::AsyncWebServerRequest *request) override {
    const std::string body(body_.data(), body_valid_ ? body_size_ : 0);
    const bool body_rejected = body_size_ != 0 && !body_valid_;
    body_size_ = 0;
    body_valid_ = false;

    if (!companion_authorize_web_request(request)) return;
    httpd_req_t *raw = *request;
    Module &m = module();
    if (!m.bound.load(std::memory_order_acquire)) {
      send_error(raw, "503 Service Unavailable", "the debug remote is not ready yet");
      return;
    }
    char path[esphome::web_server_idf::AsyncWebServerRequest::URL_BUF_SIZE];
    const auto url = request->url_to(path);
    const bool get = request->method() == HTTP_GET;
    if (url == PATH_TOUCH) {
      if (get) {
        send_touch_status_(raw, m);
      } else if (body_rejected) {
        send_error(raw, "400 Bad Request", "request body is too large");
      } else {
        post_touch_(request, m, body);
      }
    } else if (url == PATH_SHEET) {
      if (get) {
        run_sheet_(raw, m, SheetCommand{});
      } else if (body_rejected) {
        send_error(raw, "400 Bad Request", "request body is too large");
      } else {
        post_sheet_(request, m, body);
      }
    } else if (url == PATH_INFO) {
      post_info_(request);
    } else if (!get) {
      send_method_not_allowed(raw, "GET");
    } else if (url == PATH_STATE) {
      send_state_(raw, m);
    } else {
      send_screenshot_(raw, m);
    }
  }

 private:
  void send_touch_status_(httpd_req_t *raw, Module &m) {
    TouchStatus status;
    {
      std::lock_guard<std::mutex> lock(m.mutex);
      status = touch_status_locked(m);
    }
    send_json(raw, "200 OK", render_touch_status_json(status));
  }

  void post_touch_(esphome::web_server_idf::AsyncWebServerRequest *request, Module &m, const std::string &body) {
    httpd_req_t *raw = *request;
    // The stock rule for mutating requests from a browser: a page from another
    // site cannot drive the panel. curl sends no Origin and passes.
    if (!reset::same_origin(request->get_header("Origin").value_or(""), request->get_header("Host").value_or(""),
                            request->get_header("Sec-Fetch-Site").value_or(""), "reset")) {
      send_error(raw, "403 Forbidden", "same-origin request required");
      return;
    }
    GestureFields fields;
    std::string error;
    bool parsed = true;
    if (!body.empty()) {
      parsed = parse_gesture_json(body, fields, error);
    } else {
      for (const char *key : {"type", "x", "y", "x1", "y1", "x2", "y2", "ms"}) {
        if (!request->hasArg(key)) continue;
        if (!set_gesture_field(fields, key, request->arg(key), error)) {
          parsed = false;
          break;
        }
      }
    }
    const int rotation = static_cast<int>(m.bindings.lvgl->get_rotation());
    Gesture gesture;
    if (!parsed || !build_gesture(fields, visible_width(rotation, m.bindings.native_width, m.bindings.native_height),
                                  visible_height(rotation, m.bindings.native_width, m.bindings.native_height),
                                  gesture, error)) {
      send_error(raw, "400 Bad Request", error);
      return;
    }
    uint32_t id;
    size_t queued;
    {
      std::lock_guard<std::mutex> lock(m.mutex);
      id = m.player.enqueue(gesture);
      queued = m.player.queued();
    }
    if (id == 0) {
      send_error(raw, "429 Too Many Requests", "the gesture queue is full");
      return;
    }
    wake_loop(m);
    send_json(raw, "202 Accepted", "{\"id\":" + std::to_string(id) + ",\"queued\":" + std::to_string(queued) + "}");
  }

  void post_sheet_(esphome::web_server_idf::AsyncWebServerRequest *request, Module &m, const std::string &body) {
    httpd_req_t *raw = *request;
    // Same rule as for touches: a page from another site cannot drive the panel.
    if (!reset::same_origin(request->get_header("Origin").value_or(""), request->get_header("Host").value_or(""),
                            request->get_header("Sec-Fetch-Site").value_or(""), "reset")) {
      send_error(raw, "403 Forbidden", "same-origin request required");
      return;
    }
    SheetCommand command;
    std::string error;
    bool parsed = true;
    if (!body.empty()) {
      parsed = parse_sheet_json(body, command, error);
    } else {
      for (const char *key : {"open", "back", "close", "system_close"}) {
        if (!request->hasArg(key)) continue;
        if (!set_sheet_field(command, key, request->arg(key), true, true, error)) {
          parsed = false;
          break;
        }
      }
      parsed = parsed && finish_sheet_command(command, error);
    }
    if (!parsed) {
      send_error(raw, "400 Bad Request", error);
      return;
    }
    run_sheet_(raw, m, command);
  }

  void post_info_(esphome::web_server_idf::AsyncWebServerRequest *request) {
    httpd_req_t *raw = *request;
    if (request->method() != HTTP_POST) {
      send_method_not_allowed(raw, "POST");
      return;
    }
    if (!reset::same_origin(request->get_header("Origin").value_or(""), request->get_header("Host").value_or(""),
                            request->get_header("Sec-Fetch-Site").value_or(""), "reset")) {
      send_error(raw, "403 Forbidden", "same-origin request required");
      return;
    }
    // Phase P11: redraw=<fix>,<0|1> (A/B switches), focus=<id>|none|restore
    // (replays a focus.changed on the main loop). See redraw_stats.h.
    for (const char *key : {"redraw", "focus"}) {
      if (!request->hasArg(key)) continue;
      const std::string value = request->arg(key);
      std::string error;
      if (!espdesktop::redraw::debug_command(key, value, error)) {
        send_error(raw, "400 Bad Request", error);
        return;
      }
      std::string answer = "{\"";
      answer += key;
      answer += "\":\"";
      for (char c : value)
        if (c != '"' && c != '\\' && static_cast<unsigned char>(c) >= 0x20) answer.push_back(c);
      answer += "\"}";
      send_json(raw, "202 Accepted", answer);
      return;
    }
    // Phase P8: display=<brightness>,<night 0|1>,<warmth> replaces the
    // companion's display feed for the warm light / brightness following
    // ("-" for a missing value); display=live goes back to the real feed.
    if (request->hasArg("display")) {
      const std::string display = request->arg("display");
      if (!espdesktop::display_follow::debug_override(display.c_str())) {
        send_error(raw, "400 Bad Request", "display must be live or brightness,night,warmth (e.g. 100,1,40)");
        return;
      }
      send_json(raw, "202 Accepted", "{\"display\":\"" + display + "\"}");
      return;
    }
    const std::string value = request->hasArg("weather") ? request->arg("weather") : std::string();
    int what = -1;
    if (value == "live") what = 0;
    else if (value == "forget") what = 1;
    else if (value == "stale") what = 2;
    if (what < 0) {
      send_error(raw, "400 Bad Request", "weather must be forget, stale or live");
      return;
    }
    espdesktop::info::debug_weather(what);
    send_json(raw, "202 Accepted", "{\"weather\":\"" + value + "\"}");
  }

  // Hands the command to the main loop and answers with the sheets
  // description (GET: verb NONE, nothing changes).
  void run_sheet_(httpd_req_t *raw, Module &m, const SheetCommand &command) {
    bool ok = false;
    std::string result;
    {
      std::unique_lock<std::mutex> lock(m.mutex);
      const uint32_t serial = m.sheet_serial;
      m.sheet_command = command;
      m.sheet_wanted = true;
      lock.unlock();
      wake_loop(m);
      lock.lock();
      if (!m.ready.wait_for(lock, std::chrono::milliseconds(LOOP_STATE_TIMEOUT_MS),
                            [&m, serial] { return m.sheet_serial != serial; })) {
        m.sheet_wanted = false;
        lock.unlock();
        send_error(raw, "503 Service Unavailable", "the main loop did not answer in time");
        return;
      }
      ok = m.sheet_ok;
      result = m.sheet_result;
    }
    if (ok) send_json(raw, "200 OK", result);
    else send_error(raw, "400 Bad Request", result);
  }

  void send_state_(httpd_req_t *raw, Module &m) {
    std::string json;
    {
      std::unique_lock<std::mutex> lock(m.mutex);
      const uint32_t serial = m.state_serial;
      m.state_wanted = true;
      lock.unlock();
      wake_loop(m);
      lock.lock();
      if (!m.ready.wait_for(lock, std::chrono::milliseconds(LOOP_STATE_TIMEOUT_MS),
                            [&m, serial] { return m.state_serial != serial; })) {
        lock.unlock();
        send_error(raw, "503 Service Unavailable", "the main loop did not answer in time");
        return;
      }
      json = m.state_json;
    }
    send_json(raw, "200 OK", json);
  }

  void send_screenshot_(httpd_req_t *raw, Module &m) {
    const int native_width = m.bindings.native_width;
    const int native_height = m.bindings.native_height;
    const size_t pixel_count = static_cast<size_t>(native_width) * native_height;
    // One PSRAM copy of the frame (460 800 bytes on this panel) so the picture
    // is consistent while it is sent; freed when this function returns.
    esphome::RAMAllocator<uint16_t> frame_allocator(esphome::RAMAllocator<uint16_t>::ALLOC_EXTERNAL);
    auto pixels = frame_allocator.make_unique_array_for_overwrite(pixel_count);
    const int rotation = static_cast<int>(m.bindings.lvgl->get_rotation());
    const int width = visible_width(rotation, native_width, native_height);
    const int height = visible_height(rotation, native_width, native_height);
    const size_t chunk_bytes = static_cast<size_t>(width) * SCREENSHOT_CHUNK_ROWS * 2;
    esphome::RAMAllocator<uint8_t> chunk_allocator;
    auto chunk = chunk_allocator.make_unique_array_for_overwrite(chunk_bytes);
    if (!pixels || !chunk) {
      send_error(raw, "503 Service Unavailable", "not enough memory for a screenshot");
      return;
    }
    const char *method = "none";
    if (!capture_frame(m, pixels.get(), pixel_count, method)) {
      send_error(raw, "503 Service Unavailable", "the display frame is unavailable");
      return;
    }

    char width_text[12], height_text[12], rotation_text[12];
    std::snprintf(width_text, sizeof(width_text), "%d", width);
    std::snprintf(height_text, sizeof(height_text), "%d", height);
    std::snprintf(rotation_text, sizeof(rotation_text), "%d", normalize_rotation(rotation));
    httpd_resp_set_status(raw, "200 OK");
    httpd_resp_set_type(raw, "application/octet-stream");
    httpd_resp_set_hdr(raw, "Cache-Control", "no-store");
    httpd_resp_set_hdr(raw, "X-Width", width_text);
    httpd_resp_set_hdr(raw, "X-Height", height_text);
    httpd_resp_set_hdr(raw, "X-Format", "rgb565le");
    httpd_resp_set_hdr(raw, "X-Rotation", rotation_text);
    httpd_resp_set_hdr(raw, "X-Capture", method);
    const auto *frame = reinterpret_cast<const uint8_t *>(pixels.get());
    for (int row = 0; row < height; row += SCREENSHOT_CHUNK_ROWS) {
      const int rows = std::min(SCREENSHOT_CHUNK_ROWS, height - row);
      render_visible_rows(frame, m.bindings.frame_big_endian, native_width, native_height, rotation, row, rows,
                          chunk.get());
      if (httpd_resp_send_chunk(raw, reinterpret_cast<const char *>(chunk.get()),
                                static_cast<ssize_t>(width) * rows * 2) != ESP_OK) {
        return;  // the client went away; the server closes the connection
      }
    }
    httpd_resp_send_chunk(raw, nullptr, 0);
  }

  std::array<char, GESTURE_BODY_MAX_BYTES> body_{};
  size_t body_size_{0};
  bool body_valid_{false};
};

}  // namespace

void bind(const Bindings &bindings) {
  Module &m = module();
  m.bindings = bindings;
  const bool usable = bindings.lvgl != nullptr && bindings.native_width > 0 && bindings.native_height > 0 &&
      (bindings.snapshot_frame != nullptr || bindings.copy_frame != nullptr);
  if (usable) {
    // Report the real touch screen's long-press time before the virtual
    // pointer exists (bind runs on the main loop, after LVGL setup).
    lv_indev_t *indev = nullptr;
    while ((indev = lv_indev_get_next(indev)) != nullptr) {
      if (lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) continue;
      m.long_press_ms.store(indev->long_press_time, std::memory_order_release);
      break;
    }
  }
  m.bound.store(usable, std::memory_order_release);
  if (usable) {
    ESP_LOGI(TAG, "Debug remote ready: %dx%d frame, /api/v1/debug/{screenshot,touch,state,sheet}",
             bindings.native_width, bindings.native_height);
  } else {
    ESP_LOGE(TAG, "Debug remote bindings are incomplete");
  }
}

void loop() {
  Module &m = module();
  if (!m.bound.load(std::memory_order_acquire)) return;
  if (!m.pointer_active && !m.attention.load(std::memory_order_acquire)) return;
  m.attention.store(false, std::memory_order_release);

  bool gestures_waiting;
  {
    std::lock_guard<std::mutex> lock(m.mutex);
    gestures_waiting = m.player.busy();
  }
  // Outside the mutex: creating the device calls into LVGL and the grid.
  const bool pointer_ready = !gestures_waiting || ensure_pointer(m);

  GesturePlayer::Events events;
  bool want_state = false;
  bool want_sheet = false;
  SheetCommand sheet_command;
  bool notify = false;
  {
    std::lock_guard<std::mutex> lock(m.mutex);
    if (!pointer_ready) {
      m.player.abort_all();
    } else if (m.pointer != nullptr && m.player.busy()) {
      // A gesture queued since the check above waits for the next pass.
      events = m.player.tick(esphome::millis(), !m.bindings.lvgl->is_paused());
    }
    m.pointer_active = m.player.busy();
    if (m.frame.pixels != nullptr && !m.frame.done) {
      m.frame.ok = m.bindings.copy_frame != nullptr && m.bindings.copy_frame(m.frame.pixels, m.frame.pixel_count);
      m.frame.done = true;
      notify = true;
    }
    want_state = m.state_wanted;
    want_sheet = m.sheet_wanted;
    if (want_sheet) sheet_command = m.sheet_command;
  }
  // Outside the mutex: these run YAML scripts and LVGL code.
  if (events.touch_down) {
    ESP_LOGD(TAG, "Touch down at %d,%d", events.x, events.y);
    fire_touch_down(m, events.x, events.y);
  }
  if (events.touch_up) {
    ESP_LOGD(TAG, "Touch up at %d,%d", events.x, events.y);
    fire_touch_up(m);
  }
  if (want_sheet) {
    std::string result;
    const bool ok = run_sheet_command(sheet_command, result);
    std::lock_guard<std::mutex> lock(m.mutex);
    // A request that gave up waiting has cleared the flag: drop the answer.
    if (m.sheet_wanted) {
      m.sheet_result = std::move(result);
      m.sheet_ok = ok;
      m.sheet_wanted = false;
      ++m.sheet_serial;
      notify = true;
    }
  }
  if (want_state) {
    std::string json = build_state_json(m);
    std::lock_guard<std::mutex> lock(m.mutex);
    m.state_json = std::move(json);
    m.state_wanted = false;
    ++m.state_serial;
    notify = true;
  }
  if (notify) m.ready.notify_all();
}

void register_endpoints(esphome::web_server_idf::AsyncWebServer &server) {
  static bool registered = false;
  if (registered) return;
  server.addHandler(new DebugRemoteHandler());
  registered = true;
}

void register_state_section(const char *name, StateSectionWriter writer) {
  Module &m = module();
  if (name == nullptr || writer == nullptr) return;
  for (size_t i = 0; i < m.section_count; ++i) {
    if (std::strcmp(m.sections[i].name, name) == 0) {
      m.sections[i].writer = writer;
      return;
    }
  }
  if (m.section_count == m.sections.size()) {
    ESP_LOGW(TAG, "No room for state section %s", name);
    return;
  }
  m.sections[m.section_count++] = StateSection{name, writer};
}

}  // namespace espdesktop::debug_remote

#endif  // ESPDESKTOP_DEBUG_REMOTE && USE_LVGL && USE_WEBSERVER
