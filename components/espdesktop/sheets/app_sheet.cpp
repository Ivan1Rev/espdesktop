// The default app pop-up (phase P6, mock-up 16).
//
// Gradient tinted from the app picture's average colour (the violet preset
// without a picture). Close at the top left. In the middle the app's picture
// (92 px; the card's icon glyph on a glass square when there is none), its
// name and a status line: "In front on your computer" (green dot) while the
// companion reports the app as focused, "Opened on your computer" right after
// a tap that sent the app's action, nothing otherwise (the protocol tells no
// more). Under it up to six glass tiles: the first four cards of the app's
// shortcut page, "Bring to front" and "Close window" (only when the companion
// offers it). The tiles send exactly what the cards would.
//
// The request (picture, tiles, callbacks) is kept while the sheet is on the
// back stack and dropped when it leaves it.

#include "app_sheet.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

#include "app_popup_logic.h"
#include "sheet.h"
#include "sheet_ui.h"

#include "esphome/core/log.h"

namespace espdesktop::sheets {
namespace {

constexpr const char *const TAG = "app_sheet";
constexpr int32_t ICON_SIDE = 92;
constexpr int32_t ICON_Y = 34;
constexpr int32_t NAME_CENTRE_Y = 144;
constexpr int32_t STATUS_CENTRE_Y = 172;
constexpr int32_t DOT_SIZE = 10;
constexpr uint32_t TICK_MS = 1000;
constexpr size_t MAX_TILES = 6;

// The two fixed tiles' glyphs (44 px card icon font: "Window Restore",
// "Close" in product/v2/icons.json).
constexpr const char *GLYPH_FRONT = "\U000F05B2";
constexpr const char *GLYPH_CLOSE = "\U000F0156";

struct Ui {
  lv_obj_t *status{nullptr};
  lv_obj_t *dot{nullptr};
};

struct AppSheet {
  SheetId id{NO_SHEET};
  AppSheetRequest request{};
  bool have_request{false};
  lv_image_dsc_t icon_descriptor{};
  std::array<int, MAX_TILES> tile_codes{};
  Ui ui{};
  int drawn_status{-1};
  AppSheetSlotOpener opener{nullptr};
};

AppSheet &sheet() {
  static AppSheet instance;
  return instance;
}

void drop_request(AppSheet &s) {
  std::free(s.request.icon);
  s.request = AppSheetRequest{};
  s.have_request = false;
}

void on_tile_tap(lv_event_t *event) {
  AppSheet &s = sheet();
  const int *code = static_cast<const int *>(lv_event_get_user_data(event));
  if (!code || !s.have_request || !s.request.invoke) return;
  const int tile = *code;
  const bool sent = s.request.invoke(tile);
  ESP_LOGD(TAG, "Tile %d for %s: %s", tile, s.request.app_id.c_str(), sent ? "sent" : "not sent");
  if (sent && tile == APP_TILE_CLOSE) {
    // The window is going away: so does its pop-up.
    back();
    return;
  }
  tick_soon();
}

// 0 nothing, 1 opened, 2 in front.
int status_code(const AppSheet &s) {
  if (!s.have_request) return 0;
  if (s.request.focused && s.request.focused()) return 2;
  return s.request.action_sent ? 1 : 0;
}

void render_status(AppSheet &s) {
  const int code = status_code(s);
  if (code == s.drawn_status) return;
  s.drawn_status = code;
  const char *text = code == 2 ? "In front on your computer" : code == 1 ? "Opened on your computer" : "";
  set_text(s.ui.status, text);
  const bool dot = code == 2;
  set_hidden(s.ui.dot, !dot);
  if (!s.ui.status) return;
  const lv_font_t *font = fonts().small;
  const int32_t width = text_width(font, text);
  const int32_t total = dot ? DOT_SIZE + 8 + width : width;
  const int32_t left = (SHEET_SIDE - total) / 2;
  place(s.ui.dot, left, STATUS_CENTRE_Y - DOT_SIZE / 2);
  place(s.ui.status, dot ? left + DOT_SIZE + 8 : left, STATUS_CENTRE_Y - line_height(font) / 2);
}

void build_icon(lv_obj_t *root, AppSheet &s) {
  const int32_t x = (SHEET_SIDE - ICON_SIDE) / 2;
  const AppSheetRequest &r = s.request;
  if (r.icon && r.icon_side == ICON_SIDE) {
    lv_image_dsc_t &d = s.icon_descriptor;
    d = lv_image_dsc_t{};
    d.header.magic = LV_IMAGE_HEADER_MAGIC;
    d.header.cf = LV_COLOR_FORMAT_RGB565A8;
    d.header.w = ICON_SIDE;
    d.header.h = ICON_SIDE;
    d.header.stride = ICON_SIDE * 2;
    d.data_size = static_cast<uint32_t>(ICON_SIDE * ICON_SIDE * 3);
    d.data = r.icon;
    lv_obj_t *image = lv_image_create(root);
    if (!image) return;
    lv_obj_remove_style_all(image);
    lv_obj_set_clickable(image, false);
    lv_image_set_src(image, &d);
    place(image, x, ICON_Y, ICON_SIDE, ICON_SIDE);
    return;
  }
  // No picture: the card's glyph on a glass square.
  lv_obj_t *square = glass_panel(root, x, ICON_Y, ICON_SIDE, ICON_SIDE, false);
  if (!square) return;
  lv_obj_set_style_radius(square, 22, LV_PART_MAIN);
  lv_obj_t *glyph = label(square, fonts().icon, r.glyph.empty() ? GLYPH_FRONT : r.glyph.c_str());
  if (glyph) lv_obj_center(glyph);
}

void build(lv_obj_t *root) {
  AppSheet &s = sheet();
  s.ui = Ui{};
  s.drawn_status = -1;
  top_row(root, "");
  if (!s.have_request) {
    lv_obj_t *message = label(root, fonts().body, "No app");
    single_line(message, 300, LV_TEXT_ALIGN_CENTER);
    place(message, 90, 220);
    return;
  }
  const AppSheetRequest &r = s.request;
  const Fonts &f = fonts();
  build_icon(root, s);

  lv_obj_t *name = label(root, f.body, r.name.c_str());
  single_line(name, 400, LV_TEXT_ALIGN_CENTER);
  place(name, 40, NAME_CENTRE_Y - line_height(f.body) / 2);

  s.ui.dot = box(root);
  if (s.ui.dot) {
    lv_obj_set_size(s.ui.dot, DOT_SIZE, DOT_SIZE);
    lv_obj_set_style_radius(s.ui.dot, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s.ui.dot, lv_color_hex(COLOR_GREEN), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s.ui.dot, LV_OPA_COVER, LV_PART_MAIN);
  }
  s.ui.status = label(root, f.small, "", TextTone::SECONDARY);
  render_status(s);

  // Tiles: shortcuts, then the two fixed ones.
  struct Tile {
    const char *label;
    const char *glyph;
    int code;
  };
  std::array<Tile, MAX_TILES> tiles{};
  size_t count = 0;
  for (size_t i = 0; i < r.shortcuts.size() && i < 4; ++i)
    tiles[count++] = {r.shortcuts[i].label.c_str(), r.shortcuts[i].glyph.c_str(), static_cast<int>(i)};
  tiles[count++] = {"Bring to front", GLYPH_FRONT, APP_TILE_FRONT};
  if (r.can_close && r.can_close()) tiles[count++] = {"Close window", GLYPH_CLOSE, APP_TILE_CLOSE};

  const auto boxes = app_popup::tile_layout(count);
  const int32_t icon_height = line_height(f.icon);
  const int32_t label_height = line_height(f.small);
  constexpr int32_t GAP = 10;
  for (size_t i = 0; i < boxes.size() && i < count; ++i) {
    const auto &b = boxes[i];
    s.tile_codes[i] = tiles[i].code;
    lv_obj_t *tile = glass_tile(root, b.x, b.y, b.width, b.height, on_tile_tap, &s.tile_codes[i]);
    if (!tile) continue;
    // A long name gets a second line ("Command / Palette"), then "...".
    const int32_t text_width_max = b.width - 16;
    const bool two_lines = text_width(f.small, tiles[i].label) > text_width_max;
    const int32_t text_height = two_lines ? 2 * label_height : label_height;
    const int32_t gap = two_lines ? GAP / 2 : GAP;
    const int32_t block_top = (b.height - icon_height - gap - text_height) / 2;
    // The label first, so button_label() finds the name, not the icon.
    lv_obj_t *name_label = label(tile, f.small, tiles[i].label);
    single_line(name_label, text_width_max, LV_TEXT_ALIGN_CENTER);
    if (name_label && two_lines) lv_obj_set_height(name_label, text_height);
    place(name_label, 8, block_top + icon_height + gap);
    lv_obj_t *glyph = label(tile, f.icon, tiles[i].glyph);
    if (glyph) lv_obj_align(glyph, LV_ALIGN_TOP_MID, 0, block_top);
  }
}

void on_close(CloseReason reason) {
  AppSheet &s = sheet();
  s.ui = Ui{};
  s.drawn_status = -1;
  // Widgets only go away when covered / stepping aside; the request stays
  // until the sheet leaves the stack.
  if (reason == CloseReason::CLOSED) drop_request(s);
}

uint32_t on_tick(uint32_t) {
  render_status(sheet());
  return TICK_MS;
}

}  // namespace

void register_app_sheet() {
  SheetDef def;
  def.name = "app";
  def.background = Background::APP;
  def.build = build;
  def.on_close = on_close;
  def.on_tick = on_tick;
  def.tick_period_ms = TICK_MS;
  sheet().id = register_sheet(def);
}

bool app_sheet_available() { return sheet().id != NO_SHEET; }

bool open_app_sheet(AppSheetRequest request) {
  AppSheet &s = sheet();
  if (s.id == NO_SHEET) {
    std::free(request.icon);
    return false;
  }
  if (on_stack(s.id)) {
    // Its widgets would keep showing the request they were built from (a card
    // cannot be tapped through the sheet; only the debug opener gets here).
    std::free(request.icon);
    return false;
  }
  drop_request(s);
  s.request = std::move(request);
  s.have_request = true;
  app_gradient() = s.request.have_average ? app_popup::tint_gradient(s.request.average_rgb) : app_popup::VIOLET;
  ESP_LOGD(TAG, "Pop-up for %s: %u shortcut(s), picture %s", s.request.app_id.c_str(),
           static_cast<unsigned>(s.request.shortcuts.size()), s.request.icon ? "yes" : "no");
  return open(s.id);
}

void set_app_sheet_slot_opener(AppSheetSlotOpener opener) { sheet().opener = opener; }

bool open_app_sheet_by_slot_name(const char *name) {
  if (!name || std::strncmp(name, "app_", 4) != 0 || !sheet().opener) return false;
  const char *digits = name + 4;
  if (*digits == '\0' || std::strlen(digits) > 3) return false;
  int slot = 0;
  for (const char *p = digits; *p; ++p) {
    if (*p < '0' || *p > '9') return false;
    slot = slot * 10 + (*p - '0');
  }
  return slot > 0 && sheet().opener(slot);
}

}  // namespace espdesktop::sheets
