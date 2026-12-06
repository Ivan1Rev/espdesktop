// The "This PC" sheet (phase P7, mock-up 09).
//
// Navy gradient. Title "This PC", subtitle "last 60 seconds". Four dark glass
// tiles: CPU (load big at the right, "name · temp" under the label), GPU
// ("temp · used / total GB"), Memory ("used of total GB"), Network (download
// rate big, "MB/s down"). Each tile has an area graph of the performance
// history in its colour (blue, violet, mint, amber), drawn by ONE draw
// callback per graph (perf_graph.h). A tile without data says "Not available
// from this computer" instead. A strip at the bottom: Disk %, download,
// upload, fan; items without data are left out and the rest re-centred.
//
// Updates: the tick looks at the history's and the perf slot's revisions
// twice a second and changes only what changed (a new sample redraws the four
// graph rectangles and the labels whose text changed); nothing runs while the
// sheet is closed.

#include "performance_sheet.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>

#include "sheet.h"
#include "sheet_ui.h"

#include "esphome/components/espdesktop/companion_runtime_access.h"
#include "esphome/components/espdesktop/info_feed.h"
#include "esphome/components/espdesktop/perf_graph.h"
#include "esphome/components/espdesktop/perf_history_feed.h"
#include "esphome/core/hal.h"

