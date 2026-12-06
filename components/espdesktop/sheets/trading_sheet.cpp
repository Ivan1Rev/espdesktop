// The TradingView chart sheet (phase P6, mock-up 06; owner's note 19), sheet
// "trading".
//
// Navy gradient. Top row: close, a small two-line header in the middle
// (symbol and last price; the change in green / red, then "Name · 15m", the
// time of the data when it is older than 15 minutes, or "Loading..."),
// refresh at the right. Under it the chart fills the sheet: a dark glass panel
// with up to 40 candles, drawn by ONE draw callback (grid lines at round
// price levels, wick + body per candle, a dashed line at the last price), with
// a price scale on the right: the level labels and a green / red tag with the
// last price, like TradingView. It redraws only when new data arrives, and
// only the last candle, the last-price line and the scale when nothing else
// moved.
//
// The timeframe chips (1m, 15m, 1H, 4H, 1D, 1W) and the symbol chips sit on
// a see-through glass panel over the bottom of the chart. It is hidden when
// the sheet opens; a tap on the chart shows it, another hides it, and it hides
// itself a moment after a chip was chosen. A chip tap asks the companion
// (info.trading.tf.<i> / info.trading.symbol.<i>), shows the chip active at
// once and "Loading..." until data for it arrives (12 s at most). While open:
// info.trading.refresh when it opens and every 60 s (every 20 s on 1m).

#include "trading_sheet.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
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

constexpr const char *const TAG = "trading";
constexpr uint32_t TICK_MS = 1000;
constexpr uint32_t LOADING_LIMIT_MS = 12000;  // a new symbol on 1m needs two requests 5 s apart
constexpr uint32_t STALE_SECONDS = 15 * 60;
constexpr uint32_t HIDE_AFTER_CHOICE_MS = 900;

// Header: two lines centred between the round buttons.
constexpr int32_t HEADER_X = TOP_ROW_X + ROUND_BUTTON_SIZE + 8;  // 66
constexpr int32_t HEADER_WIDTH = SHEET_SIDE - 2 * HEADER_X;      // 348
constexpr int32_t HEADER_LINE1_Y = 10;
constexpr int32_t HEADER_GAP = 10;
// The chart fills the rest of the sheet.
constexpr int32_t CHART_X = 6;
constexpr int32_t CHART_Y = 64;
constexpr int32_t CHART_WIDTH = SHEET_SIDE - 2 * CHART_X;  // 468
constexpr int32_t CHART_HEIGHT = 410;                      // to y 474
constexpr int32_t CHART_RADIUS = 20;
constexpr int32_t PLOT_INSET_LEFT = 10;
constexpr int32_t PLOT_INSET_Y = 18;
constexpr int32_t PLOT_GAP = 6;          // between the last candle and the scale
constexpr int32_t SCALE_PAD = 7;         // inside the scale column, each side
constexpr int32_t SCALE_MIN_WIDTH = 44;
constexpr int32_t TAG_RIGHT_INSET = 6;
// The controls over the bottom of the chart.
constexpr int32_t CONTROLS_X = 14;
constexpr int32_t CONTROLS_WIDTH = SHEET_SIDE - 2 * CONTROLS_X;  // 452
constexpr int32_t CONTROLS_HEIGHT = 10 + CHIP_HEIGHT + 8 + CHIP_HEIGHT + 10;  // 100
constexpr int32_t CONTROLS_Y = CHART_Y + CHART_HEIGHT - 10 - CONTROLS_HEIGHT;  // 364
constexpr lv_opa_t CONTROLS_OPA = 210;  // dark glass at 82 %
constexpr int32_t CHIP_GAP = 7;
constexpr uint32_t COLOR_GRID = 0xFFFFFF;

struct Ui {
  TopRow top{};
  lv_obj_t *symbol{nullptr};
  lv_obj_t *price{nullptr};
  lv_obj_t *change{nullptr};
  lv_obj_t *detail{nullptr};
  lv_obj_t *chart{nullptr};
  lv_obj_t *message{nullptr};
  lv_obj_t *controls{nullptr};
  lv_obj_t *timeframe_row{nullptr};
  lv_obj_t *symbol_row{nullptr};
  std::array<lv_obj_t *, 8> timeframe_chips{};
  std::array<lv_obj_t *, 12> symbol_chips{};
  std::string chip_signature;
};

enum class Pending : uint8_t { NONE, TIMEFRAME, SYMBOL, REFRESH };

