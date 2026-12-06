// Saved layouts on the panel (phase P9, mock-up 12): see layouts_sheet.h.

#include "layouts_sheet.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string>

#include "sheet_ui.h"

#include "esphome/components/espdesktop/layouts_api.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace espdesktop::sheets {
namespace {

namespace L = espdesktop::layouts;

constexpr const char *const TAG = "layouts_sheet";

// Mock-up 12 geometry.
constexpr int32_t TILE_GAP = 8;
constexpr int32_t TILE_WIDTH = (CONTENT_WIDTH - TILE_GAP) / 2;  // 224
constexpr int32_t BIG_TILE_HEIGHT = 168;
constexpr int32_t COMPACT_TILE_HEIGHT = 80;
constexpr int32_t BUTTON_Y = 414;
constexpr int32_t BUTTON_HEIGHT = 54;
constexpr uint32_t HOLD_MS = 800;
constexpr uint32_t TICK_MS = 250;

constexpr std::array<const char *, 8> PRESET_NAMES{"Work", "Trading", "Gaming", "Chill",
                                                   "Study", "Music", "Travel", "Minimal"};

// Thumbnail colours by card kind (mock-up 12 palette).
uint32_t kind_colour(char kind) {
  switch (static_cast<L::CellKind>(kind)) {
    case L::CellKind::APP: return 0x6AA9FF;
    case L::CellKind::SHORTCUT: return 0xB98CFF;
    case L::CellKind::WIDGET: return 0x5FD6A3;
    case L::CellKind::FOLDER: return 0xFFB340;
    case L::CellKind::OTHER: return 0xE8956B;
    default: return 0x888888;
  }
}

struct Thumb {
  std::array<char, L::SUMMARY_CELLS> cells{};
  int32_t gap{4};
  int32_t radius{7};
};

void draw_thumb(lv_event_t *event) {
  auto *obj = static_cast<lv_obj_t *>(lv_event_get_current_target(event));
  const auto *thumb = static_cast<const Thumb *>(lv_event_get_user_data(event));
  if (!obj || !thumb) return;
  lv_layer_t *layer = lv_event_get_layer(event);
  lv_area_t area;
  lv_obj_get_coords(obj, &area);
  const int32_t width = lv_area_get_width(&area), height = lv_area_get_height(&area);
  const int32_t cell_w = (width - 2 * thumb->gap) / 3, cell_h = (height - 2 * thumb->gap) / 3;
  for (int i = 0; i < 9; ++i) {
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    const char kind = thumb->cells[size_t(i)];
    dsc.bg_color = lv_color_hex(kind_colour(kind));
    dsc.bg_opa = kind == static_cast<char>(L::CellKind::EMPTY) ? 110 : 190;
    dsc.radius = thumb->radius;
    const int32_t x = area.x1 + (i % 3) * (cell_w + thumb->gap);
    const int32_t y = area.y1 + (i / 3) * (cell_h + thumb->gap);
    lv_area_t cell{x, y, x + cell_w - 1, y + cell_h - 1};
    lv_draw_rect(layer, &dsc, &cell);
  }
}

// One object, one draw callback: no child per cell.
lv_obj_t *thumbnail(lv_obj_t *parent, int32_t x, int32_t y, int32_t width, int32_t height, const Thumb *thumb) {
  lv_obj_t *obj = box(parent);
  if (!obj) return nullptr;
  place(obj, x, y, width, height);
  lv_obj_add_event_cb(obj, draw_thumb, LV_EVENT_DRAW_MAIN_END, const_cast<Thumb *>(thumb));
  return obj;
}

enum class Confirm : uint8_t { SWITCH, REMOVE, REPLACE };

struct State {
  L::Overview view{};
  uint32_t revision{0};
  // "layouts"
  SheetId list_id{NO_SHEET};
  lv_obj_t *content{nullptr};
  lv_obj_t *subtitle{nullptr};
  std::array<Thumb, L::MAX_LAYOUTS> thumbs{};
  std::array<uint8_t, L::MAX_LAYOUTS> tile_slot{};
  uint32_t pressed_at{0};
  int pressed_tile{-1};
  bool held{false};
  std::string message;  // shown once in the list's subtitle (amber)
  // "layout_save"
  SheetId save_id{NO_SHEET};
  std::array<std::string, 9> names{};
  lv_obj_t *save_subtitle{nullptr};
  bool saving{false};
  // "layout_confirm"
  SheetId confirm_id{NO_SHEET};
  Confirm mode{Confirm::SWITCH};
  uint8_t slot{0};
  std::string name;
  L::Summary summary{};
  std::array<Thumb, L::SUMMARY_PAGES> page_thumbs{};
};

State &state() {
  static State instance;
  return instance;
}

const L::Tile *tile_for(const State &s, uint8_t slot) {
  for (size_t i = 0; i < s.view.count; ++i)
    if (s.view.tiles[i].slot == slot) return &s.view.tiles[i];
  return nullptr;
}

std::string saved_count_text(const State &s) {
  return "On this panel \xC2\xB7 " + std::to_string(s.view.count) + " saved";
}

void show_message(lv_obj_t *label, const std::string &text, bool warning) {
  if (!label) return;
  set_text(label, text.c_str());
  lv_obj_set_style_text_color(label, lv_color_hex(warning ? COLOR_AMBER : COLOR_TEXT), LV_PART_MAIN);
  lv_obj_set_style_text_opa(label, warning ? lv_opa_t(LV_OPA_COVER) : lv_opa_t(OPA_SECONDARY), LV_PART_MAIN);
}

// ---------------------------------------------------------------------------
// "layouts"
// ---------------------------------------------------------------------------

void open_confirm(Confirm mode, uint8_t slot, const std::string &name) {
  State &s = state();
  s.mode = mode;
  s.slot = slot;
  s.name = name;
  const L::Tile *tile = tile_for(s, slot);
  s.summary = tile ? tile->summary : L::Summary{};
  open(s.confirm_id);
}

void on_tile_pressed(lv_event_t *event) {
  State &s = state();
  s.pressed_tile = int(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  s.pressed_at = esphome::millis();
  s.held = false;
}

void on_tile_pressing(lv_event_t *event) {
  State &s = state();
  const int index = int(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  if (s.held || index != s.pressed_tile || esphome::millis() - s.pressed_at < HOLD_MS) return;
  if (!accepts_press() || size_t(index) >= s.view.count) return;
  s.held = true;
  const L::Tile &tile = s.view.tiles[size_t(index)];
  open_confirm(Confirm::REMOVE, tile.slot, tile.name);
}

void on_tile_tap(lv_event_t *event) {
  State &s = state();
  const auto index = size_t(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  if (s.held) {  // the hold already asked to delete
    s.held = false;
    return;
  }
  if (index >= s.view.count) return;
  const L::Tile &tile = s.view.tiles[index];
  open_confirm(Confirm::SWITCH, tile.slot, tile.name);
}

void on_save_as_tap(lv_event_t *) { open(state().save_id); }

lv_obj_t *layout_tile(lv_obj_t *parent, size_t index, int32_t x, int32_t y, bool compact) {
  State &s = state();
  const L::Tile &tile = s.view.tiles[index];
  const int32_t height = compact ? COMPACT_TILE_HEIGHT : BIG_TILE_HEIGHT;
  void *data = reinterpret_cast<void *>(static_cast<uintptr_t>(index));
  lv_obj_t *panel = glass_tile(parent, x, y, TILE_WIDTH, height, on_tile_tap, data);
  if (!panel) return nullptr;
  lv_obj_add_event_cb(panel, on_tile_pressed, LV_EVENT_PRESSED, data);
  lv_obj_add_event_cb(panel, on_tile_pressing, LV_EVENT_PRESSING, data);
  const bool active = tile.slot == s.view.active_slot;
  if (active) {
    lv_obj_set_style_border_width(panel, 2, LV_PART_MAIN);
    lv_obj_set_style_border_color(panel, lv_color_hex(COLOR_TEXT), LV_PART_MAIN);
    lv_obj_set_style_border_opa(panel, LV_OPA_COVER, LV_PART_MAIN);
  }
  Thumb &thumb = s.thumbs[index];
  thumb.cells = tile.summary.cells[0];
  const Fonts &f = fonts();
  char detail[32];
  if (active) std::snprintf(detail, sizeof(detail), "Active");
  else if (s.view.modified && tile.slot == s.view.last_slot) std::snprintf(detail, sizeof(detail), "Changed");
  else std::snprintf(detail, sizeof(detail), "%u card%s", unsigned(tile.summary.cards),
                     tile.summary.cards == 1 ? "" : "s");
  if (compact) {
    thumb.gap = 3;
    thumb.radius = 4;
    thumbnail(panel, 10, 9, 60, 60, &thumb);
    // The name first, so button_label() finds it.
    lv_obj_t *name = label(panel, f.small, tile.name);
    single_line(name, TILE_WIDTH - 92, LV_TEXT_ALIGN_LEFT);
    place(name, 82, 14);
    lv_obj_t *sub = label(panel, f.small, detail, TextTone::SECONDARY);
    single_line(sub, TILE_WIDTH - 92, LV_TEXT_ALIGN_LEFT);
    place(sub, 82, 40);
    return panel;
  }
  thumb.gap = 4;
  thumb.radius = 7;
  // "Work · Active", centred as one line under the thumbnail.
  const std::string tail = std::string(" \xC2\xB7 ") + detail;
  const int32_t tail_width = text_width(f.small, tail.c_str());
  const int32_t name_width = std::min<int32_t>(text_width(f.small, tile.name), TILE_WIDTH - 20 - tail_width);
  const int32_t left = (TILE_WIDTH - 2 - name_width - tail_width) / 2;
  lv_obj_t *name = label(panel, f.small, tile.name);
  single_line(name, name_width, LV_TEXT_ALIGN_LEFT);
  place(name, left, 124);
  lv_obj_t *sub = label(panel, f.small, tail.c_str(), TextTone::SECONDARY);
  place(sub, left + name_width, 124);
  thumbnail(panel, (TILE_WIDTH - 2 - 118) / 2, 12, 118, 100, &thumb);
  return panel;
}

void fill_list(State &s) {
  if (!s.content) return;
  lv_obj_clean(s.content);
  L::overview(&s.view);
  s.revision = L::revision();
  if (s.subtitle) {
    if (!s.message.empty()) show_message(s.subtitle, s.message, true);
    else show_message(s.subtitle, saved_count_text(s), false);
  }
  const Fonts &f = fonts();
  if (!s.view.available) {
    lv_obj_t *text = label(s.content, f.small, "Layout storage is not available on this panel", TextTone::SECONDARY);
    single_line(text, CONTENT_WIDTH, LV_TEXT_ALIGN_CENTER);
    place(text, 0, 150);
    return;
  }
  if (s.view.count == 0) {
    lv_obj_t *title = label(s.content, f.body, "No saved layouts yet");
    single_line(title, CONTENT_WIDTH, LV_TEXT_ALIGN_CENTER);
    place(title, 0, 120);
    lv_obj_t *text = label(s.content, f.small, "Save what is on the screen now, then switch back to it any time.",
                           TextTone::SECONDARY);
    lv_obj_set_width(text, CONTENT_WIDTH - 40);
    lv_obj_set_style_text_align(text, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    place(text, 20, 165);
    return;
  }
  const bool compact = s.view.count > 4;
  const int32_t height = compact ? COMPACT_TILE_HEIGHT : BIG_TILE_HEIGHT;
  for (size_t i = 0; i < s.view.count; ++i) {
    const int32_t x = int32_t(i % 2) * (TILE_WIDTH + TILE_GAP);
    const int32_t y = int32_t(i / 2) * (height + TILE_GAP);
    layout_tile(s.content, i, x, y, compact);
  }
}

void build_list(lv_obj_t *root) {
  State &s = state();
  s.view = L::Overview{};
  const TopRow row = top_row(root, "Layouts", "On this panel", ICON_PLUS, on_save_as_tap);
  s.subtitle = row.subtitle;
  s.content = box(root);
  place(s.content, CONTENT_X, CONTENT_TOP, CONTENT_WIDTH, BUTTON_Y - CONTENT_TOP - 4);
  lv_obj_t *save = key_button(root, "Save current layout as\xE2\x80\xA6", KeyStyle::PRIMARY, on_save_as_tap, nullptr,
                              fonts().small);
  place(save, CONTENT_X, BUTTON_Y, CONTENT_WIDTH, BUTTON_HEIGHT);
  lv_obj_set_style_radius(save, BUTTON_HEIGHT / 2, LV_PART_MAIN);
  fill_list(s);
  s.message.clear();
}

void on_list_close(CloseReason) {
  State &s = state();
  s.content = nullptr;
  s.subtitle = nullptr;
  s.held = false;
  s.pressed_tile = -1;
}

uint32_t on_list_tick(uint32_t) {
  State &s = state();
  if (L::revision() != s.revision) fill_list(s);
  return TICK_MS;
}

// ---------------------------------------------------------------------------
// "layout_save": the name chooser
// ---------------------------------------------------------------------------

void on_name_tap(lv_event_t *event) {
  State &s = state();
  const auto index = size_t(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  if (index >= s.names.size() || s.saving || L::busy()) return;
  const std::string &name = s.names[index];
  for (size_t i = 0; i < s.view.count; ++i) {
    if (name == s.view.tiles[i].name) {
      open_confirm(Confirm::REPLACE, s.view.tiles[i].slot, name);
      return;
    }
  }
  uint8_t slot = 0;
  for (uint8_t candidate = 1; candidate <= L::MAX_LAYOUTS && !slot; ++candidate)
    if (!tile_for(s, candidate)) slot = candidate;
  if (!slot) {
    show_message(s.save_subtitle, "All 8 are in use: delete one first", true);
    return;
  }
  if (L::request(L::Op::SAVE, slot, name.c_str())) {
    s.saving = true;
    show_message(s.save_subtitle, "Saving\xE2\x80\xA6", false);
  }
}

void build_save(lv_obj_t *root) {
  State &s = state();
  L::overview(&s.view);
  s.saving = false;
  char subtitle[48];
  std::snprintf(subtitle, sizeof(subtitle), "%u of 8 used", unsigned(s.view.count));
  const TopRow row = top_row(root, "Save layout as", subtitle);
  s.save_subtitle = row.subtitle;
  for (size_t i = 0; i < PRESET_NAMES.size(); ++i) s.names[i] = PRESET_NAMES[i];
  // "Layout N": the first number not taken.
  for (unsigned n = unsigned(s.view.count) + 1;; ++n) {
    const std::string candidate = "Layout " + std::to_string(n);
    bool taken = false;
    for (size_t i = 0; i < s.view.count; ++i) taken = taken || candidate == s.view.tiles[i].name;
    if (!taken || n > 99) {
      s.names[8] = candidate;
      break;
    }
  }
  constexpr int32_t KEY_WIDTH = 146, KEY_HEIGHT = 96, KEY_GAP = 9;
  for (size_t i = 0; i < s.names.size(); ++i) {
    bool saved = false;
    for (size_t t = 0; t < s.view.count; ++t) saved = saved || s.names[i] == s.view.tiles[t].name;
    lv_obj_t *key = key_button(root, s.names[i].c_str(), saved ? KeyStyle::LIGHT : KeyStyle::GLASS, on_name_tap,
                               reinterpret_cast<void *>(static_cast<uintptr_t>(i)), fonts().small);
    place(key, CONTENT_X + int32_t(i % 3) * (KEY_WIDTH + KEY_GAP), CONTENT_TOP + int32_t(i / 3) * (KEY_HEIGHT + KEY_GAP),
          KEY_WIDTH, KEY_HEIGHT);
  }
  lv_obj_t *hint = label(root, fonts().small,
                         "Cards and pages only, never the settings. A lighter name is saved already: choosing it "
                         "replaces that layout.",
                         TextTone::SECONDARY);
  lv_obj_set_width(hint, CONTENT_WIDTH - 20);
  lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  place(hint, CONTENT_X + 10, CONTENT_TOP + 3 * (KEY_HEIGHT + KEY_GAP) + 4);
}

void on_save_close(CloseReason) { state().save_subtitle = nullptr; }

// ---------------------------------------------------------------------------
// "layout_confirm"
// ---------------------------------------------------------------------------

void on_cancel_tap(lv_event_t *) { back(); }

void on_confirm_tap(lv_event_t *) {
  State &s = state();
  if (L::busy()) return;
  switch (s.mode) {
    case Confirm::SWITCH:
      if (L::request(L::Op::APPLY, s.slot)) close_all();
      break;
    case Confirm::REMOVE:
      if (L::request(L::Op::REMOVE, s.slot)) open(s.list_id);
      break;
    case Confirm::REPLACE:
      if (L::request(L::Op::SAVE, s.slot, s.name.c_str())) open(s.list_id);
      break;
  }
}

void centred_text(lv_obj_t *root, int32_t y, const char *text, TextTone tone, uint32_t colour = 0) {
  lv_obj_t *l = label(root, fonts().small, text, tone);
  if (!l) return;
  lv_obj_set_width(l, CONTENT_WIDTH - 20);
  lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  if (colour) lv_obj_set_style_text_color(l, lv_color_hex(colour), LV_PART_MAIN);
  place(l, CONTENT_X + 10, y);
}

void build_confirm(lv_obj_t *root) {
  State &s = state();
  L::overview(&s.view);
  char title[64];
  const char *verb = s.mode == Confirm::SWITCH ? "Switch to" : s.mode == Confirm::REMOVE ? "Delete" : "Replace";
  std::snprintf(title, sizeof(title), "%s %s?", verb, s.name.c_str());
  top_row(root, title);

  // Every page of the layout (the one that is saved, or for Replace the one
  // on the screen now is what goes in: show the stored one it replaces).
  const size_t pages = std::max<size_t>(1, std::min<size_t>(s.summary.pages, L::SUMMARY_PAGES));
  constexpr int32_t THUMB_W = 76, THUMB_H = 64, THUMB_GAP = 16;
  const int32_t total = int32_t(pages) * THUMB_W + int32_t(pages - 1) * THUMB_GAP;
  int32_t x = (SHEET_SIDE - total) / 2;
  lv_obj_t *panel = glass_panel(root, CONTENT_X, CONTENT_TOP + 8, CONTENT_WIDTH, 136, true);
  for (size_t p = 0; p < pages; ++p) {
    Thumb &thumb = s.page_thumbs[p];
    thumb.cells = s.summary.cells[p];
    thumb.gap = 4;
    thumb.radius = 5;
    thumbnail(root, x, CONTENT_TOP + 26, THUMB_W, THUMB_H, &thumb);
    char page[16];
    std::snprintf(page, sizeof(page), "Page %u", unsigned(p + 1));
    lv_obj_t *caption = label(root, fonts().small, page, TextTone::SECONDARY);
    single_line(caption, THUMB_W + THUMB_GAP, LV_TEXT_ALIGN_CENTER);
    place(caption, x - THUMB_GAP / 2, CONTENT_TOP + 26 + THUMB_H + 10);
    x += THUMB_W + THUMB_GAP;
  }
  (void) panel;

  int32_t y = CONTENT_TOP + 164;
  bool can_confirm = true;
  if (s.mode == Confirm::SWITCH) {
    centred_text(root, y, "The cards and pages change. Your settings stay as they are.", TextTone::SECONDARY);
    y += 60;
    if (!s.view.current_saved) {
      bool no_room = false;
      const std::string keep = L::keep_name_for_switch(&no_room);
      centred_text(root, y, "Your current layout has changes that are not saved", TextTone::INHERIT, COLOR_AMBER);
      y += 52;
      if (no_room) {
        centred_text(root, y, "All 8 slots are in use: save it over a layout or delete one first.",
                     TextTone::SECONDARY);
        can_confirm = false;
      } else if (!keep.empty()) {
        const std::string text = "It is kept as \"" + keep + "\" first.";
        centred_text(root, y, text.c_str(), TextTone::SECONDARY);
      }
    }
  } else if (s.mode == Confirm::REMOVE) {
    centred_text(root, y, "The layout is removed from the panel. What is on the screen now does not change.",
                 TextTone::SECONDARY);
  } else {
    const std::string text = "\"" + s.name + "\" will hold the layout that is on the screen now.";
    centred_text(root, y, text.c_str(), TextTone::SECONDARY);
  }

  constexpr int32_t HALF = (CONTENT_WIDTH - 12) / 2;
  lv_obj_t *cancel = key_button(root, "Cancel", KeyStyle::GLASS, on_cancel_tap, nullptr, fonts().small);
  place(cancel, CONTENT_X, BUTTON_Y, HALF, BUTTON_HEIGHT);
  lv_obj_set_style_radius(cancel, BUTTON_HEIGHT / 2, LV_PART_MAIN);
  const char *action = s.mode == Confirm::SWITCH ? "Switch" : s.mode == Confirm::REMOVE ? "Delete" : "Replace";
  lv_obj_t *confirm = key_button(root, action, KeyStyle::PRIMARY, on_confirm_tap, nullptr, fonts().small);
  place(confirm, CONTENT_X + HALF + 12, BUTTON_Y, HALF, BUTTON_HEIGHT);
  lv_obj_set_style_radius(confirm, BUTTON_HEIGHT / 2, LV_PART_MAIN);
  set_enabled(confirm, can_confirm);
}

// ---------------------------------------------------------------------------
// Results of the queued work (main loop)
// ---------------------------------------------------------------------------

void on_done(L::Op op, uint8_t, bool ok, const char *message) {
  State &s = state();
  s.saving = false;
  if (ok) {
    // A save from the name chooser goes back to the list (it shows the new tile).
    if (op == L::Op::SAVE && on_stack(s.save_id)) open(s.list_id);
    return;
  }
  ESP_LOGW(TAG, "Layout operation failed: %s", message);
  s.message = message ? message : "Something went wrong";
  if (op == L::Op::SAVE && is_shown(s.save_id)) {
    show_message(s.save_subtitle, s.message, true);
    s.message.clear();
    return;
  }
  // The list shows it (a failed switch closed every sheet first).
  open(s.list_id);
  if (is_shown(s.list_id) && s.subtitle) show_message(s.subtitle, s.message, true);
}

}  // namespace

void register_layouts_sheets() {
  if (!L::AVAILABLE) return;
  State &s = state();
  SheetDef list;
  list.name = "layouts";
  list.background = Background::GREEN;
  list.build = build_list;
  list.on_close = on_list_close;
  list.on_tick = on_list_tick;
  list.tick_period_ms = TICK_MS;
  s.list_id = register_sheet(list);

  SheetDef save;
  save.name = "layout_save";
  save.background = Background::GREEN;
  save.build = build_save;
  save.on_close = on_save_close;
  s.save_id = register_sheet(save);

  SheetDef confirm;
  confirm.name = "layout_confirm";
  confirm.background = Background::GREEN;
  confirm.build = build_confirm;
  s.confirm_id = register_sheet(confirm);

  L::set_done_callback(on_done);
}

}  // namespace espdesktop::sheets
