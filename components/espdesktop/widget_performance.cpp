// Widget kind `performance` (phase P7, mock-up 02): the computer's load from
// the performance history (perf_history_feed.h) and the info feed's perf data.
//
// Wide card (2x1, mock-up 02 row 3): rows "CPU / GPU / RAM", each a thin bar
// in its colour (blue / violet / mint) and the percentage at the right; at the
// card's right the CPU temperature big with "CPU temp" under it. Rows without
// data are left out (a stock companion sends no GPU: two rows); without a
// temperature the right block shows the network rate instead, without either
// it is left out and the bars grow.
// Small card (1x1, tall): "37%" big, a sparkline of the last 60 s, "Processor".
// Big card (2x2): four mini tiles like the sheet's (label, value, graph).
//
// Updates at the data cadence (every 2 s) and writes only what changed by at
// least one point (bars, labels); a graph redraws only its own rectangle.
// A tap opens the performance sheet ("This PC").

#include "widget_card_internal.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>

#include "companion_runtime_access.h"
#include "info_feed.h"
#include "perf_graph.h"
#include "perf_history_feed.h"

namespace espdesktop::widgets {
namespace {

using perf_history::NO_VALUE;
using perf_history::Series;

constexpr int32_t PAD = 16;
constexpr int32_t BAR_HEIGHT = 10;
constexpr int32_t ROW_PITCH = 25;

enum class Layout : uint8_t { COMPACT, WIDE, LARGE };

struct Row {
  lv_obj_t *label{nullptr};
  lv_obj_t *track{nullptr};
  lv_obj_t *fill{nullptr};
  lv_obj_t *value{nullptr};
  int32_t drawn{-1};  // percentage the bar shows
};

struct Tile {
  lv_obj_t *label{nullptr};
  lv_obj_t *value{nullptr};
  lv_obj_t *note{nullptr};
  lv_obj_t *graph{nullptr};
};

struct State {
  Layout layout{Layout::COMPACT};
  // Wide: CPU, GPU, RAM rows and the right block.
  std::array<Row, 3> rows{};
  lv_obj_t *big{nullptr};      // "61°" / "12.4" / compact "37%"
  lv_obj_t *caption{nullptr};  // "CPU temp" / "MB/s down" / compact "Processor"
  lv_obj_t *message{nullptr};  // no data
  lv_obj_t *spark{nullptr};    // compact sparkline
  // Large: CPU, GPU, Memory, Network tiles.
  std::array<Tile, 4> tiles{};
  // What is laid out / drawn now.
  uint8_t row_mask{0};        // bit per row shown (wide)
  uint8_t right_mode{0xFF};   // 0 none, 1 temperature, 2 network
  bool empty_shown{false};
  uint32_t history_revision{0};
  uint32_t perf_revision{0};
  bool connected{false};
  bool drawn{false};
  int32_t bar_left{0};
  int32_t bar_width{0};
};

struct Fonts {
  const lv_font_t *big;    // Light 40
  const lv_font_t *body;   // 22
  const lv_font_t *small;  // 18
};

Fonts fonts_for(const Instance &instance) {
  const ClockBindings &b = clock_bindings();
  Fonts f{};
  f.small = b.small ? b.small : instance.fonts.small;
  f.body = b.body ? b.body : (instance.fonts.title ? instance.fonts.title : f.small);
  f.big = b.display_small ? b.display_small : (b.title ? b.title : f.body);
  return f;
}

Layout layout_for(int32_t width, int32_t height) {
  if (width >= 250 && height >= 250) return Layout::LARGE;
  if (width >= height * 3 / 2 && width >= 220) return Layout::WIDE;
  return Layout::COMPACT;
}

const char *row_name(size_t row) {
  static const char *const names[3] = {"CPU", "GPU", "RAM"};
  return names[row];
}

Series row_series(size_t row) {
  static const Series series[3] = {Series::CPU, Series::GPU, Series::MEMORY};
  return series[row];
}

const char *tile_name(size_t tile) {
  static const char *const names[4] = {"CPU", "GPU", "MEMORY", "NETWORK"};
  return names[tile];
}

Series tile_series(size_t tile) {
  static const Series series[4] = {Series::CPU, Series::GPU, Series::MEMORY, Series::NETWORK};
  return series[tile];
}

lv_obj_t *bar_object(lv_obj_t *parent, uint32_t colour, lv_opa_t opa) {
  lv_obj_t *obj = make_plain(parent);
  if (!obj) return nullptr;
  lv_obj_set_style_bg_color(obj, lv_color_hex(colour), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(obj, opa, LV_PART_MAIN);
  lv_obj_set_style_radius(obj, BAR_HEIGHT / 2, LV_PART_MAIN);
  return obj;
}

std::string percent_text(uint16_t value) {
  if (value == NO_VALUE) return "\xE2\x80\x93";  // en dash
  return std::to_string(value) + "%";
}

void build(Instance &instance) {
  auto *s = new State();
  instance.state = s;
}

// Everything under root is made again for a new layout (a resize, a row that
// appears or goes); the objects are few.
void clear_objects(Instance &instance, State &s) {
  if (instance.root) lv_obj_clean(instance.root);
  s.rows = {};
  s.tiles = {};
  s.big = s.caption = s.message = s.spark = nullptr;
}

// The cards may centre their text (panel setting "Centre card content"):
// these labels say where their text goes.
lv_obj_t *left_label(lv_obj_t *parent) {
  lv_obj_t *label = make_label(parent);
  if (label) lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
  return label;
}

lv_obj_t *centred_label(lv_obj_t *parent) {
  lv_obj_t *label = make_label(parent);
  if (label) lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  return label;
}

// ---- Wide ------------------------------------------------------------------

void layout_wide(Instance &instance, State &s, uint8_t row_mask, uint8_t right_mode) {
  clear_objects(instance, s);
  s.row_mask = row_mask;
  s.right_mode = right_mode;
  const Fonts f = fonts_for(instance);
  const int32_t width = instance.width, height = instance.height;
  const uint32_t background = card_background(instance), text = card_text(instance);
  const uint32_t secondary = mix(background, text, 170);
  const uint32_t track = mix(background, text, 40);

  const int32_t right_width = right_mode ? std::max<int32_t>(84, width * 30 / 100) : 0;
  const int32_t value_width = text_px(f.body, "100%") + 2;
  const int32_t label_width = text_px(f.small, "RAM") + 4;
  const int32_t value_right = width - right_width - (right_mode ? 6 : PAD);
  s.bar_left = PAD + label_width + 10;
  // The bars end just before the usual two-digit percentage (mock-up 02).
  s.bar_width = std::max<int32_t>(20, value_right - text_px(f.body, "00%") - 12 - s.bar_left);

  int shown = 0;
  for (size_t i = 0; i < 3; ++i)
    if ((row_mask >> i) & 1u) ++shown;
  const int32_t first_centre = height / 2 - (shown - 1) * ROW_PITCH / 2;
  int index = 0;
  for (size_t i = 0; i < 3; ++i) {
    if (!((row_mask >> i) & 1u)) continue;
    Row &r = s.rows[i];
    const int32_t centre = first_centre + index * ROW_PITCH;
    ++index;
    r.label = left_label(instance.root);
    set_label_colour(r.label, secondary);
    write_label(r.label, row_name(i));
    place_on_baseline(r.label, f.small, PAD, centre + glyph_top(f.small, 'C') / 2, label_width);
    r.track = bar_object(instance.root, track, LV_OPA_COVER);
    if (r.track) {
      lv_obj_set_pos(r.track, s.bar_left, centre - BAR_HEIGHT / 2);
      lv_obj_set_size(r.track, s.bar_width, BAR_HEIGHT);
    }
    r.fill = bar_object(instance.root, perf_graph::series_colour(row_series(i)), LV_OPA_COVER);
    if (r.fill) {
      lv_obj_set_pos(r.fill, s.bar_left, centre - BAR_HEIGHT / 2);
      lv_obj_set_size(r.fill, 0, BAR_HEIGHT);
      lv_obj_add_flag(r.fill, LV_OBJ_FLAG_HIDDEN);
    }
    r.value = make_label(instance.root);
    if (r.value) lv_obj_set_style_text_align(r.value, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
    set_label_colour(r.value, text);
    place_on_baseline(r.value, f.body, value_right - value_width, centre + glyph_top(f.body, '0') / 2, value_width);
    r.drawn = -1;
  }

  if (right_mode) {
    const int32_t right_x = width - right_width - 4;
    const int32_t big_cap = glyph_top(f.big, '0'), small_cap = glyph_top(f.small, 'C');
    const int32_t gap = 10;
    const int32_t block = big_cap + gap + small_cap + font_descent(f.small);
    const int32_t top = (height - block) / 2;
    s.big = centred_label(instance.root);
    set_label_colour(s.big, text);
    place_on_baseline(s.big, f.big, right_x, top + big_cap, right_width);
    s.caption = centred_label(instance.root);
    set_label_colour(s.caption, text);
    place_on_baseline(s.caption, f.small, right_x, top + big_cap + gap + small_cap, right_width);
  }
}

void draw_bar(Row &r, State &s, uint16_t value) {
  const int32_t percent = value == NO_VALUE ? -2 : value;
  if (percent == r.drawn) return;
  r.drawn = percent;
  write_label(r.value, percent_text(value).c_str());
  if (!r.fill) return;
  const int32_t width = percent < 0 ? 0 : (s.bar_width * percent + 50) / 100;
  set_obj_hidden(r.fill, width < BAR_HEIGHT / 2);
  if (width >= BAR_HEIGHT / 2) lv_obj_set_width(r.fill, std::max<int32_t>(width, BAR_HEIGHT));
}

// ---- Compact / large -------------------------------------------------------

void layout_compact(Instance &instance, State &s) {
  clear_objects(instance, s);
  const Fonts f = fonts_for(instance);
  const int32_t width = instance.width, height = instance.height;
  const uint32_t background = card_background(instance), text = card_text(instance);
  const int32_t big_cap = glyph_top(f.big, '0'), small_cap = glyph_top(f.small, 'P');
  const int32_t spark_h = std::max<int32_t>(16, height * 18 / 100);
  const int32_t gap = std::max<int32_t>(8, height / 16);
  const int32_t block = big_cap + gap + spark_h + gap + small_cap + font_descent(f.small);
  const int32_t top = (height - block) / 2;
  s.big = centred_label(instance.root);
  set_label_colour(s.big, text);
  place_on_baseline(s.big, f.big, 6, top + big_cap, width - 12);
  const int32_t spark_w = std::min<int32_t>(width - 2 * PAD, 140);
  s.spark = perf_graph::create(instance.root, Series::CPU, (width - spark_w) / 2, top + big_cap + gap, spark_w, spark_h,
                               false, 2);
  s.caption = centred_label(instance.root);
  set_label_colour(s.caption, mix(background, text, 200));
  write_label(s.caption, "Processor");
  place_on_baseline(s.caption, f.small, 6, top + big_cap + gap + spark_h + gap + small_cap, width - 12);
}

void layout_large(Instance &instance, State &s) {
  clear_objects(instance, s);
  const Fonts f = fonts_for(instance);
  const int32_t width = instance.width, height = instance.height;
  const uint32_t background = card_background(instance), text = card_text(instance);
  const uint32_t secondary = mix(background, text, 170);
  const int32_t inner = 12;
  const int32_t tile_w = (width - 3 * inner) / 2, tile_h = (height - 3 * inner) / 2;
  const int32_t small_cap = glyph_top(f.small, 'C'), big_cap = glyph_top(f.body, '0');
  for (size_t i = 0; i < 4; ++i) {
    Tile &t = s.tiles[i];
    const int32_t x = inner + static_cast<int32_t>(i % 2) * (tile_w + inner);
    const int32_t y = inner + static_cast<int32_t>(i / 2) * (tile_h + inner);
    t.label = left_label(instance.root);
    set_label_colour(t.label, secondary);
    lv_obj_set_style_text_letter_space(t.label, 1, LV_PART_MAIN);
    write_label(t.label, tile_name(i));
    place_on_baseline(t.label, f.small, x + 4, y + 4 + small_cap, tile_w - 8);
    t.value = left_label(instance.root);
    set_label_colour(t.value, text);
    place_on_baseline(t.value, f.body, x + 4, y + 4 + small_cap + 10 + big_cap + 6, tile_w - 8);
    const int32_t graph_top = y + 4 + small_cap + 10 + big_cap + 6 + 10;
    const int32_t graph_h = y + tile_h - graph_top;
    t.note = left_label(instance.root);
    set_label_colour(t.note, secondary);
    write_label(t.note, "Not available");
    place_on_baseline(t.note, f.small, x + 4, graph_top + small_cap + 6, tile_w - 8);
    set_obj_hidden(t.note, true);
    if (graph_h >= 12) t.graph = perf_graph::create(instance.root, tile_series(i), x, graph_top, tile_w, graph_h, true, 2);
  }
}

// ---- Content -----------------------------------------------------------------

std::string network_value(const perf_history::History &h, const char **unit) {
  const auto &perf = info::store().perf;
  uint32_t kbps = perf_history::INPUT_UNKNOWN;
  if (perf.have && perf.data.net_down_kbps != info::NO_VALUE) kbps = perf.data.net_down_kbps;
  else if (h.latest(Series::NETWORK) != NO_VALUE) kbps = h.latest(Series::NETWORK);
  if (kbps == perf_history::INPUT_UNKNOWN) {
    *unit = "";
    return "\xE2\x80\x93";
  }
  const perf_history::RateText t = perf_history::rate_text(kbps);
  *unit = t.unit;
  return t.value;
}

void update(Instance &instance, uint32_t, bool force) {
  auto *s = static_cast<State *>(instance.state);
  if (!s) return;
  const perf_history::History &h = perf_history::history();
  const auto &perf = info::store().perf;
  const bool connected = companion_runtime_service().connected();
  if (!force && s->drawn && h.revision() == s->history_revision && perf.revision == s->perf_revision &&
      connected == s->connected)
    return;
  const Layout wanted = layout_for(instance.width, instance.height);
  const bool layout_changed = force || !s->drawn || wanted != s->layout;
  const bool history_changed = layout_changed || h.revision() != s->history_revision;
  s->layout = wanted;
  s->history_revision = h.revision();
  s->perf_revision = perf.revision;
  s->connected = connected;
  s->drawn = true;
  const bool empty = h.count() == 0;

  if (wanted == Layout::WIDE) {
    uint8_t mask = 0;
    for (size_t i = 0; i < 3; ++i)
      if (h.has_any(row_series(i))) mask |= static_cast<uint8_t>(1u << i);
    if (empty) mask = 0;
    const bool temp = perf.have && perf.data.cpu_temp != info::NO_VALUE;
    const bool network = !empty && h.has_any(Series::NETWORK);
    const uint8_t right = empty ? 0 : temp ? 1 : network ? 2 : 0;
    if (layout_changed || mask != s->row_mask || right != s->right_mode || empty != s->empty_shown) {
      layout_wide(instance, *s, mask, right);
      s->empty_shown = empty;
      if (empty) {
        const Fonts f = fonts_for(instance);
        s->message = centred_label(instance.root);
        set_label_colour(s->message, mix(card_background(instance), card_text(instance), 170));
        write_label(s->message, connected ? "Waiting for the computer" : "Computer not connected");
        place_on_baseline(s->message, f.small, 8, instance.height / 2 + glyph_top(f.small, 'W') / 2,
                          instance.width - 16);
      }
    }
    for (size_t i = 0; i < 3; ++i)
      if ((mask >> i) & 1u) draw_bar(s->rows[i], *s, h.latest(row_series(i)));
    if (right == 1) {
      write_label(s->big, (std::to_string(perf.data.cpu_temp) + "\xC2\xB0").c_str());
      write_label(s->caption, "CPU temp");
    } else if (right == 2) {
      const char *unit = "";
      write_label(s->big, network_value(h, &unit).c_str());
      const std::string caption = std::string(unit) + (h.network_is_download() ? " down" : "");
      write_label(s->caption, caption.c_str());
    }
    return;
  }

  if (wanted == Layout::COMPACT) {
    if (layout_changed) layout_compact(instance, *s);
    const uint16_t cpu = h.latest(Series::CPU);
    write_label(s->big, empty ? "\xE2\x80\x93" : percent_text(cpu).c_str());
    if (history_changed) perf_graph::refresh(s->spark);
    return;
  }

  // Large.
  if (layout_changed) layout_large(instance, *s);
  for (size_t i = 0; i < 4; ++i) {
    Tile &t = s->tiles[i];
    const Series series = tile_series(i);
    const bool have = h.has_any(series);
    std::string value;
    if (series == Series::NETWORK) {
      const char *unit = "";
      value = network_value(h, &unit);
      if (*unit) value += std::string(" ") + unit;
    } else {
      value = percent_text(h.latest(series));
    }
    write_label(t.value, have ? value.c_str() : "");
    set_obj_hidden(t.note, have);
    set_obj_hidden(t.graph, !have);
    if (have && history_changed) perf_graph::refresh(t.graph);
  }
}

void layout(Instance &instance) {
  auto *s = static_cast<State *>(instance.state);
  if (!s) return;
  s->drawn = false;
}

void destroy(Instance &instance) {
  delete static_cast<State *>(instance.state);
  instance.state = nullptr;
}

}  // namespace

const KindOps &performance_ops() {
  static const KindOps ops{Kind::PERFORMANCE, true, build, layout, update, destroy};
  return ops;
}

}  // namespace espdesktop::widgets
