#pragma once

// Shared between widget_card.cpp (the table, the instances, the loop) and the
// one .cpp file of each kind that draws its own content.

#include <cstdint>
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

const lv_font_t *status_font();

}  // namespace espdesktop::widgets
