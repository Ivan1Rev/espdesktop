#pragma once

// The "Games & tools" launcher: a 3 x 3 grid of glass tiles, one per
// registered tool. A tile opens the sheet it names on top of the launcher.
//
// Adding a tile (from the tool's own register_<name>_sheet()):
//   register_tool({"calculator", "Calculator", ICON_CALCULATOR, 50});
// The icon is a glyph of fonts().icon (the 44 px card icon set); tiles are
// drawn in ascending `order`; a tile whose sheet is not registered is left
// out; cells without a tile stay empty.

#include <cstddef>
#include <cstdint>

namespace espdesktop::sheets {

inline constexpr size_t MAX_TOOLS = 9;

// Suggested `order` values: 2048 10, Snake 20, Tic-tac-toe 30, Memory 40,
// Calculator 50, Timer 60, Calendar 70.
struct ToolTile {
  const char *sheet{nullptr};  // name of a registered sheet
  const char *label{nullptr};  // plain English, sentence case
  const char *icon{nullptr};   // glyph of fonts().icon
  uint8_t order{100};
};

// Returns false when the tile is unusable or all nine cells are taken.
bool register_tool(const ToolTile &tile);

void register_tools_sheet();

}  // namespace espdesktop::sheets
