#pragma once

// Shared between widget_card.cpp (the table, the instances, the loop) and the
// one .cpp file of each kind that draws its own content.

#include <cstdint>
#include <ctime>
#include <string>

#include "widget_card.h"

namespace espdesktop::widgets {

// One widget card on screen. Created by build(), freed when its root object is
// deleted (the grid deletes it with the card).
struct Instance {
  lv_obj_t *button{nullptr};
  lv_obj_t *root{nullptr};
  lv_obj_t *label{nullptr};  // the card's own label (kinds without own content)
  Kind kind{Kind::NOW_PLAYING};
  std::string options;
  LayoutFonts fonts{};
  int32_t width{0};   // the card's size (the root's, for kinds with own content)
  int32_t height{0};
  int row_span{1};
  int col_span{1};
  bool laid_out{false};
  void *state{nullptr};  // the kind's own state
};

struct KindOps {
  Kind kind;
  // true: the kind draws everything under `root` (the card's icon and label
  // are hidden); false: an icon + label card whose label the kind updates.
  bool own_content;
  void (*build)(Instance &instance);
  void (*layout)(Instance &instance);
  // `force`: draw everything again (just laid out). Called at most four times
  // a second, only while the card's screen is shown and no sheet covers it.
  void (*update)(Instance &instance, uint32_t now_ms, bool force);
  void (*destroy)(Instance &instance);
};

// widget_now_playing.cpp
const KindOps &now_playing_ops();
// widget_timer.cpp
const KindOps &timer_ops();
// widget_clock.cpp (digital), widget_clock_analog.cpp, widget_date.cpp
const KindOps &clock_ops();
const KindOps &clock_analog_ops();
const KindOps &date_ops();
// widget_weather.cpp (phase P3)
const KindOps &weather_ops();
// widget_performance.cpp (phase P7)
const KindOps &performance_ops();

const lv_font_t *status_font();
// The 24 px status icon font (nullptr without the binding).
const lv_font_t *small_icon_font();

// ---- Shared by the clock and date kinds (widget_card.cpp) ----------------

const ClockBindings &clock_bindings();
// The panel's 12 / 24-hour setting (false without the binding).
bool panel_uses_12h();
// The local wall-clock time (the panel's timezone is in TZ). False until the
// panel has the time from NTP.
bool local_now(struct tm &out);
// True while seconds may tick: the display is fully on (not dimmed by the
// screensaver). Set by loop() before it calls the updates.
bool seconds_live();

// The card's colours as the grid styled it: its background and its text
// colour (white on the dark cards, dark on a light custom colour).
uint32_t card_background(const Instance &instance);
uint32_t card_text(const Instance &instance);

// A plain object / a one-line label under `parent`, both passing taps to the
// card. The label keeps its own colour when the card's text colour changes
// (LV_OBJ_FLAG_USER_2, see card_text_contrast.h).
lv_obj_t *make_plain(lv_obj_t *parent);
lv_obj_t *make_label(lv_obj_t *parent);
void set_label_colour(lv_obj_t *label, uint32_t colour);
// Writes only when the text differs (no redraw otherwise). True when written.
bool write_label(lv_obj_t *label, const char *text);
void set_obj_hidden(lv_obj_t *obj, bool hidden);

// Font metrics for placing text by its baseline.
int32_t text_px(const lv_font_t *font, const char *text);
int32_t glyph_top(const lv_font_t *font, uint32_t letter);  // px above the baseline
int32_t font_baseline(const lv_font_t *font);  // label top to baseline
int32_t font_descent(const lv_font_t *font);
// Puts a label of `font` so that its baseline is at `baseline_y`.
void place_on_baseline(lv_obj_t *label, const lv_font_t *font, int32_t x, int32_t baseline_y, int32_t width);

}  // namespace espdesktop::widgets