namespace espdesktop::sheets {
namespace {

using perf_history::NO_VALUE;
using perf_history::Series;

constexpr uint32_t TICK_MS = 500;

// Mock-up 09 at 480 px.
constexpr int32_t TILE_X[2] = {12, 246};
constexpr int32_t TILE_Y[2] = {66, 236};
constexpr int32_t TILE_W = 222;
constexpr int32_t TILE_H = 160;
constexpr int32_t TILE_PAD = 16;
constexpr int32_t GRAPH_X = 10;
constexpr int32_t GRAPH_Y = 74;
constexpr int32_t GRAPH_W = TILE_W - 2 * GRAPH_X;
constexpr int32_t GRAPH_H = TILE_H - GRAPH_Y - 10;
constexpr int32_t STRIP_Y = 406;
constexpr int32_t STRIP_H = 62;
constexpr size_t STRIP_ITEMS = 4;

// Glyphs of fonts().icon_small (common/device/sheets.yaml).
constexpr const char *ICON_ARROW_DOWN = "\U000F0045";
constexpr const char *ICON_ARROW_UP = "\U000F005D";

struct TileUi {
  lv_obj_t *panel{nullptr};
  lv_obj_t *label{nullptr};
  lv_obj_t *value{nullptr};
  lv_obj_t *sub{nullptr};
  lv_obj_t *graph{nullptr};
  lv_obj_t *note{nullptr};
};

struct StripItem {
  lv_obj_t *box{nullptr};
  lv_obj_t *lead{nullptr};   // "Disk" / arrow icon / "Fan"
  lv_obj_t *value{nullptr};  // "64%" / "12.4 MB/s" / "1180"
};

struct Ui {
  TopRow top{};
  std::array<TileUi, 4> tiles{};
  lv_obj_t *strip{nullptr};
  std::array<StripItem, STRIP_ITEMS> items{};
  std::string strip_signature;
};

struct PerformanceSheet {
  SheetId id{NO_SHEET};
  Ui ui{};
  uint32_t drawn_history{0};
  uint32_t drawn_perf{0};
  uint32_t drawn_metrics{0};
  bool drawn_connected{false};
  bool drawn{false};
};

PerformanceSheet &sheet() {
  static PerformanceSheet instance;
  return instance;
}

Series tile_series(size_t i) {
  static const Series series[4] = {Series::CPU, Series::GPU, Series::MEMORY, Series::NETWORK};
  return series[i];
}

const char *tile_name(size_t i) {
  static const char *const names[4] = {"CPU", "GPU", "MEMORY", "NETWORK"};
  return names[i];
}

void build(lv_obj_t *root) {
  PerformanceSheet &s = sheet();
  Ui &ui = s.ui;
  ui = Ui{};
  const Fonts &f = fonts();
  ui.top = top_row(root, "This PC", "last 60 seconds");
  for (size_t i = 0; i < 4; ++i) {
    TileUi &t = ui.tiles[i];
    t.panel = glass_panel(root, TILE_X[i % 2], TILE_Y[i / 2], TILE_W, TILE_H, true);
    if (!t.panel) continue;
    lv_obj_set_style_radius(t.panel, 24, LV_PART_MAIN);
    t.label = label(t.panel, f.small, tile_name(i), TextTone::SECONDARY);
    if (t.label) {
      lv_obj_set_style_text_letter_space(t.label, 1, LV_PART_MAIN);
      place(t.label, TILE_PAD, 22);
    }
    t.value = label(t.panel, f.display_small, "");
    if (t.value) {
      single_line(t.value, 130, LV_TEXT_ALIGN_RIGHT);
      place(t.value, TILE_W - TILE_PAD - 130, 6);
    }
    t.sub = label(t.panel, f.small, "", TextTone::SECONDARY);
    if (t.sub) {
      single_line(t.sub, TILE_W - 2 * TILE_PAD, LV_TEXT_ALIGN_LEFT);
      place(t.sub, TILE_PAD, 50);
    }
    t.graph = perf_graph::create(t.panel, tile_series(i), GRAPH_X, GRAPH_Y, GRAPH_W, GRAPH_H, true, 2);
    t.note = label(t.panel, f.small, "Not available from this computer", TextTone::SECONDARY);
    if (t.note) {
      lv_label_set_long_mode(t.note, LV_LABEL_LONG_MODE_WRAP);
      lv_obj_set_width(t.note, TILE_W - 2 * TILE_PAD);
      lv_obj_set_style_text_align(t.note, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
      place(t.note, TILE_PAD, GRAPH_Y + 14);
      set_hidden(t.note, true);
    }
  }
  ui.strip = glass_panel(root, CONTENT_X, STRIP_Y, CONTENT_WIDTH, STRIP_H, true);
  if (ui.strip) lv_obj_set_style_radius(ui.strip, 24, LV_PART_MAIN);
  s.drawn = false;
}

std::string percent_text(uint16_t value) {
  if (value == NO_VALUE) return "\xE2\x80\x93";
  return std::to_string(value) + "%";
}

std::string rate_with_unit(uint32_t kbps) {
  const perf_history::RateText t = perf_history::rate_text(kbps);
  return std::string(t.value) + " " + t.unit;
}

// The strip: items with data, spread evenly. Made again only when the set of
// items (or their texts' widths) changes; otherwise only the values are written.
struct StripEntry {
  const char *lead_text{nullptr};
  bool lead_icon{false};
  std::string value;
};

void render_strip(Ui &ui, const StripEntry *entries, size_t count) {
  if (!ui.strip) return;
  const Fonts &f = fonts();
  std::string signature;
  for (size_t i = 0; i < count; ++i) {
    signature += entries[i].lead_text;
    signature += "|";
    signature += std::to_string(text_width(f.body, entries[i].value.c_str()) / 6);  // re-centre on width changes
    signature += ";";
  }
  if (signature != ui.strip_signature) {
    ui.strip_signature = signature;
    lv_obj_clean(ui.strip);
    ui.items = {};
    int32_t widths[STRIP_ITEMS] = {};
    int32_t total = 0;
    for (size_t i = 0; i < count; ++i) {
      const int32_t lead =
          entries[i].lead_icon ? 24 : text_width(f.small, entries[i].lead_text);
      widths[i] = lead + 6 + text_width(f.body, entries[i].value.c_str());
      total += widths[i];
    }
    const int32_t space = CONTENT_WIDTH - 2;
    const int32_t gap = count ? (space - total) / static_cast<int32_t>(count + 1) : 0;
    int32_t x = gap;
    const int32_t body_h = line_height(f.body);
    for (size_t i = 0; i < count; ++i) {
      StripItem &item = ui.items[i];
      const int32_t lead_w = entries[i].lead_icon ? 24 : text_width(f.small, entries[i].lead_text);
      item.lead = label(ui.strip, entries[i].lead_icon ? f.icon_small : f.small, entries[i].lead_text,
                        TextTone::SECONDARY);
      item.value = label(ui.strip, f.body, entries[i].value.c_str());
      const int32_t centre_y = (STRIP_H - 2) / 2;
      if (item.lead) {
        const lv_font_t *lead_font = entries[i].lead_icon ? f.icon_small : f.small;
        // Baselines together: the small text sits on the value's baseline.
        const int32_t value_base = centre_y - body_h / 2 + (body_h - f.body->base_line);
        const int32_t lead_h = line_height(lead_font);
        const int32_t y = entries[i].lead_icon ? centre_y - lead_h / 2
                                               : value_base - (lead_h - lead_font->base_line);
        place(item.lead, x, y);
      }
      if (item.value) place(item.value, x + lead_w + 6, centre_y - body_h / 2);
      x += widths[i] + gap;
    }
    return;
  }
  for (size_t i = 0; i < count && i < STRIP_ITEMS; ++i) set_text(ui.items[i].value, entries[i].value.c_str());
}

void render(PerformanceSheet &s) {
  Ui &ui = s.ui;
  const perf_history::History &h = perf_history::history();
  const auto &perf_slot = info::store().perf;
  const auto &runtime = companion_runtime_service();
  const bool connected = runtime.connected();
  const uint32_t metrics_generation = runtime.system_metrics_generation();
  const bool history_changed = !s.drawn || h.revision() != s.drawn_history;
  if (s.drawn && !history_changed && perf_slot.revision == s.drawn_perf && metrics_generation == s.drawn_metrics &&
      connected == s.drawn_connected)
    return;
  s.drawn = true;
  s.drawn_history = h.revision();
  s.drawn_perf = perf_slot.revision;
  s.drawn_metrics = metrics_generation;
  s.drawn_connected = connected;
  const info::Perf *perf = perf_slot.have ? &perf_slot.data : nullptr;

  set_text(ui.top.subtitle, connected ? "last 60 seconds" : "Computer not connected");

  for (size_t i = 0; i < 4; ++i) {
    TileUi &t = ui.tiles[i];
    const Series series = tile_series(i);
    const bool have = h.has_any(series);
    set_hidden(t.graph, !have);
    set_hidden(t.note, have || h.count() == 0);
    if (have && history_changed) perf_graph::refresh(t.graph);
    std::string value, sub;
    switch (series) {
      case Series::CPU: {
        value = percent_text(h.latest(series));
        if (perf && !perf->cpu_name.empty()) sub = perf->cpu_name.c_str();
        if (perf && perf->cpu_temp != info::NO_VALUE) {
          if (!sub.empty()) sub += " \xC2\xB7 ";
          sub += std::to_string(perf->cpu_temp) + "\xC2\xB0" "C";
        }
        break;
      }
      case Series::GPU: {
        value = percent_text(h.latest(series));
        if (perf && perf->gpu_temp != info::NO_VALUE) sub = std::to_string(perf->gpu_temp) + "\xC2\xB0" "C";
        if (perf && perf->gpu_mem_used_mb != info::NO_VALUE && perf->gpu_mem_total_mb != info::NO_VALUE) {
          if (!sub.empty()) sub += " \xC2\xB7 ";
          sub += perf_history::gb_text(perf->gpu_mem_used_mb) + " / " + perf_history::gb_text(perf->gpu_mem_total_mb) +
                 " GB";
        }
        if (sub.empty() && perf && !perf->gpu_name.empty()) sub = perf->gpu_name.c_str();
        break;
      }
      case Series::MEMORY: {
        value = percent_text(h.latest(series));
        if (perf && perf->mem_used_mb != info::NO_VALUE && perf->mem_total_mb != info::NO_VALUE)
          sub = perf_history::gb_text(perf->mem_used_mb) + " of " + perf_history::gb_text(perf->mem_total_mb) + " GB";
        break;
      }
      case Series::NETWORK: {
        uint32_t kbps = perf_history::INPUT_UNKNOWN;
        bool download = h.network_is_download();
        if (perf && perf->net_down_kbps != info::NO_VALUE) {
          kbps = perf->net_down_kbps;
          download = true;
        } else if (h.latest(series) != NO_VALUE) {
          kbps = h.latest(series);
        }
        if (kbps == perf_history::INPUT_UNKNOWN) {
          value = "\xE2\x80\x93";
        } else {
          const perf_history::RateText rate = perf_history::rate_text(kbps);
          value = rate.value;
          sub = std::string(rate.unit) + (download ? " down" : " in + out");
        }
        break;
      }
    }
    set_text(t.value, have ? value.c_str() : "\xE2\x80\x93");
    set_text(t.sub, sub.c_str());
  }

  // Strip: Disk %, download, upload, fan.
  StripEntry entries[STRIP_ITEMS];
  size_t count = 0;
  uint32_t disk = perf && perf->disk_percent != info::NO_VALUE ? perf->disk_percent : info::NO_VALUE;
  if (disk == info::NO_VALUE && connected) {
    const float storage = runtime.system_metrics().storage_usage_percent;
    if (std::isfinite(storage)) disk = static_cast<uint32_t>(storage + 0.5f);
  }
  if (disk != info::NO_VALUE) entries[count++] = {"Disk", false, std::to_string(disk) + "%"};
  if (perf && perf->net_down_kbps != info::NO_VALUE)
    entries[count++] = {ICON_ARROW_DOWN, true, rate_with_unit(perf->net_down_kbps)};
  if (perf && perf->net_up_kbps != info::NO_VALUE)
    entries[count++] = {ICON_ARROW_UP, true, rate_with_unit(perf->net_up_kbps)};
  if (perf && perf->fan_rpm != info::NO_VALUE) entries[count++] = {"Fan", false, std::to_string(perf->fan_rpm)};
  set_hidden(ui.strip, count == 0);
  render_strip(ui, entries, count);
}

void on_close(CloseReason) {
  PerformanceSheet &s = sheet();
  s.ui = Ui{};
  s.drawn = false;
}

uint32_t on_tick(uint32_t) {
  render(sheet());
  return TICK_MS;
}

void build_and_render(lv_obj_t *root) {
  build(root);
  render(sheet());
}

}  // namespace

void register_performance_sheet() {
  SheetDef def;
  def.name = "performance";
  def.background = Background::COOL;
  def.build = build_and_render;
  def.on_close = on_close;
  def.on_tick = on_tick;
  def.tick_period_ms = TICK_MS;
  PerformanceSheet &s = sheet();
  s.id = register_sheet(def);
  if (s.id != NO_SHEET) info::register_consumer(info::Kind::PERF);
}

}  // namespace espdesktop::sheets
