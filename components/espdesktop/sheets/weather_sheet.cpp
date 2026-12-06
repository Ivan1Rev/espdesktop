// The weather sheet (phase P3, mock-up 08).
//
// Sky gradient. Top row: close, the place with "Sunny · feels like 25°" under
// it, refresh at the right (asks the companion with info.weather.refresh; the
// subtitle says "Updating..." until new data arrives or 10 s pass). The
// temperature big in the middle. Three glass boxes: Yesterday, Today (lighter
// glass), Tomorrow, each with its icon, "high° low°", wording and chance of
// rain. A dark glass strip with six hours ("Now" first).
//
// Everything is static between updates: the tick only looks at the store's
// revision (and the 10 s refresh wait) once a second, and the setters write
// only what changed.

#include "weather_sheet.h"

#include <array>
#include <cstdint>
#include <string>

#include "sheet.h"
#include "sheet_ui.h"

#include "esphome/components/espdesktop/companion_runtime_access.h"
#include "esphome/components/espdesktop/info_feed.h"
#include "esphome/components/espdesktop/weather_logic.h"
#include "esphome/components/espdesktop/widget_card_internal.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace espdesktop::sheets {
namespace {

constexpr const char *const TAG = "weather";
constexpr uint32_t REFRESH_WAIT_MS = 10000;
constexpr uint32_t TICK_MS = 1000;

// Mock-up 08 at 480 px.
constexpr int32_t TEMP_BASELINE = 128;
constexpr int32_t BOX_Y = 158;
constexpr int32_t BOX_HEIGHT = 167;
constexpr int32_t BOX_WIDTH = 146;
constexpr int32_t BOX_X[3] = {12, 167, 322};
constexpr int32_t STRIP_Y = 339;
constexpr int32_t STRIP_HEIGHT = 128;
constexpr int32_t HOUR_FIRST_X = 45;  // centre of the first hour, inside the strip
constexpr int32_t HOUR_PITCH = 73;

struct DayBox {
  lv_obj_t *panel{nullptr};
  lv_obj_t *label{nullptr};
  lv_obj_t *icon{nullptr};
  lv_obj_t *high{nullptr};
  lv_obj_t *low{nullptr};
  lv_obj_t *condition{nullptr};
  lv_obj_t *rain{nullptr};
};

struct HourColumn {
  lv_obj_t *label{nullptr};
  lv_obj_t *icon{nullptr};
  lv_obj_t *temp{nullptr};
};

struct Ui {
  TopRow top{};
  lv_obj_t *temp{nullptr};
  std::array<DayBox, 3> days{};
  lv_obj_t *strip{nullptr};
  std::array<HourColumn, 6> hours{};
  lv_obj_t *message{nullptr};  // no data
  lv_obj_t *hint{nullptr};
};

struct WeatherSheet {
  SheetId id{NO_SHEET};
  Ui ui{};
  uint32_t drawn_revision{0};
  bool drawn_stale{false};
  bool drawn_connected{false};
  bool drawn_updating{false};
  bool drawn{false};
  bool updating{false};
  uint32_t updating_since{0};
  uint32_t updating_revision{0};
};

WeatherSheet &sheet() {
  static WeatherSheet instance;
  return instance;
}

// A one-line label of `width` px centred on (cx, cy).
lv_obj_t *centred(lv_obj_t *parent, const lv_font_t *font, int32_t cx, int32_t cy, int32_t width,
                  TextTone tone = TextTone::INHERIT) {
  lv_obj_t *l = label(parent, font, "", tone);
  if (!l) return nullptr;
  single_line(l, width, LV_TEXT_ALIGN_CENTER);
  place(l, cx - width / 2, cy - line_height(font) / 2);
  return l;
}

void set_colour(lv_obj_t *obj, uint32_t rgb) {
  if (obj) lv_obj_set_style_text_color(obj, lv_color_hex(rgb), LV_PART_MAIN);
}

void on_refresh(lv_event_t *) {
  WeatherSheet &s = sheet();
  if (!info::request(info::Kind::WEATHER, "refresh")) {
    ESP_LOGD(TAG, "Refresh not sent (companion not connected)");
    return;
  }
  s.updating = true;
  s.updating_since = esphome::millis();
  s.updating_revision = info::store().weather.revision;
  tick_soon();
}

void refresh(WeatherSheet &s, uint32_t now_ms);

void build(lv_obj_t *root) {
  WeatherSheet &s = sheet();
  Ui &ui = s.ui;
  const Fonts &f = fonts();
  const lv_font_t *icon_small = f.icon_status ? f.icon_status : f.icon_small;
  const lv_font_t *huge = f.huge ? f.huge : f.display;

  ui.top = top_row(root, "Weather", "", ICON_REFRESH, on_refresh);

  ui.temp = label(root, huge, "");
  single_line(ui.temp, 300, LV_TEXT_ALIGN_CENTER);
  place(ui.temp, 90, TEMP_BASELINE - (line_height(huge) - huge->base_line));

  for (size_t i = 0; i < ui.days.size(); ++i) {
    DayBox &d = ui.days[i];
    d.panel = glass_panel(root, BOX_X[i], BOX_Y, BOX_WIDTH, BOX_HEIGHT, i != 1);
    if (!d.panel) continue;
    if (i == 1) {
      // Today: lighter glass (mock-up 08).
      lv_obj_set_style_bg_opa(d.panel, 64, LV_PART_MAIN);
      lv_obj_set_style_border_opa(d.panel, 102, LV_PART_MAIN);
    }
    const int32_t cx = BOX_WIDTH / 2 - 1;
    d.label = centred(d.panel, f.small, cx, 20, BOX_WIDTH - 12, i == 1 ? TextTone::INHERIT : TextTone::SECONDARY);
    if (d.label) lv_obj_set_style_text_letter_space(d.label, 1, LV_PART_MAIN);
    d.icon = label(d.panel, f.icon, "");
    if (d.icon) place(d.icon, 8, 60 - line_height(f.icon) / 2);
    d.high = label(d.panel, f.title, "");
    d.low = label(d.panel, f.body, "", TextTone::SECONDARY);
    d.condition = centred(d.panel, f.small, cx, 129, BOX_WIDTH - 12);
    d.rain = centred(d.panel, f.small, cx, 148, BOX_WIDTH - 12, TextTone::SECONDARY);
  }

  ui.strip = glass_panel(root, CONTENT_X, STRIP_Y, CONTENT_WIDTH, STRIP_HEIGHT, true);
  for (size_t i = 0; i < ui.hours.size() && ui.strip; ++i) {
    HourColumn &h = ui.hours[i];
    const int32_t cx = HOUR_FIRST_X + static_cast<int32_t>(i) * HOUR_PITCH;
    h.label = centred(ui.strip, f.small, cx, 19, 70, TextTone::SECONDARY);
    h.icon = centred(ui.strip, icon_small, cx, 55, 40);
    h.temp = centred(ui.strip, f.body, cx, 90, 70);
  }

  ui.message = centred(root, f.body, SHEET_SIDE / 2, 220, CONTENT_WIDTH);
  ui.hint = label(root, f.small, "", TextTone::SECONDARY);
  if (ui.hint) {
    lv_label_set_long_mode(ui.hint, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(ui.hint, 380);
    lv_obj_set_style_text_align(ui.hint, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    place(ui.hint, 50, 250);
  }
  s.drawn = false;
  refresh(s, esphome::millis());
}

// The high in the title font and the low smaller, on one baseline, centred
// together at y 102 of the box.
void place_temps(DayBox &d) {
  const Fonts &f = fonts();
  if (!d.high || !d.low) return;
  const char *high = lv_label_get_text(d.high);
  const char *low = lv_label_get_text(d.low);
  const int32_t gap = 10;
  const int32_t wh = text_width(f.title, high), wl = text_width(f.body, low);
  const int32_t left = (BOX_WIDTH - 2 - wh - gap - wl) / 2;
  const int32_t baseline = 114;
  place(d.high, left, baseline - (line_height(f.title) - f.title->base_line));
  place(d.low, left + wh + gap, baseline - (line_height(f.body) - f.body->base_line));
}

void render(WeatherSheet &s) {
  Ui &ui = s.ui;
  const auto &slot = info::store().weather;
  const bool stale = info::weather_stale();
  const bool have = slot.have;

  set_hidden(ui.temp, !have);
  for (DayBox &d : ui.days) set_hidden(d.panel, !have);
  set_hidden(ui.strip, !have);
  set_hidden(ui.message, have);
  set_hidden(ui.hint, have);
  set_hidden(ui.top.right, !companion_runtime_service().connected());

  if (!have) {
    set_text(ui.top.title, "Weather");
    set_text(ui.top.subtitle, s.updating ? "Updating..." : "No weather data");
    set_text(ui.message, "No weather data yet");
    set_text(ui.hint, companion_runtime_service().connected()
                          ? "Waiting for the desktop companion to send the forecast for the place in its settings."
                          : "The forecast comes from the desktop companion on your computer. It is not connected.");
    return;
  }

  const info::Weather &w = slot.data;
  set_text(ui.top.title, w.location.empty() ? "Weather" : w.location.c_str());
  std::string subtitle;
  if (s.updating) {
    subtitle = "Updating...";
  } else {
    subtitle = weather::feels_line(w);
    if (stale) {
      const uint32_t epoch = info::epoch_now();
      subtitle += " \xC2\xB7 ";
      subtitle += epoch > w.updated && w.updated != 0 ? weather::age_text(epoch - w.updated) : std::string("old");
    }
  }
  set_text(ui.top.subtitle, subtitle.c_str());
  set_text(ui.temp, weather::degrees(w.temp).c_str());
  // Stale: the big number dimmed, so it never looks live.
  if (ui.temp) lv_obj_set_style_text_opa(ui.temp, stale ? 140 : LV_OPA_COVER, LV_PART_MAIN);

  for (size_t i = 0; i < ui.days.size(); ++i) {
    DayBox &d = ui.days[i];
    const int offset = static_cast<int>(i) - 1;
    set_text(d.label, weather::day_label_caps(offset));
    const info::WeatherDay *day = w.day(offset);
    if (!day) {
      set_text(d.icon, "");
      set_text(d.high, "--");
      set_text(d.low, "");
      set_text(d.condition, "");
      set_text(d.rain, "");
      place_temps(d);
      continue;
    }
    const weather::Look look = weather::look(day->code, true);
    set_text(d.icon, look.icon);
    set_colour(d.icon, look.sun ? weather::SUN_YELLOW : COLOR_TEXT);
    set_text(d.high, weather::degrees(day->high).c_str());
    set_text(d.low, weather::degrees(day->low).c_str());
    set_text(d.condition, look.text);
    set_text(d.rain, weather::rain_line(day->rain).c_str());
    place_temps(d);
  }

  const bool use_12h = widgets::panel_uses_12h();
  for (size_t i = 0; i < ui.hours.size(); ++i) {
    HourColumn &h = ui.hours[i];
    const bool present = i < w.hour_count;
    set_hidden(h.label, !present);
    set_hidden(h.icon, !present);
    set_hidden(h.temp, !present);
    if (!present) continue;
    const info::WeatherHour &hour = w.hours[i];
    const weather::Look look = weather::look(hour.code, hour.is_day);
    set_text(h.label, weather::hour_label(i, hour.hour, use_12h).c_str());
    set_text(h.icon, look.icon);
    set_colour(h.icon, look.sun ? weather::SUN_YELLOW : COLOR_TEXT);
    set_text(h.temp, weather::degrees(hour.temp).c_str());
  }
}

void on_open(OpenReason) {
  WeatherSheet &s = sheet();
  s.updating = false;
}

void on_close(CloseReason) {
  WeatherSheet &s = sheet();
  s.ui = Ui{};
  s.drawn = false;
}

void refresh(WeatherSheet &s, uint32_t now_ms) {
  const auto &slot = info::store().weather;
  if (s.updating && (slot.revision != s.updating_revision || now_ms - s.updating_since >= REFRESH_WAIT_MS))
    s.updating = false;
  const bool stale = info::weather_stale();
  const bool connected = companion_runtime_service().connected();
  if (!s.drawn || slot.revision != s.drawn_revision || stale != s.drawn_stale || connected != s.drawn_connected ||
      s.updating != s.drawn_updating) {
    render(s);
    s.drawn = true;
    s.drawn_revision = slot.revision;
    s.drawn_stale = stale;
    s.drawn_connected = connected;
    s.drawn_updating = s.updating;
  }
}

uint32_t on_tick(uint32_t now_ms) {
  refresh(sheet(), now_ms);
  return TICK_MS;
}

}  // namespace

void register_weather_sheet() {
  SheetDef def;
  def.name = "weather";
  def.background = Background::SKY;
  def.build = build;
  def.on_open = on_open;
  def.on_close = on_close;
  def.on_tick = on_tick;
  def.tick_period_ms = TICK_MS;
  WeatherSheet &s = sheet();
  s.id = register_sheet(def);
  // This build can show the weather: the panel asks the companion for it.
  if (s.id != NO_SHEET) info::register_consumer(info::Kind::WEATHER);
}

}  // namespace espdesktop::sheets
