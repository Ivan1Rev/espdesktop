#pragma once

// Shared between sheet_host.cpp and sheet_ui.cpp only. Sheets use sheet.h and
// sheet_ui.h.

#include "sheet.h"

namespace espdesktop::sheets::internal {

// The 480 x 480 root of a sheet on `layer`: gradient background, white text,
// swallows every touch. nullptr when LVGL is out of memory.
lv_obj_t *create_root(lv_obj_t *layer, Background background);

}  // namespace espdesktop::sheets::internal
