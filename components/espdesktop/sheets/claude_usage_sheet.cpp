// The Claude usage sheet (phase P6, mock-up 07), sheet "claude_usage".
//
// Clay gradient. Top row: close, "Claude usage" with "updated HH:MM" (the
// panel-local time of the data) under it, refresh at the right
// (info.claude_usage.refresh; "Updating..." until new data or 10 s). Three
// dark glass rows: the current session (5-hour window), this week for all
// models, and this week for one model family (the companion's label, "Fable"
// by default). Each row: an upper-case label, a line with the reset time, the
// percentage at the right and a bar (clay; amber from 80 %, red from 95 %).
// A part the companion does not know keeps its row with "–" and "Not
// available"; with no data at all the subtitle says how to get some.
//
// "resets in ..." is worked out on the panel from the reset time and its own
// clock; the tick rewrites only texts that changed (at most once a minute).

#include "claude_usage_sheet.h"

#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>

#include "app_popup_logic.h"
#include "sheet.h"
#include "sheet_ui.h"

#include "esphome/components/espdesktop/companion_runtime_access.h"
#include "esphome/components/espdesktop/info_feed.h"
#include "esphome/components/espdesktop/widget_card_internal.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace espdesktop::sheets {
namespace {

constexpr const char *const TAG = "claude_usage";
constexpr uint32_t TICK_MS = 1000;
constexpr uint32_t REFRESH_WAIT_MS = 10000;

// Mock-up 07 at 480 px.
constexpr int32_t ROW_X = 12;
constexpr int32_t ROW_WIDTH = 456;
constexpr int32_t ROW_Y[3] = {68, 202, 336};
constexpr int32_t ROW_HEIGHT = 124;
constexpr int32_t INSET = 18;
constexpr int32_t LABEL_CENTRE = 28;   // from the row's top
constexpr int32_t LINE_CENTRE = 53;
constexpr int32_t NUMBER_CENTRE = 40;
constexpr int32_t BAR_TOP = 82;
constexpr int32_t BAR_HEIGHT = 12;
constexpr int32_t BAR_WIDTH = ROW_WIDTH - 2 * INSET;
constexpr int32_t TEXT_WIDTH = 318;    // label / line column, clear of the number

struct Row {
  lv_obj_t *label{nullptr};
  lv_obj_t *line{nullptr};
  lv_obj_t *number{nullptr};
  lv_obj_t *percent{nullptr};
  lv_obj_t *fill{nullptr};
  uint32_t drawn_colour{0};
  int32_t drawn_width{-1};
};

struct Ui {
  TopRow top{};
  std::array<Row, 3> rows{};
};

struct UsageSheet {
  SheetId id{NO_SHEET};
  Ui ui{};
  bool updating{false};
  uint32_t updating_since{0};
  uint32_t updating_revision{0};
};

UsageSheet &sheet() {
  static UsageSheet instance;
  return instance;
}

std::string upper(std::string text) {
  for (char &c : text)
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
  return text;
}

void on_refresh(lv_event_t *) {
  UsageSheet &s = sheet();
  if (!info::request(info::Kind::CLAUDE_USAGE, "refresh")) {
    ESP_LOGD(TAG, "Refresh not sent (companion not connected)");
    return;
  }
  s.updating = true;
  s.updating_since = esphome::millis();
  s.updating_revision = info::store().claude_usage.revision;
  tick_soon();
}

lv_obj_t *left_line(lv_obj_t *parent, const lv_font_t *font, int32_t centre, TextTone tone) {
  lv_obj_t *l = label(parent, font, "", tone);
  if (!l) return nullptr;
  single_line(l, TEXT_WIDTH, LV_TEXT_ALIGN_LEFT);
  place(l, INSET, centre - line_height(font) / 2);
  return l;
}

void build(lv_obj_t *root) {
  UsageSheet &s = sheet();
  Ui &ui = s.ui;
  const Fonts &f = fonts();
  ui.top = top_row(root, "Claude usage", "", ICON_REFRESH, on_refresh);
  for (size_t i = 0; i < ui.rows.size(); ++i) {
    Row &r = ui.rows[i];
    lv_obj_t *panel = glass_panel(root, ROW_X, ROW_Y[i], ROW_WIDTH, ROW_HEIGHT, true);
    if (!panel) continue;
    r.label = left_line(panel, f.small, LABEL_CENTRE, TextTone::SECONDARY);
    if (r.label) lv_obj_set_style_text_letter_space(r.label, 1, LV_PART_MAIN);
    r.line = left_line(panel, f.small, LINE_CENTRE, TextTone::SECONDARY);
    r.percent = label(panel, f.small, "%", TextTone::SECONDARY);
    r.number = label(panel, f.display_small, "");
    // Track and fill.
    lv_obj_t *track = box(panel);
    if (track) {
      place(track, INSET, BAR_TOP, BAR_WIDTH, BAR_HEIGHT);
      lv_obj_set_style_radius(track, BAR_HEIGHT / 2, LV_PART_MAIN);
      lv_obj_set_style_bg_color(track, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
      lv_obj_set_style_bg_opa(track, 38, LV_PART_MAIN);
      r.fill = box(track);
      if (r.fill) {
        lv_obj_set_style_radius(r.fill, BAR_HEIGHT / 2, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(r.fill, LV_OPA_COVER, LV_PART_MAIN);
        place(r.fill, 0, 0, BAR_HEIGHT, BAR_HEIGHT);
        set_hidden(r.fill, true);
      }
    }
  }
}

// Number at the right edge with the small "%" after it, both on one baseline.
void place_number(Row &r, const char *text, bool show_percent) {
  if (!r.number || !r.percent) return;
  const Fonts &f = fonts();
  set_text(r.number, text);
  set_hidden(r.percent, !show_percent);
  const int32_t percent_width = show_percent ? text_width(f.small, "%") + 2 : 0;
  const int32_t number_width = text_width(f.display_small, text);
  const int32_t right = ROW_WIDTH - INSET;
  const int32_t number_top = NUMBER_CENTRE - line_height(f.display_small) / 2;
  const int32_t baseline = number_top + (line_height(f.display_small) - f.display_small->base_line);
  place(r.number, right - percent_width - number_width, number_top);
  place(r.percent, right - percent_width + 2, baseline - (line_height(f.small) - f.small->base_line));
}

void render_row(Row &r, const std::string &label_text, uint8_t percent, uint32_t resets_at, const char *prefix,
                uint32_t now, bool use_12h) {
  set_text(r.label, upper(label_text).c_str());
  if (percent == info::NO_PERCENT) {
    set_text(r.line, "Not available");
    place_number(r, "\xE2\x80\x93", false);
    set_hidden(r.fill, true);
    r.drawn_width = -1;
    return;
  }
  std::string line = prefix;
  if (resets_at != 0 && now != 0) {
    const time_t at = static_cast<time_t>(resets_at);
    struct tm local {};
    localtime_r(&at, &local);
    if (!line.empty()) line += " \xC2\xB7 ";
    line += app_popup::reset_text(now, resets_at, local.tm_wday, local.tm_hour, local.tm_min, use_12h);
  }
  set_text(r.line, line.c_str());
  place_number(r, std::to_string(percent).c_str(), true);
  if (!r.fill) return;
  const uint32_t colour = app_popup::usage_bar_colour(percent);
  int32_t width = BAR_WIDTH * static_cast<int32_t>(percent) / 100;
  if (width > 0 && width < BAR_HEIGHT) width = BAR_HEIGHT;
  set_hidden(r.fill, width == 0);
  if (width != r.drawn_width) {
    lv_obj_set_width(r.fill, width > 0 ? width : BAR_HEIGHT);
    r.drawn_width = width;
  }
  if (colour != r.drawn_colour) {
    lv_obj_set_style_bg_color(r.fill, lv_color_hex(colour), LV_PART_MAIN);
    r.drawn_colour = colour;
  }
}

void render(UsageSheet &s, uint32_t now_ms) {
  Ui &ui = s.ui;
  const auto &slot = info::store().claude_usage;
  if (s.updating && (slot.revision != s.updating_revision || now_ms - s.updating_since >= REFRESH_WAIT_MS))
    s.updating = false;
  const bool connected = companion_runtime_service().connected();
  set_hidden(ui.top.right, !connected);
  const uint32_t now = info::epoch_now();
  const bool use_12h = widgets::panel_uses_12h();
  info::ClaudeUsage empty{};
  const info::ClaudeUsage &u = slot.have ? slot.data : empty;
  const bool any = u.session_percent != info::NO_PERCENT || u.week_percent != info::NO_PERCENT ||
                   u.model_week_percent != info::NO_PERCENT;

  std::string subtitle;
  if (s.updating) {
    subtitle = "Updating...";
  } else if (!slot.have || !any) {
    subtitle = "Open Claude Code on the computer to update";
  } else if (u.updated != 0) {
    const time_t at = static_cast<time_t>(u.updated);
    struct tm local {};
    localtime_r(&at, &local);
    char buffer[24];
    if (use_12h)
      std::snprintf(buffer, sizeof(buffer), "updated %d:%02d %s", local.tm_hour % 12 == 0 ? 12 : local.tm_hour % 12,
                    local.tm_min, local.tm_hour < 12 ? "AM" : "PM");
    else
      std::snprintf(buffer, sizeof(buffer), "updated %02d:%02d", local.tm_hour, local.tm_min);
    subtitle = buffer;
  }
  set_text(ui.top.subtitle, subtitle.c_str());

  render_row(ui.rows[0], "Current session", u.session_percent, u.session_resets_at, "5-hour window", now, use_12h);
  render_row(ui.rows[1], "This week \xC2\xB7 all models", u.week_percent, u.week_resets_at, "", now, use_12h);
  const std::string model = u.model_week_label.empty() ? std::string("Fable") : std::string(u.model_week_label.c_str());
  render_row(ui.rows[2], "This week \xC2\xB7 " + model, u.model_week_percent, u.model_week_resets_at, "", now,
             use_12h);
}

void on_open(OpenReason) { sheet().updating = false; }

void on_close(CloseReason) { sheet().ui = Ui{}; }

uint32_t on_tick(uint32_t now_ms) {
  UsageSheet &s = sheet();
  render(s, now_ms);
  return TICK_MS;
}

// First frame: draw at once (the tick's first call is a period later).
void build_and_render(lv_obj_t *root) {
  build(root);
  render(sheet(), esphome::millis());
}

}  // namespace

void register_claude_usage_sheet() {
  SheetDef def;
  def.name = "claude_usage";
  def.background = Background::CLAY;
  def.build = build_and_render;
  def.on_open = on_open;
  def.on_close = on_close;
  def.on_tick = on_tick;
  def.tick_period_ms = TICK_MS;
  UsageSheet &s = sheet();
  s.id = register_sheet(def);
  if (s.id != NO_SHEET) info::register_consumer(info::Kind::CLAUDE_USAGE);
}

}  // namespace espdesktop::sheets
