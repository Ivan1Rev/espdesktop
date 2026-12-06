#include "tools_sheet.h"

#include <array>
#include <cstddef>

#include "sheet_ui.h"

#include "esphome/core/log.h"

namespace espdesktop::sheets {
namespace {

constexpr const char *const TAG = "sheets";

// Mock-up 13: the grid fills x 12..468, y 66..468 with three columns and rows.
constexpr int32_t COLUMNS = 3;
constexpr int32_t TILE_WIDTH = 146;
constexpr int32_t TILE_HEIGHT = 128;
constexpr int32_t TILE_GAP = 9;
constexpr int32_t ICON_LABEL_GAP = 9;

struct Tools {
  std::array<ToolTile, MAX_TOOLS> tiles{};
  size_t count{0};
};

Tools &tools() {
  static Tools instance;
  return instance;
}

void on_tile_tap(lv_event_t *event) {
  const auto index = reinterpret_cast<uintptr_t>(lv_event_get_user_data(event));
  const Tools &t = tools();
  if (index < t.count) open(find_sheet(t.tiles[index].sheet));
}

void build(lv_obj_t *root) {
  top_row(root, "Games & tools");
  const Tools &t = tools();
  const Fonts &f = fonts();
  const int32_t icon_height = line_height(f.icon);
  const int32_t label_height = line_height(f.small);
  const int32_t block_top = (TILE_HEIGHT - icon_height - ICON_LABEL_GAP - label_height) / 2;
  int32_t cell = 0;
  for (size_t i = 0; i < t.count; ++i) {
    const ToolTile &tile = t.tiles[i];
    if (find_sheet(tile.sheet) == NO_SHEET) continue;
    const int32_t x = CONTENT_X + (cell % COLUMNS) * (TILE_WIDTH + TILE_GAP);
    const int32_t y = CONTENT_TOP + (cell / COLUMNS) * (TILE_HEIGHT + TILE_GAP);
    ++cell;
    lv_obj_t *panel = glass_tile(root, x, y, TILE_WIDTH, TILE_HEIGHT, on_tile_tap,
                                 reinterpret_cast<void *>(static_cast<uintptr_t>(i)));
    if (!panel) continue;
    // The label first, so button_label() finds the name, not the icon.
    lv_obj_t *name = label(panel, f.small, tile.label);
    single_line(name, TILE_WIDTH - 12, LV_TEXT_ALIGN_CENTER);
    place(name, 6, block_top + icon_height + ICON_LABEL_GAP);
    lv_obj_t *icon = label(panel, f.icon, tile.icon);
    if (icon) lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, block_top);
  }
}

}  // namespace

bool register_tool(const ToolTile &tile) {
  Tools &t = tools();
  if (!tile.sheet || !tile.label || !tile.icon || t.count == t.tiles.size()) {
    ESP_LOGE(TAG, "Tool tile rejected: %s", tile.label ? tile.label : "(no label)");
    return false;
  }
  // Keep the tiles in ascending order; equal orders keep registration order.
  size_t position = t.count;
  while (position > 0 && t.tiles[position - 1].order > tile.order) {
    t.tiles[position] = t.tiles[position - 1];
    --position;
  }
  t.tiles[position] = tile;
  ++t.count;
  return true;
}

void register_tools_sheet() {
  SheetDef def;
  def.name = "tools";
  def.background = Background::WARM;
  def.build = build;
  register_sheet(def);
}

}  // namespace espdesktop::sheets
