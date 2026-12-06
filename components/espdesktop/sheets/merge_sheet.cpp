#include "merge_sheet.h"

#include <cstdio>
#include <string>

#include "games_common.h"
#include "merge_logic.h"
#include "sheet_ui.h"
#include "tools_sheet.h"

namespace espdesktop::sheets {
namespace {

using merge::Direction;
using merge::Phase;

// Mock-up 15: a dark glass board x 44..436, y 70..462 holding 4 x 4 tiles of
// 87 px with 8 px gaps and a 10 px margin.
constexpr int32_t BOARD_X = 44;
constexpr int32_t BOARD_Y = 70;
constexpr int32_t BOARD_SIDE = 392;
constexpr int32_t BOARD_PADDING = 10;
constexpr int32_t TILE = 87;
constexpr int32_t TILE_GAP = 8;
constexpr int32_t TILE_RADIUS = 16;
constexpr int32_t BANNER_WIDTH = 312;
constexpr int32_t BANNER_HEIGHT = 176;
constexpr int32_t BANNER_BUTTON_HEIGHT = 52;
constexpr uint32_t NOT_DRAWN = 0xFFFFFFFFu;

// Launcher icon: mdi-view-grid (card icon set).
constexpr const char *ICON_MERGE = "\U000F0570";

struct TileLook {
  uint32_t fill;
  lv_opa_t opa;
  uint32_t text;
};

// Mock-up 15's colours: 2 / 4 cream with dark digits, 8..64 orange to red,
// 128 and up yellow tones with white digits; past 2048 a dark tile.
TileLook look_for(uint32_t value) {
  constexpr uint32_t DARK = 0x3A342C;
  constexpr uint32_t WHITE = 0xFFFFFF;
  switch (value) {
    case 0: return {0xFFFFFF, 18, WHITE};  // empty: white 7 %
    case 2: return {0xE9E2D6, LV_OPA_COVER, DARK};
    case 4: return {0xE6D9BD, LV_OPA_COVER, DARK};
    case 8: return {0xF0A868, LV_OPA_COVER, WHITE};
    case 16: return {0xF08A52, LV_OPA_COVER, WHITE};
    case 32: return {0xEF6F4F, LV_OPA_COVER, WHITE};
    case 64: return {0xEA4E30, LV_OPA_COVER, WHITE};
    case 128: return {0xE8C75A, LV_OPA_COVER, WHITE};
    case 256: return {0xE6C13E, LV_OPA_COVER, WHITE};
    case 512: return {0xE4B82E, LV_OPA_COVER, WHITE};
    case 1024: return {0xE2AE20, LV_OPA_COVER, WHITE};
    case 2048: return {0xE0A512, LV_OPA_COVER, WHITE};
    default: return {0x3C3A40, LV_OPA_COVER, WHITE};
  }
}

const lv_font_t *font_for(uint32_t value) {
  const games::GameFonts &g = games::game_fonts();
  const int digits = merge::digit_count(value);
  const lv_font_t *font = digits <= 2 ? g.digits_large : digits <= 4 ? g.digits_medium : g.digits_small;
  return font ? font : fonts().body;
}

struct Ui {
  lv_obj_t *subtitle{nullptr};
  lv_obj_t *board{nullptr};
  lv_obj_t *tiles[merge::CELLS]{};
  lv_obj_t *labels[merge::CELLS]{};
  uint32_t shown[merge::CELLS]{};
  lv_obj_t *banner{nullptr};
  lv_obj_t *banner_title{nullptr};
  lv_obj_t *banner_line{nullptr};
  lv_obj_t *keep_going{nullptr};
  lv_obj_t *banner_new{nullptr};
  lv_obj_t *banner_new_alone{nullptr};
};

struct MergeSheet {
  merge::Game game{};
  bool started{false};
  // The best is stored at most once per game: when it ends (over, or left
  // for a new one) with a higher score.
  bool best_stored{false};
  uint32_t redraws{0};  // tiles restyled since boot (debug)
  Ui ui{};
};

MergeSheet &state() {
  static MergeSheet instance;
  return instance;
}

uint32_t shown_best(const MergeSheet &s) {
  const uint32_t stored = games::best(games::BestKey::MERGE);
  return s.game.score() > stored ? s.game.score() : stored;
}

void store_best_once(MergeSheet &s) {
  if (s.best_stored) return;
  s.best_stored = true;
  if (s.game.score() > games::best(games::BestKey::MERGE)) games::store_best(games::BestKey::MERGE, s.game.score());
}

void new_game(MergeSheet &s) {
  if (s.started) store_best_once(s);
  s.game.reset(games::random32(), games::random32(), games::random32(), games::random32());
  s.started = true;
  s.best_stored = false;
}

void render(MergeSheet &s) {
  Ui &ui = s.ui;
  if (!ui.board) return;
  const merge::Board &board = s.game.board();
  for (int i = 0; i < merge::CELLS; ++i) {
    const uint32_t value = board[i];
    if (ui.shown[i] == value || !ui.tiles[i]) continue;
    ui.shown[i] = value;
    ++s.redraws;
    const TileLook look = look_for(value);
    lv_obj_set_style_bg_color(ui.tiles[i], lv_color_hex(look.fill), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(ui.tiles[i], look.opa, LV_PART_MAIN);
    if (!ui.labels[i]) continue;
    if (value == 0) {
      set_text(ui.labels[i], "");
      continue;
    }
    char text[12];
    std::snprintf(text, sizeof(text), "%u", static_cast<unsigned>(value));
    lv_obj_set_style_text_color(ui.labels[i], lv_color_hex(look.text), LV_PART_MAIN);
    set_font(ui.labels[i], font_for(value));
    set_text(ui.labels[i], text);
  }
  char line[64];
  games::stat_line(line, sizeof(line), "Score", s.game.score(), "Best", shown_best(s));
  set_text(ui.subtitle, line);

  const Phase phase = s.game.phase();
  set_hidden(ui.banner, phase == Phase::PLAYING);
  if (phase != Phase::PLAYING) {
    set_text(ui.banner_title, phase == Phase::WON ? "You win" : "Game over");
    char score[32];
    char count[16];
    games::format_count(count, sizeof(count), s.game.score());
    std::snprintf(score, sizeof(score), "Score %s", count);
    set_text(ui.banner_line, score);
    set_hidden(ui.keep_going, phase != Phase::WON);
    set_hidden(ui.banner_new, phase != Phase::WON);
    set_hidden(ui.banner_new_alone, phase != Phase::OVER);
  }
}

void on_swipe(games::Swipe swipe) {
  MergeSheet &s = state();
  Direction d;
  switch (swipe) {
    case games::Swipe::UP: d = Direction::UP; break;
    case games::Swipe::DOWN: d = Direction::DOWN; break;
    case games::Swipe::LEFT: d = Direction::LEFT; break;
    case games::Swipe::RIGHT: d = Direction::RIGHT; break;
    default: return;
  }
  if (!s.game.move(d, games::random32(), games::random32())) return;
  if (s.game.phase() == Phase::OVER) store_best_once(s);
  render(s);
}

void on_new_game(lv_event_t *) {
  MergeSheet &s = state();
  new_game(s);
  render(s);
}

void on_keep_going(lv_event_t *) {
  MergeSheet &s = state();
  s.game.keep_going();
  if (s.game.phase() == Phase::OVER) store_best_once(s);
  render(s);
}

void build(lv_obj_t *root) {
  MergeSheet &s = state();
  if (!s.started) new_game(s);
  Ui &ui = s.ui;
  ui = Ui{};
  const TopRow row = top_row(root, "Merge", " ", ICON_REFRESH, on_new_game);
  ui.subtitle = row.subtitle;

  ui.board = glass_panel(root, BOARD_X, BOARD_Y, BOARD_SIDE, BOARD_SIDE, true);
  if (ui.board) lv_obj_set_style_radius(ui.board, 28, LV_PART_MAIN);
  games::bind_swipes(ui.board, on_swipe);
  for (int i = 0; i < merge::CELLS; ++i) {
    ui.shown[i] = NOT_DRAWN;
    lv_obj_t *tile = box(ui.board);
    if (!tile) continue;
    // Child positions start inside the panel's 1 px border.
    const int32_t x = BOARD_PADDING - 1 + (i % merge::SIDE) * (TILE + TILE_GAP);
    const int32_t y = BOARD_PADDING - 1 + (i / merge::SIDE) * (TILE + TILE_GAP);
    place(tile, x, y, TILE, TILE);
    lv_obj_set_style_radius(tile, TILE_RADIUS, LV_PART_MAIN);
    ui.tiles[i] = tile;
    lv_obj_t *text = label(tile, fonts().body, "");
    if (text) lv_obj_center(text);
    ui.labels[i] = text;
  }

  // The banner over the board ("You win" / "Game over"), hidden while playing.
  ui.banner = glass_panel(root, (SHEET_SIDE - BANNER_WIDTH) / 2, BOARD_Y + (BOARD_SIDE - BANNER_HEIGHT) / 2,
                          BANNER_WIDTH, BANNER_HEIGHT, true);
  if (ui.banner) {
    // Nearly opaque, so the tiles under it do not show through the text.
    lv_obj_set_style_bg_color(ui.banner, lv_color_hex(0x1B1418), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(ui.banner, 248, LV_PART_MAIN);
    lv_obj_set_clickable(ui.banner, true);  // a tap beside the buttons does nothing
    ui.banner_title = label(ui.banner, fonts().title, "");
    single_line(ui.banner_title, BANNER_WIDTH - 24, LV_TEXT_ALIGN_CENTER);
    place(ui.banner_title, 12, 16);
    ui.banner_line = label(ui.banner, fonts().small, "", TextTone::SECONDARY);
    single_line(ui.banner_line, BANNER_WIDTH - 24, LV_TEXT_ALIGN_CENTER);
    place(ui.banner_line, 12, 16 + line_height(fonts().title) + 2);
    const int32_t button_y = BANNER_HEIGHT - 16 - BANNER_BUTTON_HEIGHT;
    const int32_t half = (BANNER_WIDTH - 16 * 2 - 10) / 2;
    ui.keep_going = key_button(ui.banner, "Keep going", KeyStyle::PRIMARY, on_keep_going);
    place(ui.keep_going, 16, button_y, half, BANNER_BUTTON_HEIGHT);
    ui.banner_new = key_button(ui.banner, "New game", KeyStyle::GLASS, on_new_game);
    place(ui.banner_new, 16 + half + 10, button_y, half, BANNER_BUTTON_HEIGHT);
    ui.banner_new_alone = key_button(ui.banner, "New game", KeyStyle::PRIMARY, on_new_game);
    place(ui.banner_new_alone, (BANNER_WIDTH - 200) / 2, button_y, 200, BANNER_BUTTON_HEIGHT);
    lv_obj_add_flag(ui.banner, LV_OBJ_FLAG_HIDDEN);
  }
  render(s);
}

void on_close(CloseReason) { state().ui = Ui{}; }

void describe_game(std::string &json) {
  const MergeSheet &s = state();
  json += "{\"score\":" + std::to_string(s.game.score());
  json += ",\"best\":" + std::to_string(games::best(games::BestKey::MERGE));
  json += ",\"moves\":" + std::to_string(s.game.moves());
  json += ",\"phase\":\"";
  json += s.game.phase() == Phase::PLAYING ? "playing" : s.game.phase() == Phase::WON ? "won" : "over";
  json += "\",\"redraws\":" + std::to_string(s.redraws);
  json += ",\"board\":[";
  for (int i = 0; i < merge::CELLS; ++i) {
    if (i) json += ',';
    json += std::to_string(s.game.board()[i]);
  }
  json += "]}";
}

}  // namespace

void register_merge_sheet() {
  SheetDef def;
  def.name = "merge";
  def.background = Background::WARM;
  def.build = build;
  def.on_close = on_close;
  if (register_sheet(def) == NO_SHEET) return;
  register_tool({"merge", "Merge", ICON_MERGE, 10});
  games::register_debug("merge", describe_game);
}

}  // namespace espdesktop::sheets