// What the draw callback paints: copied from the store when its revision
// changes, the strings kept here so they outlive the draw call.
struct Picture {
  std::array<app_popup::Ohlc, 40> candles{};
  size_t candle_count{0};
  app_popup::PriceRange range{};
  app_popup::PriceTicks ticks{};
  std::array<std::array<char, 20>, 8> tick_text{};
  std::array<char, 20> tag_text{};
  bool last_up{true};
  int32_t scale_width{SCALE_MIN_WIDTH};
};

struct TradingSheet {
  SheetId id{NO_SHEET};
  Ui ui{};
  Picture picture{};
  uint32_t drawn_revision{0};
  bool drawn{false};
  // A chip tap or refresh waiting for its data.
  Pending pending{Pending::NONE};
  uint8_t pending_index{0};
  uint32_t pending_since{0};
  uint32_t pending_revision{0};
  uint32_t last_refresh_ms{0};
  std::array<uint8_t, 12> chip_index{};
  int drawn_stale{-1};
  // The controls (timeframe and symbol chips).
  bool controls_shown{false};
  bool hide_pending{false};
  uint32_t hide_at{0};
};

TradingSheet &sheet() {
  static TradingSheet instance;
  return instance;
}

const lv_font_t *scale_font() {
  const lv_font_t *font = widgets::status_font();
  return font ? font : fonts().small;
}

// ---------------------------------------------------------------------------
// Chart geometry
// ---------------------------------------------------------------------------

struct Plot {
  int32_t left{0}, top{0}, width{0}, height{0};
  int32_t scale_x{0};  // first column of the price scale
};

Plot plot_of(const lv_area_t &area, const Picture &p) {
  Plot plot;
  plot.scale_x = area.x2 - TAG_RIGHT_INSET - p.scale_width + 1;
  plot.left = area.x1 + PLOT_INSET_LEFT;
  plot.width = plot.scale_x - PLOT_GAP - plot.left;
  plot.top = area.y1 + PLOT_INSET_Y;
  plot.height = lv_area_get_height(&area) - 2 * PLOT_INSET_Y;
  return plot;
}

int32_t last_price_y(const Picture &p, const Plot &plot) {
  return app_popup::price_y(p.candles[p.candle_count - 1].c, p.range, plot.top, plot.height);
}

// ---------------------------------------------------------------------------
// Chart: one draw callback
// ---------------------------------------------------------------------------

void draw_text(lv_layer_t *layer, const lv_font_t *font, const char *text, int32_t x, int32_t cy, int32_t width,
               lv_color_t colour, lv_opa_t opa) {
  lv_draw_label_dsc_t dsc;
  lv_draw_label_dsc_init(&dsc);
  dsc.font = font;
  dsc.text = text;  // lives in the sheet's Picture
  dsc.color = colour;
  dsc.opa = opa;
  dsc.align = LV_TEXT_ALIGN_LEFT;
  const int32_t h = lv_font_get_line_height(font);
  lv_area_t area{x, cy - h / 2, x + width - 1, cy - h / 2 + h - 1};
  lv_draw_label(layer, &dsc, &area);
}

