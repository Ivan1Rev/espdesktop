#include "tictactoe_sheet.h"

#include <cstdio>
#include <string>

#include "games_common.h"
#include "sheet_ui.h"
#include "tictactoe_logic.h"
#include "tools_sheet.h"

#include "esphome/core/hal.h"

namespace espdesktop::sheets {
namespace {

using tictactoe::Mark;
using tictactoe::Mode;

//   y  66..102  chips "2 players" / "vs panel"
//   y 112..440  3 x 3 glass tiles of 104 px, 8 px gaps (x 76..404)
//   y 446       status line ("Your turn", "You win", ...)
constexpr int32_t CHIP_Y = 66;
constexpr int32_t CHIP_GAP = 8;
constexpr int32_t TILE = 104;
constexpr int32_t TILE_GAP = 8;
constexpr int32_t BOARD_SIDE = 3 * TILE + 2 * TILE_GAP;
constexpr int32_t BOARD_X = (SHEET_SIDE - BOARD_SIDE) / 2;
constexpr int32_t BOARD_Y = 112;
constexpr int32_t STATUS_Y = 446;
constexpr int32_t MARK_INSET = 26;
constexpr int32_t MARK_WIDTH = 12;
constexpr uint32_t COLOR_X = 0xFFB340;  // amber
constexpr uint32_t COLOR_O = 0x5FD6A3;  // mint
constexpr uint32_t PANEL_DELAY_MS = 450;
constexpr uint32_t IDLE_TICK_MS = 500;

// Launcher icon: mdi-pound (added to product/v2/icons.json as a structural
// icon, so the 44 px card icon font has it).
constexpr const char *ICON_TICTACTOE = "\U000F0423";

struct Ui {
  lv_obj_t *subtitle{nullptr};
  lv_obj_t *chips[2]{};  // [0] 2 players, [1] vs panel
  lv_obj_t *tiles[9]{};
  lv_obj_t *marks[9]{};
  Mark shown[9]{};
  bool lit[9]{};
  lv_obj_t *status{nullptr};
};

struct TicTacToeSheet {
  tictactoe::Game game{};
  bool started{false};
  uint32_t panel_due_ms{0};  // when the panel answers (while panel_to_move())
  Ui ui{};
};

TicTacToeSheet &state() {
  static TicTacToeSheet instance;
  return instance;
}

void schedule_panel(TicTacToeSheet &s) {
  if (!s.game.panel_to_move()) return;
  s.panel_due_ms = esphome::millis() + PANEL_DELAY_MS;
  tick_soon();
}

void draw_mark(lv_event_t *event) {
  const TicTacToeSheet &s = state();
  const auto cell = reinterpret_cast<uintptr_t>(lv_event_get_user_data(event));
  lv_obj_t *obj = lv_event_get_current_target_obj(event);
  lv_layer_t *layer = lv_event_get_layer(event);
  if (!obj || !layer || cell >= 9) return;
  const Mark m = s.game.board()[cell];
  if (m == Mark::NONE) return;
  lv_area_t a{};
  lv_obj_get_coords(obj, &a);
  a.x1 += MARK_INSET;
  a.y1 += MARK_INSET;
  a.x2 -= MARK_INSET;
  a.y2 -= MARK_INSET;
  if (m == Mark::X) {
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = lv_color_hex(COLOR_X);
    line.width = MARK_WIDTH;
    line.opa = LV_OPA_COVER;
    line.round_start = 1;
    line.round_end = 1;
    const int32_t h = MARK_WIDTH / 2;
    line.p1.x = a.x1 + h;
    line.p1.y = a.y1 + h;
    line.p2.x = a.x2 - h;
    line.p2.y = a.y2 - h;
    lv_draw_line(layer, &line);
    line.p1.x = a.x2 - h;
    line.p1.y = a.y1 + h;
    line.p2.x = a.x1 + h;
    line.p2.y = a.y2 - h;
    lv_draw_line(layer, &line);
  } else {
    lv_draw_rect_dsc_t ring;
    lv_draw_rect_dsc_init(&ring);
    ring.bg_opa = LV_OPA_TRANSP;
    ring.border_color = lv_color_hex(COLOR_O);
    ring.border_opa = LV_OPA_COVER;
    ring.border_width = MARK_WIDTH;
    ring.radius = LV_RADIUS_CIRCLE;
    lv_draw_rect(layer, &ring, &a);
  }
}

void render(TicTacToeSheet &s) {
  Ui &ui = s.ui;
  if (!ui.status) return;
  const Mode mode = s.game.mode();
  set_checked(ui.chips[0], mode == Mode::TWO_PLAYERS);
  set_checked(ui.chips[1], mode == Mode::VS_PANEL);

  const tictactoe::Tally &t = s.game.tally(mode);
  char line[64];
  if (mode == Mode::VS_PANEL) {
    std::snprintf(line, sizeof(line), "You %u \xC2\xB7 Panel %u \xC2\xB7 Draws %u", t.first, t.second, t.draws);
  } else {
    std::snprintf(line, sizeof(line), "X %u \xC2\xB7 O %u \xC2\xB7 Draws %u", t.first, t.second, t.draws);
  }
  set_text(ui.subtitle, line);

  const tictactoe::Outcome o = s.game.result();
  for (int i = 0; i < 9; ++i) {
    const Mark m = s.game.board()[i];
    if (ui.shown[i] != m) {
      ui.shown[i] = m;
      if (ui.marks[i]) lv_obj_invalidate(ui.marks[i]);
    }
    bool lit = false;
    if (o.line >= 0)
      for (int k = 0; k < 3; ++k)
        if (tictactoe::LINES[o.line][k] == i) lit = true;
    if (ui.lit[i] != lit && ui.tiles[i]) {
      ui.lit[i] = lit;
      if (lit) {
        lv_obj_set_style_bg_color(ui.tiles[i], lv_color_hex(o.winner == Mark::X ? COLOR_X : COLOR_O), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(ui.tiles[i], 64, LV_PART_MAIN);
        lv_obj_set_style_border_color(ui.tiles[i], lv_color_hex(0xFFFFFF), LV_PART_MAIN);
        lv_obj_set_style_border_opa(ui.tiles[i], LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(ui.tiles[i], 2, LV_PART_MAIN);
      } else {
        lv_obj_remove_local_style_prop(ui.tiles[i], LV_STYLE_BG_COLOR, LV_PART_MAIN);
        lv_obj_remove_local_style_prop(ui.tiles[i], LV_STYLE_BG_OPA, LV_PART_MAIN);
        lv_obj_remove_local_style_prop(ui.tiles[i], LV_STYLE_BORDER_COLOR, LV_PART_MAIN);
        lv_obj_remove_local_style_prop(ui.tiles[i], LV_STYLE_BORDER_OPA, LV_PART_MAIN);
        lv_obj_remove_local_style_prop(ui.tiles[i], LV_STYLE_BORDER_WIDTH, LV_PART_MAIN);
      }
    }
  }

  const char *status = "";
  if (mode == Mode::VS_PANEL) {
    const Mark you = s.game.player_mark();
    if (o.winner != Mark::NONE) status = o.winner == you ? "You win" : "Panel wins";
    else if (o.draw) status = "Draw";
    else if (s.game.panel_to_move()) status = "Panel's turn";
    else status = you == Mark::X ? "Your turn (X)" : "Your turn (O)";
  } else {
    if (o.winner != Mark::NONE) status = o.winner == Mark::X ? "X wins" : "O wins";
    else if (o.draw) status = "Draw";
    else status = s.game.to_move() == Mark::X ? "X to play" : "O to play";
  }
  set_text(ui.status, status);
}

void new_game(TicTacToeSheet &s, Mode mode) {
  s.game.reset(mode);
  s.started = true;
  render(s);
  schedule_panel(s);
}

void on_cell_tap(lv_event_t *event) {
  TicTacToeSheet &s = state();
  const auto cell = static_cast<int>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  if (!s.game.play(cell)) return;
  render(s);
  schedule_panel(s);
}

void on_mode_tap(lv_event_t *event) {
  TicTacToeSheet &s = state();
  const Mode mode = lv_event_get_user_data(event) ? Mode::VS_PANEL : Mode::TWO_PLAYERS;
  if (mode == s.game.mode()) return;
  new_game(s, mode);
}

void on_new_game(lv_event_t *) {
  TicTacToeSheet &s = state();
  new_game(s, s.game.mode());
}

uint32_t on_tick(uint32_t now) {
  TicTacToeSheet &s = state();
  if (!s.game.panel_to_move()) return IDLE_TICK_MS;
  const int32_t wait = static_cast<int32_t>(s.panel_due_ms - now);
  if (wait > 0) return static_cast<uint32_t>(wait);
  s.game.play_panel(games::random32(), games::random32());
  render(s);
  return IDLE_TICK_MS;
}

void build(lv_obj_t *root) {
  TicTacToeSheet &s = state();
  if (!s.started) {
    s.game.reset(Mode::VS_PANEL);
    s.started = true;
  }
  Ui &ui = s.ui;
  ui = Ui{};
  const TopRow row = top_row(root, "Tic-tac-toe", " ", ICON_REFRESH, on_new_game);
  ui.subtitle = row.subtitle;

  const char *const names[2] = {"2 players", "vs panel"};
  const int32_t widths[2] = {chip_width(names[0]), chip_width(names[1])};
  int32_t x = (SHEET_SIDE - widths[0] - widths[1] - CHIP_GAP) / 2;
  for (int i = 0; i < 2; ++i) {
    ui.chips[i] = chip(root, names[i], on_mode_tap, reinterpret_cast<void *>(static_cast<uintptr_t>(i)));
    place(ui.chips[i], x, CHIP_Y);
    x += widths[i] + CHIP_GAP;
  }

  for (int i = 0; i < 9; ++i) {
    const int32_t tx = BOARD_X + (i % 3) * (TILE + TILE_GAP);
    const int32_t ty = BOARD_Y + (i / 3) * (TILE + TILE_GAP);
    ui.tiles[i] = glass_tile(root, tx, ty, TILE, TILE, on_cell_tap, reinterpret_cast<void *>(static_cast<uintptr_t>(i)));
    ui.shown[i] = Mark::NONE;
    lv_obj_t *mark = ui.tiles[i] ? box(ui.tiles[i]) : nullptr;
    if (mark) {
      // The whole tile, drawn by draw_mark (positions start inside the border).
      place(mark, -1, -1, TILE, TILE);
      lv_obj_add_event_cb(mark, draw_mark, LV_EVENT_DRAW_MAIN_END, reinterpret_cast<void *>(static_cast<uintptr_t>(i)));
    }
    ui.marks[i] = mark;
  }
  ui.status = label(root, fonts().body, "");
  single_line(ui.status, SHEET_SIDE - 40, LV_TEXT_ALIGN_CENTER);
  place(ui.status, 20, STATUS_Y);
  render(s);
}

void on_open(OpenReason) {
  TicTacToeSheet &s = state();
  // The panel answers a little after the sheet appears when it is its turn.
  schedule_panel(s);
}

void on_close(CloseReason) { state().ui = Ui{}; }

void describe_game(std::string &json) {
  const TicTacToeSheet &s = state();
  const tictactoe::Outcome o = s.game.result();
  json += "{\"mode\":\"";
  json += s.game.mode() == Mode::VS_PANEL ? "vs_panel" : "two_players";
  json += "\",\"board\":\"";
  for (Mark m : s.game.board()) json += m == Mark::X ? 'X' : m == Mark::O ? 'O' : '.';
  json += "\",\"player\":\"";
  json += s.game.player_mark() == Mark::X ? 'X' : 'O';
  json += "\",\"to_move\":\"";
  json += s.game.to_move() == Mark::X ? 'X' : 'O';
  json += "\",\"winner\":\"";
  json += o.winner == Mark::X ? "X" : o.winner == Mark::O ? "O" : o.draw ? "draw" : "";
  json += "\",\"line\":" + std::to_string(o.line);
  const tictactoe::Tally &a = s.game.tally(Mode::VS_PANEL);
  const tictactoe::Tally &b = s.game.tally(Mode::TWO_PLAYERS);
  json += ",\"vs_panel\":[" + std::to_string(a.first) + "," + std::to_string(a.second) + "," +
          std::to_string(a.draws) + "]";
  json += ",\"two_players\":[" + std::to_string(b.first) + "," + std::to_string(b.second) + "," +
          std::to_string(b.draws) + "]}";
}

}  // namespace

void register_tictactoe_sheet() {
  SheetDef def;
  def.name = "tictactoe";
  def.background = Background::WARM;
  def.build = build;
  def.on_open = on_open;
  def.on_close = on_close;
  def.on_tick = on_tick;
  def.tick_period_ms = IDLE_TICK_MS;
  if (register_sheet(def) == NO_SHEET) return;
  register_tool({"tictactoe", "Tic-tac-toe", ICON_TICTACTOE, 30});
  games::register_debug("tictactoe", describe_game);
}

}  // namespace espdesktop::sheets
