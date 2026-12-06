#include "pairs_sheet.h"

#include <cstdio>
#include <string>

#include "games_common.h"
#include "pairs_logic.h"
#include "sheet_ui.h"
#include "tools_sheet.h"

#include "esphome/core/hal.h"

namespace espdesktop::sheets {
namespace {

using pairs::TileState;

// 4 x 4 tiles of 108 x 94 px with 8 px gaps fill x 12..468, y 66..466.
constexpr int32_t TILE_WIDTH = 108;
constexpr int32_t TILE_HEIGHT = 94;
constexpr int32_t TILE_GAP = 8;
constexpr int32_t GRID_X = CONTENT_X;
constexpr int32_t GRID_Y = CONTENT_TOP;
constexpr int32_t OVERLAY_WIDTH = 320;
constexpr int32_t OVERLAY_HEIGHT = 176;
constexpr int32_t OVERLAY_BUTTON_HEIGHT = 52;
constexpr uint32_t IDLE_TICK_MS = 500;

// Launcher icon: mdi-content-duplicate (card icon set).
constexpr const char *ICON_PAIRS = "\U000F0191";

// Eight clearly different pictures of the 44 px card icon set, each with its
// own colour.
struct Picture {
  const char *glyph;
  uint32_t colour;
};
constexpr Picture PICTURES[pairs::KINDS] = {
    {"\U000F0599", 0xFFB340},  // weather-sunny, amber
    {"\U000F075A", 0xFF6F86},  // music, pink
    {"\U000F0035", 0xFF5E57},  // apple, red
    {"\U000F14ED", 0x6AA9FF},  // car-outline, blue
    {"\U000F167A", 0x4FD1E8},  // robot-outline, cyan
    {"\U000F0177", 0xFFFFFF},  // coffee-to-go, white
    {"\U000F052C", 0xB98CFF},  // train, violet
    {"\U000F03D8", 0x34D17B},  // palette, green
};

constexpr uint8_t NOT_DRAWN = 0xFF;

struct Ui {
  lv_obj_t *subtitle{nullptr};
  lv_obj_t *tiles[pairs::TILES]{};
  lv_obj_t *icons[pairs::TILES]{};
  uint8_t shown[pairs::TILES]{};
  lv_obj_t *overlay{nullptr};
  lv_obj_t *overlay_title{nullptr};
  lv_obj_t *overlay_line{nullptr};
};

struct PairsSheet {
  pairs::Game game{};
  bool started{false};
  bool best_stored{false};
  Ui ui{};
};

PairsSheet &state() {
  static PairsSheet instance;
  return instance;
}

void style_tile(lv_obj_t *tile, lv_obj_t *icon, TileState st, uint8_t picture) {
  if (!tile) return;
  switch (st) {
    case TileState::HIDDEN:
      lv_obj_remove_local_style_prop(tile, LV_STYLE_BG_COLOR, LV_PART_MAIN);
      lv_obj_remove_local_style_prop(tile, LV_STYLE_BG_OPA, LV_PART_MAIN);
      break;
    case TileState::OPEN:
      lv_obj_set_style_bg_color(tile, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
      lv_obj_set_style_bg_opa(tile, 56, LV_PART_MAIN);  // white 22 %
      break;
    case TileState::MATCHED:
      lv_obj_set_style_bg_color(tile, lv_color_hex(games::COLOR_MINT), LV_PART_MAIN);
      lv_obj_set_style_bg_opa(tile, 82, LV_PART_MAIN);  // mint 32 %
      break;
  }
  if (!icon) return;
  if (st == TileState::HIDDEN) {
    set_hidden(icon, true);
    return;
  }
  const Picture &p = PICTURES[picture % pairs::KINDS];
  lv_obj_set_style_text_color(icon, lv_color_hex(p.colour), LV_PART_MAIN);
  set_text(icon, p.glyph);
  lv_obj_center(icon);
  set_hidden(icon, false);
}

void render(PairsSheet &s) {
  Ui &ui = s.ui;
  if (!ui.subtitle) return;
  for (int i = 0; i < pairs::TILES; ++i) {
    const auto st = static_cast<uint8_t>(s.game.state(i));
    if (ui.shown[i] == st) continue;
    ui.shown[i] = st;
    style_tile(ui.tiles[i], ui.icons[i], s.game.state(i), s.game.picture(i));
  }
  const uint32_t stored = games::best(games::BestKey::PAIRS);
  char line[64];
  games::stat_line(line, sizeof(line), "Moves", s.game.moves(), "Best", stored, stored != 0);
  set_text(ui.subtitle, line);
  const bool solved = s.game.solved();
  set_hidden(ui.overlay, !solved);
  if (solved) {
    char text[40];
    std::snprintf(text, sizeof(text), "Solved in %u moves", static_cast<unsigned>(s.game.moves()));
    set_text(ui.overlay_title, text);
    set_text(ui.overlay_line, s.game.moves() <= stored ? "Your best so far" : "");
  }
}

void new_game(PairsSheet &s) {
  s.game.reset(pairs::shuffled_deck([] { return games::random32(); }));
  s.started = true;
  s.best_stored = false;
}

void on_tile_tap(lv_event_t *event) {
  PairsSheet &s = state();
  const auto tile = static_cast<int>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  const pairs::TapResult r = s.game.tap(tile, esphome::millis());
  if (r == pairs::TapResult::IGNORED) return;
  if (r == pairs::TapResult::MISMATCH) tick_soon();
  if (s.game.solved() && !s.best_stored) {
    s.best_stored = true;
    const uint32_t stored = games::best(games::BestKey::PAIRS);
    if (stored == 0 || s.game.moves() < stored) games::store_best(games::BestKey::PAIRS, s.game.moves());
  }
  render(s);
}

void on_new_game(lv_event_t *) {
  PairsSheet &s = state();
  new_game(s);
  render(s);
}

uint32_t on_tick(uint32_t now) {
  PairsSheet &s = state();
  if (s.game.settle(now)) render(s);
  const uint32_t wait = s.game.settle_in(now);
  return wait ? wait : IDLE_TICK_MS;
}

void build(lv_obj_t *root) {
  PairsSheet &s = state();
  if (!s.started) new_game(s);
  s.game.settle(esphome::millis());
  Ui &ui = s.ui;
  ui = Ui{};
  const TopRow row = top_row(root, "Pairs", " ", ICON_REFRESH, on_new_game);
  ui.subtitle = row.subtitle;
  for (int i = 0; i < pairs::TILES; ++i) {
    const int32_t x = GRID_X + (i % 4) * (TILE_WIDTH + TILE_GAP);
    const int32_t y = GRID_Y + (i / 4) * (TILE_HEIGHT + TILE_GAP);
    ui.tiles[i] = glass_tile(root, x, y, TILE_WIDTH, TILE_HEIGHT, on_tile_tap,
                             reinterpret_cast<void *>(static_cast<uintptr_t>(i)));
    ui.icons[i] = ui.tiles[i] ? label(ui.tiles[i], fonts().icon, "") : nullptr;
    if (ui.icons[i]) lv_obj_add_flag(ui.icons[i], LV_OBJ_FLAG_HIDDEN);
    ui.shown[i] = NOT_DRAWN;
  }
  ui.overlay = glass_panel(root, (SHEET_SIDE - OVERLAY_WIDTH) / 2, GRID_Y + (4 * TILE_HEIGHT + 3 * TILE_GAP - OVERLAY_HEIGHT) / 2,
                           OVERLAY_WIDTH, OVERLAY_HEIGHT, true);
  if (ui.overlay) {
    lv_obj_set_style_bg_color(ui.overlay, lv_color_hex(0x1B1418), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(ui.overlay, 248, LV_PART_MAIN);
    lv_obj_set_clickable(ui.overlay, true);
    ui.overlay_title = label(ui.overlay, fonts().body, "");
    single_line(ui.overlay_title, OVERLAY_WIDTH - 24, LV_TEXT_ALIGN_CENTER);
    place(ui.overlay_title, 12, 26);
    ui.overlay_line = label(ui.overlay, fonts().small, "", TextTone::SECONDARY);
    single_line(ui.overlay_line, OVERLAY_WIDTH - 24, LV_TEXT_ALIGN_CENTER);
    place(ui.overlay_line, 12, 26 + line_height(fonts().body) + 6);
    lv_obj_t *again = key_button(ui.overlay, "Play again", KeyStyle::PRIMARY, on_new_game);
    place(again, (OVERLAY_WIDTH - 200) / 2, OVERLAY_HEIGHT - 16 - OVERLAY_BUTTON_HEIGHT, 200, OVERLAY_BUTTON_HEIGHT);
    lv_obj_add_flag(ui.overlay, LV_OBJ_FLAG_HIDDEN);
  }
  render(s);
}

void on_close(CloseReason) { state().ui = Ui{}; }

void describe_game(std::string &json) {
  const PairsSheet &s = state();
  json += "{\"moves\":" + std::to_string(s.game.moves());
  json += ",\"best\":" + std::to_string(games::best(games::BestKey::PAIRS));
  json += ",\"matched\":" + std::to_string(s.game.matched_pairs());
  json += ",\"waiting\":";
  json += s.game.waiting() ? "true" : "false";
  json += ",\"solved\":";
  json += s.game.solved() ? "true" : "false";
  // h = face down, o = open, m = matched (the pictures are not given away).
  json += ",\"tiles\":\"";
  for (int i = 0; i < pairs::TILES; ++i) {
    const TileState st = s.game.state(i);
    json += st == TileState::HIDDEN ? 'h' : st == TileState::OPEN ? 'o' : 'm';
  }
  json += "\"}";
}

}  // namespace

void register_pairs_sheet() {
  SheetDef def;
  def.name = "pairs";
  def.background = Background::WARM;
  def.build = build;
  def.on_close = on_close;
  def.on_tick = on_tick;
  def.tick_period_ms = IDLE_TICK_MS;
  if (register_sheet(def) == NO_SHEET) return;
  register_tool({"pairs", "Pairs", ICON_PAIRS, 40});
  games::register_debug("pairs", describe_game);
}

}  // namespace espdesktop::sheets