void draw_chart(lv_event_t *event) {
  TradingSheet &s = sheet();
  const Picture &p = s.picture;
  lv_obj_t *obj = static_cast<lv_obj_t *>(lv_event_get_current_target(event));
  lv_layer_t *layer = lv_event_get_layer(event);
  if (!obj || !layer) return;
  lv_area_t area;
  lv_obj_get_coords(obj, &area);
  const bool have = p.candle_count != 0 && p.range.valid;
  const Plot plot = plot_of(area, p);
  const lv_font_t *font = scale_font();
  const int32_t label_height = lv_font_get_line_height(font);

  lv_draw_line_dsc_t line;
  lv_draw_line_dsc_init(&line);
  line.width = 1;
  line.color = lv_color_hex(COLOR_GRID);
  line.opa = 20;
  if (!have) {
    // Four faint grid lines while there is nothing to show.
    for (int i = 1; i <= 4; ++i) {
      const int32_t y = plot.top + plot.height * i / 5;
      line.p1.x = area.x1 + 1;
      line.p1.y = y;
      line.p2.x = area.x2 - 1;
      line.p2.y = y;
      lv_draw_line(layer, &line);
    }
    return;
  }

  // Grid lines at the round levels, across the candles.
  std::array<int32_t, 8> ys{};
  for (int i = 0; i < p.ticks.count && i < 8; ++i) {
    ys[i] = app_popup::price_y(p.ticks.values[i], p.range, plot.top, plot.height);
    line.p1.x = area.x1 + 1;
    line.p1.y = ys[i];
    line.p2.x = plot.scale_x - 1;
    line.p2.y = ys[i];
    lv_draw_line(layer, &line);
  }
  // The scale's edge.
  line.p1.x = plot.scale_x - 1;
  line.p1.y = area.y1 + 1;
  line.p2.x = plot.scale_x - 1;
  line.p2.y = area.y2 - 1;
  lv_draw_line(layer, &line);

  lv_draw_rect_dsc_t body;
  lv_draw_rect_dsc_init(&body);
  body.bg_opa = LV_OPA_COVER;
  body.radius = 1;
  line.opa = LV_OPA_COVER;
  line.width = 2;
  for (size_t i = 0; i < p.candle_count; ++i) {
    const app_popup::Ohlc &c = p.candles[i];
    const app_popup::CandleColumn col = app_popup::candle_column(i, p.candle_count, plot.left, plot.width);
    const bool up = c.c >= c.o;
    const lv_color_t colour = lv_color_hex(up ? COLOR_GREEN : COLOR_RED);
    const int32_t y_high = app_popup::price_y(c.h, p.range, plot.top, plot.height);
    const int32_t y_low = app_popup::price_y(c.l, p.range, plot.top, plot.height);
    const int32_t y_open = app_popup::price_y(c.o, p.range, plot.top, plot.height);
    const int32_t y_close = app_popup::price_y(c.c, p.range, plot.top, plot.height);
    line.color = colour;
    line.p1.x = col.centre;
    line.p1.y = y_high;
    line.p2.x = col.centre;
    line.p2.y = y_low;
    if (y_low > y_high) lv_draw_line(layer, &line);
    int32_t y1 = y_open < y_close ? y_open : y_close;
    int32_t y2 = y_open < y_close ? y_close : y_open;
    if (y2 - y1 < 2) y2 = y1 + 2;  // a doji still shows
    body.bg_color = colour;
    lv_area_t rect{col.body_left, y1, col.body_left + col.body_width - 1, y2};
    lv_draw_rect(layer, &body, &rect);
  }

  // Dashed line at the last price, up to the scale.
  const int32_t y_last = last_price_y(p, plot);
  const lv_color_t tag_colour = lv_color_hex(p.last_up ? COLOR_GREEN : COLOR_RED);
  line.color = tag_colour;
  line.opa = 190;
  line.width = 1;
  line.dash_width = 4;
  line.dash_gap = 4;
  line.p1.x = area.x1 + 1;
  line.p1.y = y_last;
  line.p2.x = plot.scale_x - 1;
  line.p2.y = y_last;
  lv_draw_line(layer, &line);

  // Level labels, then the last-price tag over them.
  const int32_t text_x = plot.scale_x + SCALE_PAD;
  const int32_t text_width = p.scale_width - 2 * SCALE_PAD + 4;
  const uint32_t mask = app_popup::visible_tick_labels(ys.data(), p.ticks.count, y_last, true, label_height,
                                                       area.y1 + 2, lv_area_get_height(&area) - 4);
  for (int i = 0; i < p.ticks.count && i < 8; ++i) {
    if (!(mask & (1u << i))) continue;
    draw_text(layer, font, p.tick_text[i].data(), text_x, ys[i], text_width, lv_color_hex(COLOR_TEXT), 160);
  }
  lv_draw_rect_dsc_t tag;
  lv_draw_rect_dsc_init(&tag);
  tag.bg_opa = LV_OPA_COVER;
  tag.bg_color = tag_colour;
  tag.radius = 4;
  const int32_t tag_height = label_height + 4;
  lv_area_t tag_area{plot.scale_x + 2, y_last - tag_height / 2, area.x2 - TAG_RIGHT_INSET,
                     y_last - tag_height / 2 + tag_height - 1};
  lv_draw_rect(layer, &tag, &tag_area);
  draw_text(layer, font, p.tag_text.data(), text_x, y_last, text_width, lv_color_hex(COLOR_TEXT_DARK), LV_OPA_COVER);
}

// ---------------------------------------------------------------------------
// Requests
// ---------------------------------------------------------------------------

