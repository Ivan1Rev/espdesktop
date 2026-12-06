#pragma once

// Performance graphs (fork add-on, phase P7): one LVGL object per graph, drawn
// by ONE draw callback from the performance history (perf_history_feed.h).
//
// An area graph (the "This PC" sheet, mock-up 09) is a filled area at low
// opacity under a 2 px line in the series' colour; the fill is an A8 mask in
// PSRAM (graph width x height bytes, freed with the object) drawn as one
// image. A sparkline (the 1x1 widget, the 2x2 widget) is the line alone.
//
// refresh() recomputes the points (and the mask) and invalidates ONLY the
// graph's own rectangle; call it when history().revision() changed.
// Main loop only.

#include <cstdint>

#include "esphome/components/lvgl/lvgl_esphome.h"

#include "perf_history.h"

namespace espdesktop::perf_graph {

// Series colours (spec section 1): blue CPU, violet GPU, mint memory, amber network.
inline constexpr uint32_t COLOUR_CPU = 0x6AA9FF;
inline constexpr uint32_t COLOUR_GPU = 0xB98CFF;
inline constexpr uint32_t COLOUR_MEMORY = 0x5FD6A3;
inline constexpr uint32_t COLOUR_NETWORK = 0xFFB340;

inline uint32_t series_colour(perf_history::Series series) {
  switch (series) {
    case perf_history::Series::CPU: return COLOUR_CPU;
    case perf_history::Series::GPU: return COLOUR_GPU;
    case perf_history::Series::MEMORY: return COLOUR_MEMORY;
    case perf_history::Series::NETWORK: return COLOUR_NETWORK;
  }
  return COLOUR_CPU;
}

// A graph of `width` x `height` at (x, y) in `parent`. `fill`: the area under
// the line (the sheet); without it a sparkline. Not clickable (taps go to the
// parent). Returns nullptr when out of memory.
lv_obj_t *create(lv_obj_t *parent, perf_history::Series series, int32_t x, int32_t y, int32_t width, int32_t height,
                 bool fill, int32_t line_width = 2);

// Draws the graph again from the history (only its own rectangle).
void refresh(lv_obj_t *graph);

}  // namespace espdesktop::perf_graph
