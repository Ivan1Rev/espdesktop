#include "calculator_sheet.h"

#include <cstddef>
#include <string>

#include "calculator_logic.h"
#include "sheet_ui.h"
#include "tools_sheet.h"

namespace espdesktop::sheets {
namespace {

using calculator::Key;

// Mock-up 14. Result: right edge at x 456, in the band y 58..128. Keys: four
// columns and five rows in x 12..468, y 134..467.
constexpr int32_t RESULT_X = 24;
constexpr int32_t RESULT_WIDTH = SHEET_SIDE - 2 * RESULT_X;
constexpr int32_t RESULT_BOTTOM = 128;
constexpr int32_t KEYS_TOP = 134;
constexpr int32_t KEY_COLUMNS = 4;
constexpr int32_t KEY_WIDTH = 108;
constexpr int32_t KEY_HEIGHT = 61;
constexpr int32_t KEY_GAP_X = 8;
constexpr int32_t KEY_GAP_Y = 7;

struct KeySpec {
  const char *text;
  Key key;
  KeyStyle style;
  bool icon;
};

// Order of the mock-up: AC +/- % / | 7 8 9 x | 4 5 6 - | 1 2 3 + | 0 . <x =
constexpr KeySpec KEYS[] = {
    {"AC", Key::CLEAR, KeyStyle::LIGHT, false},
    {"\xC2\xB1", Key::SIGN, KeyStyle::LIGHT, false},  // U+00B1 plus-minus
    {"%", Key::PERCENT, KeyStyle::LIGHT, false},
    {calculator::SYMBOL_DIVIDE, Key::DIVIDE, KeyStyle::ACCENT, false},
    {"7", Key::DIGIT_7, KeyStyle::GLASS, false},
    {"8", Key::DIGIT_8, KeyStyle::GLASS, false},
    {"9", Key::DIGIT_9, KeyStyle::GLASS, false},
    {calculator::SYMBOL_MULTIPLY, Key::MULTIPLY, KeyStyle::ACCENT, false},
    {"4", Key::DIGIT_4, KeyStyle::GLASS, false},
    {"5", Key::DIGIT_5, KeyStyle::GLASS, false},
    {"6", Key::DIGIT_6, KeyStyle::GLASS, false},
    {calculator::SYMBOL_SUBTRACT, Key::SUBTRACT, KeyStyle::ACCENT, false},
    {"1", Key::DIGIT_1, KeyStyle::GLASS, false},
    {"2", Key::DIGIT_2, KeyStyle::GLASS, false},
    {"3", Key::DIGIT_3, KeyStyle::GLASS, false},
    {calculator::SYMBOL_ADD, Key::ADD, KeyStyle::ACCENT, false},
    {"0", Key::DIGIT_0, KeyStyle::GLASS, false},
    {".", Key::POINT, KeyStyle::GLASS, false},
    {ICON_BACKSPACE, Key::BACKSPACE, KeyStyle::GLASS, true},
    {"=", Key::EQUALS, KeyStyle::ACCENT, false},
};
constexpr size_t KEY_COUNT = sizeof(KEYS) / sizeof(KEYS[0]);

struct CalculatorSheet {
  calculator::Calculator model{};  // survives closing the sheet
  lv_obj_t *expression{nullptr};
  lv_obj_t *result{nullptr};
};

CalculatorSheet &sheet() {
  static CalculatorSheet instance;
  return instance;
}

// The largest of the three existing display fonts in which the text fits.
const lv_font_t *result_font(const char *text) {
  const Fonts &f = fonts();
  for (const lv_font_t *font : {f.display, f.display_small})
    if (text_width(font, text) <= RESULT_WIDTH) return font;
  return f.title;
}

void render(CalculatorSheet &s) {
  set_text(s.expression, s.model.expression().c_str());
  if (!s.result) return;
  const std::string text = s.model.display();
  const lv_font_t *font = result_font(text.c_str());
  if (lv_obj_get_style_text_font(s.result, LV_PART_MAIN) != font) {
    set_font(s.result, font);
    const int32_t height = line_height(font);
    place(s.result, RESULT_X, RESULT_BOTTOM - height, RESULT_WIDTH, height);
  }
  set_text(s.result, text.c_str());
}

void on_key_tap(lv_event_t *event) {
  const auto index = reinterpret_cast<uintptr_t>(lv_event_get_user_data(event));
  if (index >= KEY_COUNT) return;
  CalculatorSheet &s = sheet();
  s.model.press(KEYS[index].key);
  render(s);
}

void build(lv_obj_t *root) {
  CalculatorSheet &s = sheet();
  const Fonts &f = fonts();
  // The small expression line sits where other sheets have their title.
  const TopRow row = top_row(root, "");
  s.expression = row.title;
  if (s.expression) lv_obj_set_style_text_opa(s.expression, OPA_SECONDARY, LV_PART_MAIN);

  s.result = label(root, f.display, "");
  if (s.result) {
    lv_label_set_long_mode(s.result, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_style_text_align(s.result, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
    const int32_t height = line_height(f.display);
    place(s.result, RESULT_X, RESULT_BOTTOM - height, RESULT_WIDTH, height);
  }

  for (size_t i = 0; i < KEY_COUNT; ++i) {
    const KeySpec &spec = KEYS[i];
    lv_obj_t *key = key_button(root, spec.text, spec.style, on_key_tap, reinterpret_cast<void *>(static_cast<uintptr_t>(i)),
                               spec.icon ? f.icon_small : f.body);
    const int32_t column = static_cast<int32_t>(i) % KEY_COLUMNS;
    const int32_t row_index = static_cast<int32_t>(i) / KEY_COLUMNS;
    place(key, CONTENT_X + column * (KEY_WIDTH + KEY_GAP_X), KEYS_TOP + row_index * (KEY_HEIGHT + KEY_GAP_Y), KEY_WIDTH,
          KEY_HEIGHT);
  }
  render(s);
}

void on_close(CloseReason) {
  CalculatorSheet &s = sheet();
  s.expression = nullptr;
  s.result = nullptr;
}

}  // namespace

void register_calculator_sheet() {
  SheetDef def;
  def.name = "calculator";
  def.background = Background::COOL;
  def.build = build;
  def.on_close = on_close;
  if (register_sheet(def) != NO_SHEET) register_tool({"calculator", "Calculator", ICON_CALCULATOR, 50});
}

}  // namespace espdesktop::sheets
