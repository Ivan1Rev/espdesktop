// Performance graphs (fork add-on, phase P7): see perf_graph.h.

#include "perf_graph.h"

#include <cstring>
#include <new>

#include "esphome/core/log.h"

#include "perf_history_feed.h"
#include "src/misc/cache/instance/lv_image_cache.h"

#if defined(USE_ESP32)
#include <esp_heap_caps.h>
#endif

namespace espdesktop::perf_graph {
namespace {

using perf_history::Point;
using perf_history::SAMPLES;
using perf_history::Series;

constexpr const char *const TAG = "perf_graph";
// The fill's opacity under the line (mock-up 09: a faint area).
constexpr uint8_t FILL_ALPHA = 70;

struct Graph {
  Series series{Series::CPU};
  uint32_t colour{COLOUR_CPU};
  int32_t width{0};
  int32_t height{0};
  int32_t line_width{2};
  bool fill{false};
  uint8_t *mask{nullptr};
  lv_image_dsc_t image{};
  Point points[SAMPLES]{};
  size_t count{0};
};

void *alloc_psram(size_t bytes) {
#if defined(USE_ESP32)
  void *memory = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (memory) return memory;
#endif
  return lv_malloc(bytes);
}

void free_psram(void *memory) {
#if defined(USE_ESP32)
  heap_caps_free(memory);
#else
  lv_free(memory);
#endif
}

void on_draw(lv_event_t *event) {
  auto *g = static_cast<Graph *>(lv_event_get_user_data(event));
  lv_obj_t *obj = static_cast<lv_obj_t *>(lv_event_get_current_target(event));
  lv_layer_t *layer = lv_event_get_layer(event);
  if (!g || !obj || !layer || g->count == 0) return;
  lv_area_t area;
  lv_obj_get_coords(obj, &area);
  if (g->fill && g->mask) {
    lv_draw_image_dsc_t image;
    lv_draw_image_dsc_init(&image);
    image.src = &g->image;
    image.recolor = lv_color_hex(g->colour);
    image.recolor_opa = LV_OPA_COVER;
    lv_draw_image(layer, &image, &area);
  }
  lv_draw_line_dsc_t line;
  lv_draw_line_dsc_init(&line);
  line.width = g->line_width;
  line.color = lv_color_hex(g->colour);
  line.opa = LV_OPA_COVER;
  line.round_start = 1;
  line.round_end = 1;
  for (size_t i = 0; i + 1 < g->count; ++i) {
    const Point &a = g->points[i], &b = g->points[i + 1];
    if (a.gap || b.gap) continue;
    line.p1.x = area.x1 + a.x;
    line.p1.y = area.y1 + a.y;
    line.p2.x = area.x1 + b.x;
    line.p2.y = area.y1 + b.y;
    lv_draw_line(layer, &line);
  }
  // A single sample (the first 2 s): a dot so the graph is not empty.
  if (g->count == 1 && !g->points[0].gap) {
    line.p1.x = line.p2.x = area.x1 + g->points[0].x;
    line.p1.y = line.p2.y = area.y1 + g->points[0].y;
    lv_draw_line(layer, &line);
  }
}

void on_delete(lv_event_t *event) {
  auto *g = static_cast<Graph *>(lv_event_get_user_data(event));
  if (!g) return;
  if (g->mask) {
    lv_image_cache_drop(&g->image);
    free_psram(g->mask);
  }
  g->~Graph();
  free_psram(g);
}

}  // namespace

lv_obj_t *create(lv_obj_t *parent, Series series, int32_t x, int32_t y, int32_t width, int32_t height, bool fill,
                 int32_t line_width) {
  if (!parent || width < 4 || height < 4) return nullptr;
  void *memory = alloc_psram(sizeof(Graph));
  if (!memory) return nullptr;
  auto *g = new (memory) Graph();
  g->series = series;
  g->colour = series_colour(series);
  g->width = width;
  g->height = height;
  g->line_width = line_width;
  g->fill = fill;
  if (fill) {
    g->mask = static_cast<uint8_t *>(alloc_psram(static_cast<size_t>(width) * static_cast<size_t>(height)));
    if (g->mask) {
      std::memset(g->mask, 0, static_cast<size_t>(width) * static_cast<size_t>(height));
      g->image.header.magic = LV_IMAGE_HEADER_MAGIC;
      g->image.header.cf = LV_COLOR_FORMAT_A8;
      g->image.header.w = width;
      g->image.header.h = height;
      g->image.header.stride = width;
      g->image.data_size = static_cast<uint32_t>(width * height);
      g->image.data = g->mask;
    } else {
      ESP_LOGW(TAG, "No memory for a %ldx%ld graph fill: line only", static_cast<long>(width),
               static_cast<long>(height));
    }
  }
  lv_obj_t *obj = lv_obj_create(parent);
  if (!obj) {
    if (g->mask) free_psram(g->mask);
    g->~Graph();
    free_psram(g);
    return nullptr;
  }
  lv_obj_remove_style_all(obj);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(obj, LV_OBJ_FLAG_EVENT_BUBBLE);
  lv_obj_set_pos(obj, x, y);
  lv_obj_set_size(obj, width, height);
  lv_obj_add_event_cb(obj, on_draw, LV_EVENT_DRAW_MAIN_END, g);
  lv_obj_add_event_cb(obj, on_delete, LV_EVENT_DELETE, g);
  refresh(obj);
  return obj;
}

void refresh(lv_obj_t *graph) {
  if (!graph) return;
  // The Graph is the user data of the draw callback (the first event).
  Graph *g = nullptr;
  const uint32_t events = lv_obj_get_event_count(graph);
  for (uint32_t i = 0; i < events; ++i) {
    lv_event_dsc_t *dsc = lv_obj_get_event_dsc(graph, i);
    if (dsc && lv_event_dsc_get_cb(dsc) == on_draw) {
      g = static_cast<Graph *>(lv_event_dsc_get_user_data(dsc));
      break;
    }
  }
  if (!g) return;
  const perf_history::History &h = perf_history::history();
  // Half the line's width inside the box, so the line is never cut.
  const int32_t inset = (g->line_width + 1) / 2;
  g->count = perf_history::graph_points(h, g->series, inset, inset, g->width - 2 * inset, g->height - 2 * inset,
                                        g->points);
  if (g->mask) {
    perf_history::rasterize_fill(g->points, g->count, g->mask, g->width, g->height, FILL_ALPHA);
    lv_image_cache_drop(&g->image);
  }
  lv_obj_invalidate(graph);
}

}  // namespace espdesktop::perf_graph
