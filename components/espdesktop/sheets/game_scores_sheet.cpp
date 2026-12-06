// "Best scores": see game_scores_sheet.h.

#include "game_scores_sheet.h"

#include <array>
#include <cstdio>

#include "games_common.h"
#include "sheet.h"
#include "sheet_ui.h"
#include "tools_sheet.h"

#include "esphome/core/hal.h"

namespace espdesktop::sheets {
namespace {

constexpr const char *ICON_STAR = "\U000F04D2";  // star-outline, card icon set
constexpr uint32_t CONFIRM_MS = 4000;             // the second tap must come within this
constexpr int32_t PANEL_Y = CONTENT_TOP + 8;
constexpr int32_t ROW_HEIGHT = 64;
constexpr int32_t ROW_X = 22;
constexpr int32_t BUTTON_WIDTH = 300;
constexpr int32_t BUTTON_HEIGHT = 56;

struct Row {
  const char *name;
  games::BestKey key;
  const char *unit;  // after the number
};
constexpr std::array<Row, 3> ROWS{{
    {"Merge", games::BestKey::MERGE, " points"},
    {"Snake", games::BestKey::SNAKE, " points"},
    {"Pairs", games::BestKey::PAIRS, " moves"},
}};

enum class Phase : uint8_t { IDLE, ASKING, DONE, FAILED };

struct Ui {
  std::array<lv_obj_t *, ROWS.size()> values{};
  lv_obj_t *button{nullptr};
  lv_obj_t *note{nullptr};
};

struct ScoresSheet {
  Ui ui;
  Phase phase{Phase::IDLE};
  uint32_t asked_at{0};
};

ScoresSheet &state() {
  static ScoresSheet instance;
  return instance;
}

void render(ScoresSheet &s) {
  Ui &ui = s.ui;
  for (size_t i = 0; i < ROWS.size(); ++i) {
    const uint32_t best = games::best(ROWS[i].key);
    char text[40];
    if (best == 0) {
      std::snprintf(text, sizeof(text), "No score yet");
    } else {
      char number[20];
      games::format_count(number, sizeof(number), best);
      std::snprintf(text, sizeof(text), "%s%s", number, ROWS[i].unit);
    }
    set_text(ui.values[i], text);
  }
  const char *button = s.phase == Phase::ASKING ? "Tap again to reset" : "Reset best scores";
  set_text(button_label(ui.button), button);
  const char *note = s.phase == Phase::ASKING ? "This cannot be undone."
                     : s.phase == Phase::DONE ? "Best scores reset."
                     : s.phase == Phase::FAILED ? "Could not reset. Try again."
                                                : "";
  set_text(ui.note, note);
}

void on_reset(lv_event_t *) {
  ScoresSheet &s = state();
  const uint32_t now = esphome::millis();
  if (s.phase == Phase::ASKING && now - s.asked_at < CONFIRM_MS) {
    s.phase = games::reset_bests() ? Phase::DONE : Phase::FAILED;
  } else {
    s.phase = Phase::ASKING;
    s.asked_at = now;
    tick_soon();
  }
  render(s);
}

void build(lv_obj_t *root) {
  ScoresSheet &s = state();
  s.ui = Ui{};
  s.phase = Phase::IDLE;
  top_row(root, "Best scores");
  const int32_t panel_height = 12 + ROW_HEIGHT * static_cast<int32_t>(ROWS.size()) + 12;
  lv_obj_t *panel = glass_panel(root, CONTENT_X, PANEL_Y, CONTENT_WIDTH, panel_height, true);
  if (panel) {
    for (size_t i = 0; i < ROWS.size(); ++i) {
      const int32_t centre = 12 + ROW_HEIGHT * static_cast<int32_t>(i) + ROW_HEIGHT / 2;
      lv_obj_t *name = label(panel, fonts().body, ROWS[i].name);
      place(name, ROW_X, centre - line_height(fonts().body) / 2);
      lv_obj_t *value = label(panel, fonts().body, "", TextTone::SECONDARY);
      single_line(value, CONTENT_WIDTH - 2 * ROW_X - 120, LV_TEXT_ALIGN_RIGHT);
      place(value, 120 + ROW_X, centre - line_height(fonts().body) / 2);
      s.ui.values[i] = value;
    }
  }
  const int32_t button_y = PANEL_Y + panel_height + 28;
  s.ui.button = key_button(root, "Reset best scores", KeyStyle::LIGHT, on_reset);
  place(s.ui.button, (SHEET_SIDE - BUTTON_WIDTH) / 2, button_y, BUTTON_WIDTH, BUTTON_HEIGHT);
  s.ui.note = label(root, fonts().small, "", TextTone::SECONDARY);
  single_line(s.ui.note, CONTENT_WIDTH, LV_TEXT_ALIGN_CENTER);
  place(s.ui.note, CONTENT_X, button_y + BUTTON_HEIGHT + 14);
  render(s);
}

void on_close(CloseReason) {
  ScoresSheet &s = state();
  s.ui = Ui{};
  s.phase = Phase::IDLE;
}

// Only while asking: the question goes away by itself.
uint32_t on_tick(uint32_t now) {
  ScoresSheet &s = state();
  if (s.phase == Phase::ASKING && now - s.asked_at >= CONFIRM_MS) {
    s.phase = Phase::IDLE;
    render(s);
  }
  return 500;
}

}  // namespace

void register_game_scores_sheet() {
  SheetDef def;
  def.name = "game_scores";
  def.background = Background::WARM;
  def.build = build;
  def.on_close = on_close;
  def.on_tick = on_tick;
  def.tick_period_ms = 500;
  if (register_sheet(def) == NO_SHEET) return;
  register_tool({"game_scores", "Best scores", ICON_STAR, 45});
}

}  // namespace espdesktop::sheets