bool send(const char *verb, int index = -1) {
  char argument[8];
  if (index >= 0) std::snprintf(argument, sizeof(argument), "%d", index);
  const bool sent = info::request(info::Kind::TRADING, verb, index >= 0 ? argument : nullptr);
  if (!sent) ESP_LOGD(TAG, "%s not sent (companion not connected)", verb);
  return sent;
}

void start_pending(TradingSheet &s, Pending what, uint8_t index) {
  s.pending = what;
  s.pending_index = index;
  s.pending_since = esphome::millis();
  s.pending_revision = info::store().trading.revision;
}

// The pace of the automatic refresh follows the timeframe on screen.
uint32_t refresh_every_ms(const TradingSheet &s) {
  const auto &slot = info::store().trading;
  if (!slot.have) return app_popup::chart_refresh_ms(nullptr);
  const info::Trading &t = slot.data;
  const size_t timeframe = s.pending == Pending::TIMEFRAME ? s.pending_index : t.timeframe;
  return app_popup::chart_refresh_ms(timeframe < t.timeframe_count ? t.timeframes[timeframe].c_str() : nullptr);
}

void show_controls(TradingSheet &s, bool shown) {
  s.controls_shown = shown;
  s.hide_pending = false;
  set_hidden(s.ui.controls, !shown);
}

void hide_controls_soon(TradingSheet &s) {
  s.hide_pending = true;
  s.hide_at = esphome::millis() + HIDE_AFTER_CHOICE_MS;
}

void on_refresh(lv_event_t *) {
  TradingSheet &s = sheet();
  if (!send("refresh")) return;
  s.last_refresh_ms = esphome::millis();
  start_pending(s, Pending::REFRESH, 0);
  tick_soon();
}

void on_chart_tap(lv_event_t *) {
  TradingSheet &s = sheet();
  // Nothing to choose from before the first data.
  if (!s.controls_shown && s.ui.chip_signature.empty()) return;
  show_controls(s, !s.controls_shown);
}

void on_timeframe(lv_event_t *event) {
  TradingSheet &s = sheet();
  const auto *index = static_cast<const uint8_t *>(lv_event_get_user_data(event));
  if (!index || !send("tf", *index)) return;
  for (size_t i = 0; i < s.ui.timeframe_chips.size(); ++i) set_checked(s.ui.timeframe_chips[i], i == *index);
  start_pending(s, Pending::TIMEFRAME, *index);
  hide_controls_soon(s);
  tick_soon();
}

void on_symbol(lv_event_t *event) {
  TradingSheet &s = sheet();
  const auto *index = static_cast<const uint8_t *>(lv_event_get_user_data(event));
  if (!index || !send("symbol", *index)) return;
  for (size_t i = 0; i < s.ui.symbol_chips.size(); ++i) set_checked(s.ui.symbol_chips[i], i == *index);
  start_pending(s, Pending::SYMBOL, *index);
  hide_controls_soon(s);
  tick_soon();
}

// ---------------------------------------------------------------------------
// Building and drawing
// ---------------------------------------------------------------------------

lv_obj_t *header_label(lv_obj_t *root, const lv_font_t *font, TextTone tone = TextTone::INHERIT) {
  lv_obj_t *l = label(root, font, "", tone);
  single_line(l, 1, LV_TEXT_ALIGN_LEFT);
  return l;
}

