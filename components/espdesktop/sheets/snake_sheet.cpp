#include "snake_sheet.h"

#include <cstdio>
#include <string>

#include "games_common.h"
#include "sheet_ui.h"
#include "snake_logic.h"
#include "tools_sheet.h"

#include "esphome/core/hal.h"

namespace espdesktop::sheets {
namespace {

using snake::Phase;

// A 20 x 20 field of 20 px cells (x 40..440, y 68..468) in a dark glass panel
// 4 px larger on every side; the top row stays free above it.
constexpr int32_t CELL = 20;
constexpr int32_t FIELD_X = 40;
constexpr int32_t FIELD_Y = 68;
constexpr int32_t FIELD_SIDE = CELL * snake::WIDTH;
constexpr int32_t PANEL_INSET = 4;
constexpr int32_t SEGMENT_INSET = 1;   // 18 px segments with a 2 px gap
constexpr int32_t SEGMENT_RADIUS = 5;
constexpr int32_t FOOD_INSET = 3;      // 14 px food
constexpr int32_t OVERLAY_WIDTH = 288;
constexpr int32_t OVERLAY_HEIGHT = 168;
constexpr int32_t OVERLAY_BUTTON_HEIGHT = 52;
constexpr int32_t OVERLAY_TOP = 24;  // from the top of the field
constexpr uint32_t COLOR_FOOD = 0xFFB340;  // amber
constexpr uint32_t IDLE_TICK_MS = 250;
constexpr uint32_t MIN_TICK_MS = 5;
// After "Tap to continue" the first step waits a little longer, so a snake that
// was paused next to a wall can still be turned.
constexpr uint32_t RESUME_DELAY_MS = 600;

// Launcher icon: mdi-snake (added to product/v2/icons.json as a structural
// icon, so the 44 px card icon font has it).
constexpr const char *ICON_SNAKE = "\U000F150E";

struct Ui {
  lv_obj_t *subtitle{nullptr};
  lv_obj_t *panel{nullptr};
  lv_obj_t *field{nullptr};
  lv_obj_t *overlay{nullptr};
  lv_obj_t *overlay_title{nullptr};
  lv_obj_t *overlay_line{nullptr};
  lv_obj_t *overlay_button{nullptr};
};

struct SnakeSheet {
  snake::Game game{};
  bool seeded{false};  // the first game gets its food from the random source
  bool best_stored{false};
  uint32_t next_step_ms{0};
  // Debug: steps since boot, cells invalidated, how late the latest steps ran.
  uint32_t steps{0};
  uint32_t cells_redrawn{0};
  uint32_t late_max_ms{0};
  Ui ui{};
};

SnakeSheet &state() {
  static SnakeSheet instance;
  return instance;
}

uint32_t shown_best(const SnakeSheet &s) {
  const uint32_t stored = games::best(games::BestKey::SNAKE);
  return s.game.score() > stored ? s.game.score() : stored;
}

void invalidate_cell(SnakeSheet &s, snake::Cell c) {
  if (!s.ui.field) return;
  lv_area_t field{};
  lv_obj_get_coords(s.ui.field, &field);
  lv_area_t a{};
  a.x1 = field.x1 + c.x * CELL;
  a.y1 = field.y1 + c.y * CELL;
  a.x2 = a.x1 + CELL - 1;
  a.y2 = a.y1 + CELL - 1;
  lv_obj_invalidate_area(s.ui.field, &a);
  ++s.cells_redrawn;
}

// Draws only the cells inside the area LVGL is redrawing.
void draw_field(lv_event_t *event) {
  const SnakeSheet &s = state();
  lv_obj_t *obj = lv_event_get_current_target_obj(event);
  lv_layer_t *layer = lv_event_get_layer(event);
  if (!obj || !layer) return;
  lv_area_t field{};
  lv_obj_get_coords(obj, &field);
  // The part of the field LVGL is redrawing now.
  const lv_area_t &redraw = layer->_clip_area;
  lv_area_t clip{};
  clip.x1 = field.x1 > redraw.x1 ? field.x1 : redraw.x1;
  clip.y1 = field.y1 > redraw.y1 ? field.y1 : redraw.y1;
  clip.x2 = field.x2 < redraw.x2 ? field.x2 : redraw.x2;
  clip.y2 = field.y2 < redraw.y2 ? field.y2 : redraw.y2;
  if (clip.x1 > clip.x2 || clip.y1 > clip.y2) return;
  const int32_t x_from = (clip.x1 - field.x1) / CELL;
  const int32_t x_to = (clip.x2 - field.x1) / CELL;
  const int32_t y_from = (clip.y1 - field.y1) / CELL;
  const int32_t y_to = (clip.y2 - field.y1) / CELL;

  lv_draw_rect_dsc_t segment;
  lv_draw_rect_dsc_init(&segment);
  segment.bg_color = lv_color_hex(games::COLOR_MINT);
  segment.bg_opa = LV_OPA_COVER;
  segment.radius = SEGMENT_RADIUS;
  for (int32_t y = y_from; y <= y_to && y < snake::HEIGHT; ++y) {
    for (int32_t x = x_from; x <= x_to && x < snake::WIDTH; ++x) {
      if (!s.game.occupied(x, y)) continue;
      lv_area_t a{field.x1 + x * CELL + SEGMENT_INSET, field.y1 + y * CELL + SEGMENT_INSET,
                  field.x1 + (x + 1) * CELL - 1 - SEGMENT_INSET, field.y1 + (y + 1) * CELL - 1 - SEGMENT_INSET};
      lv_draw_rect(layer, &segment, &a);
    }
  }
  if (s.game.has_food()) {
    const snake::Cell f = s.game.food();
    if (f.x >= x_from && f.x <= x_to && f.y >= y_from && f.y <= y_to) {
      lv_draw_rect_dsc_t food;
      lv_draw_rect_dsc_init(&food);
      food.bg_color = lv_color_hex(COLOR_FOOD);
      food.bg_opa = LV_OPA_COVER;
      food.radius = LV_RADIUS_CIRCLE;
      lv_area_t a{field.x1 + f.x * CELL + FOOD_INSET, field.y1 + f.y * CELL + FOOD_INSET,
                  field.x1 + (f.x + 1) * CELL - 1 - FOOD_INSET, field.y1 + (f.y + 1) * CELL - 1 - FOOD_INSET};
      lv_draw_rect(layer, &food, &a);
    }
  }
}

void render_texts(SnakeSheet &s) {
  Ui &ui = s.ui;
  if (!ui.panel) return;
  char line[64];
  games::stat_line(line, sizeof(line), "Score", s.game.score(), "Best", shown_best(s));
  set_text(ui.subtitle, line);
  const Phase phase = s.game.phase();
  set_hidden(ui.overlay, phase == Phase::RUNNING);
  // The card sits in the half of the field away from the head, so the snake
  // stays in view under "Tap to continue" / "Game over".
  if (ui.overlay && phase != Phase::RUNNING) {
    const bool head_low = phase == Phase::READY || s.game.head().y >= snake::HEIGHT / 2;
    const int32_t top = head_low ? OVERLAY_TOP : FIELD_SIDE - OVERLAY_TOP - OVERLAY_HEIGHT;
    const int32_t y = FIELD_Y + top;
    if (lv_obj_get_y(ui.overlay) != y) lv_obj_set_y(ui.overlay, y);
  }
  switch (phase) {
    case Phase::READY:
      set_text(ui.overlay_title, "Swipe to start");
      set_text(ui.overlay_line, "Swipe on the field to turn");
      break;
    case Phase::PAUSED:
      set_text(ui.overlay_title, "Tap to continue");
      set_text(ui.overlay_line, "The game is paused");
      break;
    case Phase::OVER: {
      set_text(ui.overlay_title, "Game over");
      char count[16];
      char text[32];
      games::format_count(count, sizeof(count), s.game.score());
      std::snprintf(text, sizeof(text), "Score %s", count);
      set_text(ui.overlay_line, text);
      break;
    }
    case Phase::RUNNING:
      break;
  }
  set_hidden(ui.overlay_button, phase != Phase::OVER);
  // Only the game-over card takes taps (its button); the others let a tap or
  // swipe reach the field under them.
  if (ui.overlay) lv_obj_set_clickable(ui.overlay, phase == Phase::OVER);
}

void game_over(SnakeSheet &s) {
  if (!s.best_stored) {
    s.best_stored = true;
    if (s.game.score() > games::best(games::BestKey::SNAKE)) games::store_best(games::BestKey::SNAKE, s.game.score());
  }
}

void start_running(SnakeSheet &s, uint32_t first_step_ms) {
  s.next_step_ms = esphome::millis() + first_step_ms;
  render_texts(s);
  tick_soon();
}

void on_swipe(games::Swipe swipe) {
  SnakeSheet &s = state();
  snake::Direction d;
  switch (swipe) {
    case games::Swipe::UP: d = snake::Direction::UP; break;
    case games::Swipe::DOWN: d = snake::Direction::DOWN; break;
    case games::Swipe::LEFT: d = snake::Direction::LEFT; break;
    case games::Swipe::RIGHT: d = snake::Direction::RIGHT; break;
    default: return;
  }
  const Phase before = s.game.phase();
  if (before == Phase::PAUSED) s.game.resume();
  s.game.turn(d);
  if (before != Phase::RUNNING && s.game.phase() == Phase::RUNNING)
    start_running(s, before == Phase::PAUSED ? RESUME_DELAY_MS : s.game.step_ms());
}

void on_field_tap(int32_t, int32_t) {
  SnakeSheet &s = state();
  if (s.game.phase() != Phase::PAUSED) return;
  s.game.resume();
  start_running(s, RESUME_DELAY_MS);
}

void on_new_game(lv_event_t *) {
  SnakeSheet &s = state();
  if (s.game.phase() != Phase::OVER && s.game.phase() != Phase::READY) game_over(s);
  s.game.reset(games::random32());
  s.best_stored = false;
  if (s.ui.field) lv_obj_invalidate(s.ui.field);
  render_texts(s);
}

uint32_t on_tick(uint32_t now) {
  SnakeSheet &s = state();
  if (s.game.phase() != Phase::RUNNING) return IDLE_TICK_MS;
  int32_t wait = static_cast<int32_t>(s.next_step_ms - now);
  if (wait > 0) return static_cast<uint32_t>(wait);
  const uint32_t late = static_cast<uint32_t>(-wait);
  if (late > s.late_max_ms) s.late_max_ms = late;
  const snake::StepResult r = s.game.step(games::random32());
  ++s.steps;
  if (r.died) {
    game_over(s);
    render_texts(s);
    return IDLE_TICK_MS;
  }
  if (r.moved) {
    invalidate_cell(s, r.head);
    if (r.tail_cleared) invalidate_cell(s, r.tail);
    if (r.food_placed) invalidate_cell(s, r.food);
    if (r.ate) render_texts(s);
  }
  // Keep the beat; after a long stall (more than a step behind) start over
  // from now instead of running several steps at once.
  s.next_step_ms += s.game.step_ms();
  if (static_cast<int32_t>(s.next_step_ms - now) < 0) s.next_step_ms = now + s.game.step_ms();
  wait = static_cast<int32_t>(s.next_step_ms - now);
  return wait > static_cast<int32_t>(MIN_TICK_MS) ? static_cast<uint32_t>(wait) : MIN_TICK_MS;
}

void build(lv_obj_t *root) {
  SnakeSheet &s = state();
  if (!s.seeded) {
    s.seeded = true;
    s.game.reset(games::random32());
  }
  Ui &ui = s.ui;
  ui = Ui{};
  const TopRow row = top_row(root, "Snake", " ", ICON_REFRESH, on_new_game);
  ui.subtitle = row.subtitle;

  ui.panel = glass_panel(root, FIELD_X - PANEL_INSET, FIELD_Y - PANEL_INSET, FIELD_SIDE + 2 * PANEL_INSET,
                         FIELD_SIDE + 2 * PANEL_INSET, true);
  if (ui.panel) lv_obj_set_style_radius(ui.panel, 12, LV_PART_MAIN);
  games::bind_swipes(ui.panel, on_swipe, on_field_tap);
  ui.field = box(ui.panel);
  if (ui.field) {
    place(ui.field, PANEL_INSET - 1, PANEL_INSET - 1, FIELD_SIDE, FIELD_SIDE);  // inside the 1 px border
    lv_obj_add_event_cb(ui.field, draw_field, LV_EVENT_DRAW_MAIN_END, nullptr);
  }

  // In the upper half of the field, so the snake (which starts in the middle
  // row) stays visible under "Swipe to start".
  ui.overlay = glass_panel(root, (SHEET_SIDE - OVERLAY_WIDTH) / 2, FIELD_Y + OVERLAY_TOP, OVERLAY_WIDTH,
                           OVERLAY_HEIGHT, true);
  if (ui.overlay) {
    lv_obj_set_style_bg_color(ui.overlay, lv_color_hex(0x1B1418), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(ui.overlay, 225, LV_PART_MAIN);
    ui.overlay_title = label(ui.overlay, fonts().title, "");
    single_line(ui.overlay_title, OVERLAY_WIDTH - 24, LV_TEXT_ALIGN_CENTER);
    place(ui.overlay_title, 12, 22);
    ui.overlay_line = label(ui.overlay, fonts().small, "", TextTone::SECONDARY);
    single_line(ui.overlay_line, OVERLAY_WIDTH - 24, LV_TEXT_ALIGN_CENTER);
    place(ui.overlay_line, 12, 22 + line_height(fonts().title) + 4);
    ui.overlay_button = key_button(ui.overlay, "New game", KeyStyle::PRIMARY, on_new_game);
    place(ui.overlay_button, (OVERLAY_WIDTH - 200) / 2, OVERLAY_HEIGHT - 16 - OVERLAY_BUTTON_HEIGHT, 200,
          OVERLAY_BUTTON_HEIGHT);
  }
  render_texts(s);
}

// Paused whenever it is not on screen: closed, covered by another sheet, or
// stepping aside for the screensaver.
void on_close(CloseReason) {
  SnakeSheet &s = state();
  s.game.pause();
  s.ui = Ui{};
}

void describe_game(std::string &json) {
  const SnakeSheet &s = state();
  static const char *const PHASES[] = {"ready", "running", "paused", "over"};
  static const char *const DIRECTIONS[] = {"up", "right", "down", "left"};
  json += "{\"phase\":\"";
  json += PHASES[static_cast<int>(s.game.phase())];
  json += "\",\"score\":" + std::to_string(s.game.score());
  json += ",\"best\":" + std::to_string(games::best(games::BestKey::SNAKE));
  json += ",\"length\":" + std::to_string(s.game.length());
  json += ",\"direction\":\"";
  json += DIRECTIONS[static_cast<int>(s.game.direction())];
  json += "\",\"head\":[" + std::to_string(s.game.head().x) + "," + std::to_string(s.game.head().y) + "]";
  json += ",\"food\":[" + std::to_string(s.game.food().x) + "," + std::to_string(s.game.food().y) + "]";
  json += ",\"step_ms\":" + std::to_string(s.game.step_ms());
  json += ",\"steps\":" + std::to_string(s.steps);
  json += ",\"cells_redrawn\":" + std::to_string(s.cells_redrawn);
  json += ",\"late_max_ms\":" + std::to_string(s.late_max_ms);
  json += '}';
}

}  // namespace

void register_snake_sheet() {
  SheetDef def;
  def.name = "snake";
  def.background = Background::WARM;
  def.build = build;
  def.on_close = on_close;
  def.on_tick = on_tick;
  def.tick_period_ms = IDLE_TICK_MS;
  if (register_sheet(def) == NO_SHEET) return;
  register_tool({"snake", "Snake", ICON_SNAKE, 20});
  games::register_debug("snake", describe_game);
}

}  // namespace espdesktop::sheets