void build(lv_obj_t *root) {
  TradingSheet &s = sheet();
  Ui &ui = s.ui;
  ui = Ui{};
  const Fonts &f = fonts();
  ui.top = top_row(root, "", nullptr, ICON_REFRESH, on_refresh);
  ui.symbol = header_label(root, f.body);
  ui.price = header_label(root, f.body);
  ui.change = header_label(root, f.small);
  ui.detail = header_label(root, f.small, TextTone::SECONDARY);
  ui.chart = glass_panel(root, CHART_X, CHART_Y, CHART_WIDTH, CHART_HEIGHT, true);
  if (ui.chart) {
    lv_obj_set_style_radius(ui.chart, CHART_RADIUS, LV_PART_MAIN);
    lv_obj_add_event_cb(ui.chart, draw_chart, LV_EVENT_DRAW_MAIN_END, nullptr);
    bind_tap(ui.chart, on_chart_tap);
    ui.message = label(ui.chart, f.small, "", TextTone::SECONDARY);
    if (ui.message) {
      single_line(ui.message, CHART_WIDTH - 40, LV_TEXT_ALIGN_CENTER);
      lv_obj_align(ui.message, LV_ALIGN_CENTER, 0, 0);
    }
  }
  // The controls: see-through dark glass over the bottom of the chart,
  // hidden until the chart is tapped. It takes taps itself, so a tap between
  // the chips does not reach the chart.
  ui.controls = glass_panel(root, CONTROLS_X, CONTROLS_Y, CONTROLS_WIDTH, CONTROLS_HEIGHT, true);
  if (ui.controls) {
    lv_obj_set_style_bg_opa(ui.controls, CONTROLS_OPA, LV_PART_MAIN);
    lv_obj_set_style_radius(ui.controls, 24, LV_PART_MAIN);
    lv_obj_add_flag(ui.controls, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(ui.controls, LV_OBJ_FLAG_HIDDEN);
    ui.timeframe_row = box(ui.controls);
    place(ui.timeframe_row, 0, 10, CONTROLS_WIDTH, CHIP_HEIGHT);
    ui.symbol_row = box(ui.controls);
    if (ui.symbol_row) {
      place(ui.symbol_row, 0, 10 + CHIP_HEIGHT + 8, CONTROLS_WIDTH, CHIP_HEIGHT);
      lv_obj_set_scrollable(ui.symbol_row, true);
      lv_obj_set_scroll_dir(ui.symbol_row, LV_DIR_HOR);
      lv_obj_set_scrollbar_mode(ui.symbol_row, LV_SCROLLBAR_MODE_OFF);
      lv_obj_add_flag(ui.symbol_row, LV_OBJ_FLAG_CLICKABLE);
      lv_obj_add_flag(ui.symbol_row, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    }
  }
  s.controls_shown = false;
  s.hide_pending = false;
  s.picture.candle_count = 0;
  s.drawn = false;
  s.drawn_stale = -1;
}

// (Re)creates the chips when the lists change.
void build_chips(TradingSheet &s, const info::Trading &t) {
  Ui &ui = s.ui;
  std::string signature;
  for (size_t i = 0; i < t.timeframe_count; ++i) signature += std::string(t.timeframes[i].c_str()) + "|";
  signature += "#";
  for (size_t i = 0; i < t.symbol_count; ++i) signature += std::string(t.symbols[i].label.c_str()) + "|";
  if (signature == ui.chip_signature) return;
  ui.chip_signature = signature;
  if (ui.timeframe_row) lv_obj_clean(ui.timeframe_row);
  if (ui.symbol_row) lv_obj_clean(ui.symbol_row);
  ui.timeframe_chips.fill(nullptr);
  ui.symbol_chips.fill(nullptr);
  for (size_t i = 0; i < s.chip_index.size(); ++i) s.chip_index[i] = static_cast<uint8_t>(i);

  if (ui.timeframe_row) {
    int32_t total = 0;
    for (size_t i = 0; i < t.timeframe_count; ++i) total += chip_width(t.timeframes[i].c_str()) + (i ? CHIP_GAP : 0);
    int32_t x = (CONTROLS_WIDTH - total) / 2;
    if (x < 10) x = 10;
    for (size_t i = 0; i < t.timeframe_count && i < ui.timeframe_chips.size(); ++i) {
      lv_obj_t *c = chip(ui.timeframe_row, t.timeframes[i].c_str(), on_timeframe, &s.chip_index[i]);
      place(c, x, 0);
      x += chip_width(t.timeframes[i].c_str()) + CHIP_GAP;
      ui.timeframe_chips[i] = c;
    }
  }
  if (ui.symbol_row) {
    int32_t total = 0;
    for (size_t i = 0; i < t.symbol_count; ++i) total += chip_width(t.symbols[i].label.c_str()) + (i ? CHIP_GAP : 0);
    // Centred when they fit, otherwise from the left and scrolling sideways.
    int32_t x = total <= CONTROLS_WIDTH - 20 ? (CONTROLS_WIDTH - total) / 2 : 10;
    for (size_t i = 0; i < t.symbol_count && i < ui.symbol_chips.size(); ++i) {
      lv_obj_t *c = chip(ui.symbol_row, t.symbols[i].label.c_str(), on_symbol, &s.chip_index[i]);
      place(c, x, 0);
      x += chip_width(t.symbols[i].label.c_str()) + CHIP_GAP;
      ui.symbol_chips[i] = c;
    }
    // Room after the last chip so it can scroll clear of the edge.
    lv_obj_t *spacer = box(ui.symbol_row);
    place(spacer, x, 0, 10 - CHIP_GAP > 0 ? 10 - CHIP_GAP : 1, 1);
  }
}

// Places a run of labels side by side, centred in the header; the last one
// is cut with "..." when the run is too wide.
void place_run(lv_obj_t *const *labels, size_t count, int32_t y) {
  int32_t widths[4]{};
  int32_t total = 0;
  size_t shown = 0;
  for (size_t i = 0; i < count && i < 4; ++i) {
    if (!labels[i]) continue;
    const char *text = lv_label_get_text(labels[i]);
    widths[i] = text && *text ? text_width(lv_obj_get_style_text_font(labels[i], LV_PART_MAIN), text) + 1 : 0;
    if (widths[i]) total += widths[i] + (shown++ ? HEADER_GAP : 0);
  }
  if (total > HEADER_WIDTH) {
    for (size_t i = count; i-- > 0;) {
      if (!widths[i]) continue;
      const int32_t cut = total - HEADER_WIDTH;
      widths[i] = widths[i] > cut + 24 ? widths[i] - cut : 24;
      total = HEADER_WIDTH;
      break;
    }
  }
  int32_t x = HEADER_X + (HEADER_WIDTH - total) / 2;
  bool first = true;
  for (size_t i = 0; i < count && i < 4; ++i) {
    if (!labels[i]) continue;
    if (!widths[i]) {
      set_hidden(labels[i], true);
      continue;
    }
    set_hidden(labels[i], false);
    if (!first) x += HEADER_GAP;
    first = false;
    if (lv_obj_get_width(labels[i]) != widths[i]) lv_obj_set_width(labels[i], widths[i]);
    place(labels[i], x, y);
    x += widths[i];
  }
}

void place_header(Ui &ui) {
  const Fonts &f = fonts();
  lv_obj_t *const first[2] = {ui.symbol, ui.price};
  place_run(first, 2, HEADER_LINE1_Y);
  // The second line under the first, both baselines on the font grid.
  lv_obj_t *const second[2] = {ui.change, ui.detail};
  place_run(second, 2, HEADER_LINE1_Y + line_height(f.body) + 1);
}

std::string clock_time(uint32_t epoch) {
  const time_t at = static_cast<time_t>(epoch);
  struct tm local {};
  localtime_r(&at, &local);
  char buffer[16];
  if (widgets::panel_uses_12h())
    std::snprintf(buffer, sizeof(buffer), "%d:%02d %s", local.tm_hour % 12 == 0 ? 12 : local.tm_hour % 12,
                  local.tm_min, local.tm_hour < 12 ? "AM" : "PM");
  else
    std::snprintf(buffer, sizeof(buffer), "%02d:%02d", local.tm_hour, local.tm_min);
  return buffer;
}

// Fills `next` from the data: candles, range, levels, label texts and the
// width of the scale column.
void make_picture(Picture &next, const info::Trading &t) {
  next.candle_count = t.candle_count > next.candles.size() ? next.candles.size() : t.candle_count;
  for (size_t i = 0; i < next.candle_count; ++i)
    next.candles[i] = {t.candles[i].o, t.candles[i].h, t.candles[i].l, t.candles[i].c};
  next.range = app_popup::chart_range(next.candles.data(), next.candle_count);
  next.ticks = {};
  next.tag_text[0] = '\0';
  next.scale_width = SCALE_MIN_WIDTH;
  if (next.candle_count == 0 || !next.range.valid) return;
  const app_popup::Ohlc &last = next.candles[next.candle_count - 1];
  next.last_up = last.c >= last.o;
  const int decimals = app_popup::price_decimals(t.price.c_str(), last.c);
  next.ticks = app_popup::price_ticks(next.range, decimals);
  const lv_font_t *font = scale_font();
  int32_t widest = 0;
  for (int i = 0; i < next.ticks.count && i < 8; ++i) {
    app_popup::format_price(next.ticks.values[i], next.ticks.decimals, next.tick_text[i].data(),
                            next.tick_text[i].size());
    const int32_t w = text_width(font, next.tick_text[i].data());
    if (w > widest) widest = w;
  }
  app_popup::format_price(last.c, decimals, next.tag_text.data(), next.tag_text.size());
  const int32_t w = text_width(font, next.tag_text.data());
  if (w > widest) widest = w;
  next.scale_width = widest + 2 * SCALE_PAD;
  if (next.scale_width < SCALE_MIN_WIDTH) next.scale_width = SCALE_MIN_WIDTH;
}

// Redraws what changed between the picture on screen and the next one: only
// the last candle, the old and new last-price rows and the scale when the
// rest stayed the same (a live 1-minute candle ticking), otherwise the chart.
void show_picture(TradingSheet &s, const Picture &next) {
  Picture &old = s.picture;
  lv_obj_t *chart = s.ui.chart;
  bool same_frame = chart != nullptr && old.candle_count == next.candle_count && next.candle_count != 0 &&
                    old.range.valid && next.range.valid && old.range.low == next.range.low &&
                    old.range.high == next.range.high && old.scale_width == next.scale_width &&
                    old.ticks.count == next.ticks.count;
  for (size_t i = 0; same_frame && i + 1 < next.candle_count; ++i) {
    const app_popup::Ohlc &a = old.candles[i], &b = next.candles[i];
    same_frame = a.o == b.o && a.h == b.h && a.l == b.l && a.c == b.c;
  }
  if (!same_frame) {
    old = next;
    if (chart) lv_obj_invalidate(chart);
    return;
  }
  lv_area_t area;
  lv_obj_get_coords(chart, &area);
  const Plot plot = plot_of(area, old);
  const int32_t old_y = last_price_y(old, plot);
  const app_popup::Ohlc &a = old.candles[old.candle_count - 1], &b = next.candles[next.candle_count - 1];
  const bool changed = a.o != b.o || a.h != b.h || a.l != b.l || a.c != b.c ||
                       std::strcmp(old.tag_text.data(), next.tag_text.data()) != 0;
  old = next;
  if (!changed) return;
  const int32_t new_y = last_price_y(old, plot);
  // The last candle's column, top to bottom of the plot.
  const app_popup::CandleColumn col =
      app_popup::candle_column(old.candle_count - 1, old.candle_count, plot.left, plot.width);
  lv_area_t candle{col.centre - 8, area.y1 + 1, col.centre + 8, area.y2 - 1};
  lv_obj_invalidate_area(chart, &candle);
  // The last-price line before and after, across the chart.
  for (int32_t y : {old_y, new_y}) {
    lv_area_t row{area.x1 + 1, y - 2, plot.scale_x, y + 2};
    lv_obj_invalidate_area(chart, &row);
  }
  // The scale column (labels hidden or shown under the moving tag).
  lv_area_t scale{plot.scale_x, area.y1 + 1, area.x2 - 1, area.y2 - 1};
  lv_obj_invalidate_area(chart, &scale);
}

void render(TradingSheet &s, uint32_t now_ms) {
  Ui &ui = s.ui;
  const auto &slot = info::store().trading;
  const bool connected = companion_runtime_service().connected();
  set_hidden(ui.top.right, !connected);

  // A pending chip / refresh ends when matching data arrived or after 8 s.
  if (s.pending != Pending::NONE) {
    bool done = now_ms - s.pending_since >= LOADING_LIMIT_MS;
    if (slot.revision != s.pending_revision && slot.have) {
      const info::Trading &t = slot.data;
      if (s.pending == Pending::REFRESH) done = true;
      if (s.pending == Pending::TIMEFRAME && t.timeframe == s.pending_index) done = true;
      if (s.pending == Pending::SYMBOL && t.selected == s.pending_index) done = true;
    }
    if (done) {
      s.pending = Pending::NONE;
      s.drawn = false;  // put the chips back to what the data says
    }
  }

  const uint32_t now = info::epoch_now();
  const bool stale = slot.have && now != 0 && slot.data.updated != 0 && now > slot.data.updated &&
                     now - slot.data.updated > STALE_SECONDS;
  const bool loading = s.pending != Pending::NONE;

  if (!slot.have) {
    set_text(ui.symbol, "TradingView");
    set_text(ui.price, "");
    set_text(ui.change, "");
    set_text(ui.detail, loading ? "Loading..." : "");
    place_header(ui);
    set_text(ui.message, connected ? "Waiting for prices from the computer"
                                   : "Prices come from the desktop companion. It is not connected.");
    set_hidden(ui.message, false);
    if (s.picture.candle_count) {
      s.picture.candle_count = 0;
      if (ui.chart) lv_obj_invalidate(ui.chart);
    }
    s.drawn = false;
    return;
  }

  const info::Trading &t = slot.data;
  // Second line: "Gold · 1m", "· 14:02" when old, or "Loading...".
  std::string detail;
  if (loading) {
    detail = "Loading...";
  } else {
    detail = t.name.c_str();
    const char *frame = t.timeframe < t.timeframe_count ? t.timeframes[t.timeframe].c_str() : "";
    if (*frame) {
      if (!detail.empty()) detail += " \xC2\xB7 ";
      detail += frame;
    }
    if (stale) {
      if (!detail.empty()) detail += " \xC2\xB7 ";
      detail += clock_time(t.updated);
    }
  }
  const char *shown_detail = ui.detail ? lv_label_get_text(ui.detail) : nullptr;
  const bool detail_changed = std::strcmp(shown_detail ? shown_detail : "", detail.c_str()) != 0;
  set_text(ui.detail, detail.c_str());

  if (s.drawn && slot.revision == s.drawn_revision && static_cast<int>(stale) == s.drawn_stale) {
    if (detail_changed) place_header(ui);
    return;
  }
  s.drawn = true;
  s.drawn_revision = slot.revision;
  s.drawn_stale = stale;

  set_text(ui.symbol, t.selected < t.symbol_count ? t.symbols[t.selected].label.c_str() : "TradingView");
  set_text(ui.price, t.price.empty() ? "\xE2\x80\x93" : t.price.c_str());
  std::string change = t.change.c_str();
  if (!t.change_percent.empty()) {
    if (!change.empty()) change += " \xC2\xB7 ";
    change += t.change_percent.c_str();
  }
  set_text(ui.change, change.c_str());
  if (ui.change) lv_obj_set_style_text_color(ui.change, lv_color_hex(t.up ? COLOR_GREEN : COLOR_RED), LV_PART_MAIN);
  if (ui.price) lv_obj_set_style_text_opa(ui.price, stale ? 150 : LV_OPA_COVER, LV_PART_MAIN);
  place_header(ui);

  build_chips(s, t);
  // A tapped chip stays active while its data is on the way.
  const size_t timeframe = s.pending == Pending::TIMEFRAME ? s.pending_index : t.timeframe;
  const size_t selected = s.pending == Pending::SYMBOL ? s.pending_index : t.selected;
  for (size_t i = 0; i < ui.timeframe_chips.size(); ++i) set_checked(ui.timeframe_chips[i], i == timeframe);
  for (size_t i = 0; i < ui.symbol_chips.size(); ++i) set_checked(ui.symbol_chips[i], i == selected);

  static Picture next;  // about 1 KB: not on the loop task's stack
  next = Picture{};
  make_picture(next, t);
  show_picture(s, next);
  set_text(ui.message, next.candle_count ? "" : "No candles for this symbol");
  set_hidden(ui.message, next.candle_count != 0);
}

void on_open(OpenReason reason) {
  TradingSheet &s = sheet();
  s.pending = Pending::NONE;
  if (reason == OpenReason::OPENED || esphome::millis() - s.last_refresh_ms >= refresh_every_ms(s)) {
    if (send("refresh")) {
      s.last_refresh_ms = esphome::millis();
      if (info::store().trading.have) start_pending(s, Pending::REFRESH, 0);
    }
  }
}

void on_close(CloseReason) {
  TradingSheet &s = sheet();
  s.ui = Ui{};
  s.drawn = false;
  s.controls_shown = false;
  s.hide_pending = false;
}

uint32_t on_tick(uint32_t now_ms) {
  TradingSheet &s = sheet();
  if (now_ms - s.last_refresh_ms >= refresh_every_ms(s) && send("refresh")) s.last_refresh_ms = now_ms;
  render(s, now_ms);
  if (s.hide_pending) {
    const int32_t left = static_cast<int32_t>(s.hide_at - now_ms);
    if (left <= 0) {
      show_controls(s, false);
    } else if (static_cast<uint32_t>(left) < TICK_MS) {
      return static_cast<uint32_t>(left);
    }
  }
  return TICK_MS;
}

void build_and_render(lv_obj_t *root) {
  build(root);
  render(sheet(), esphome::millis());
}

}  // namespace

void register_trading_sheet() {
  SheetDef def;
  def.name = "trading";
  def.background = Background::COOL;
  def.build = build_and_render;
  def.on_open = on_open;
  def.on_close = on_close;
  def.on_tick = on_tick;
  def.tick_period_ms = TICK_MS;
  TradingSheet &s = sheet();
  s.id = register_sheet(def);
  if (s.id != NO_SHEET) info::register_consumer(info::Kind::TRADING);
}

}  // namespace espdesktop::sheets
