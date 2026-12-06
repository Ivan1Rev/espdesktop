"""Exercise the production swipe guard against lock, modal and screen state."""
from pathlib import Path
import subprocess
import sys
import tempfile
from production_source import definition

ROOT = Path(__file__).resolve().parents[2]
header = (ROOT / 'components/espdesktop/button_grid_navigation.h').read_text()
press_state = header[header.index('struct NavigationGridGesturePress {'):header.index('inline void navigation_grid_screen_gesture(')]
handler = definition(header, 'navigation_grid_screen_gesture')[1]
label_handler = definition(header, 'navigation_active_subpage_label')[1]
registration = definition(header, 'navigation_register_grid_screen_gesture')[1]
release_swipe = definition(header, 'navigation_home_release_swipe')[1]
stubs = r'''
#include <algorithm>
#include <cassert>
#define ESP_LOGD(...) ((void)0)
#include <vector>
#include <string>
using lv_coord_t = int;
constexpr int LV_EVENT_GESTURE=1, LV_DIR_TOP=1, LV_DIR_RIGHT=2, LV_DIR_LEFT=3, LV_EVENT_PRESSED=4, LV_EVENT_RELEASED=5, LV_INDEV_TYPE_POINTER=1;
constexpr int LV_EVENT_SHORT_CLICKED=6, LV_EVENT_CLICKED=7, LV_EVENT_LONG_PRESSED=8, LV_EVENT_LONG_PRESSED_REPEAT=9;
using lv_event_code_t = int;
using lv_dir_t = int;
struct lv_obj_t { int height=480, width=480; bool valid=true; lv_obj_t *parent=nullptr; bool slider=false; } grid, other, overlay, back_button, slider_card, slider;
struct lv_obj_class_t {} lv_slider_class;
struct lv_point_t { int x=0,y=0; };
struct lv_indev_t { int direction=LV_DIR_TOP; lv_point_t point{0,420}, vector{0,-50}; } device;
struct lv_event_t { int code=LV_EVENT_GESTURE; lv_obj_t *target=nullptr; } event;
lv_obj_t *lv_obj_get_parent(lv_obj_t *o) { return o->parent; }
bool lv_obj_check_type(lv_obj_t *o, const lv_obj_class_t *) { return o->slider; }
void *lv_event_get_param(lv_event_t *e) { return e->target; }
// Fork add-on (several home pages): record what the shared handler asks for.
int tap_begins=0, tap_follow_ups=0, home_swipes=0; bool last_on_slider=false, home_swipe_result=false;
int last_swipe_dir=0;
void navigation_home_tap_begin(lv_indev_t *, lv_obj_t *screen, lv_obj_t *) { if (screen) ++tap_begins; }
void navigation_home_tap_follow_up(lv_indev_t *, lv_event_code_t) { ++tap_follow_ups; }
bool navigation_home_page_swipe(lv_indev_t *, lv_obj_t *, lv_dir_t dir, bool on_slider, bool = false) {
  ++home_swipes; last_on_slider=on_slider; last_swipe_dir=dir; return home_swipe_result;
}
// Phase N15: the release fallback for drags LVGL did not take as a gesture.
constexpr int LV_DIR_NONE=0;
constexpr lv_coord_t HOME_PAGE_RELEASE_SWIPE_PX = 40;
bool multiple_pages=false;
bool navigation_multiple_home_pages() { return multiple_pages; }
bool navigation_is_home_screen(lv_obj_t *s) { return s==&grid; }
lv_dir_t navigation_home_release_swipe(lv_coord_t dx, lv_coord_t dy);
// Fork add-on (phase P8): the pull-down from the clock bar sees only downward swipes.
constexpr int LV_DIR_BOTTOM=8;
int pull_downs=0; lv_point_t last_pull_down_start{};
bool navigation_pull_down_settings(lv_indev_t *, lv_obj_t *, const lv_point_t &start) {
  ++pull_downs; last_pull_down_start=start; return false;
}
struct Modal { lv_obj_t *overlay=nullptr; } modal, nested;
bool allowed=true, locked=false, has_pointer=true;
lv_obj_t *active=&grid;
int waited=0, returned=0, distance=50, velocity=3, callbacks=0;
std::vector<lv_obj_t *> screens{&grid};
int lv_event_get_code(lv_event_t *e) { return e->code; }
lv_indev_t *lv_indev_active() { return has_pointer ? &device : nullptr; }
int lv_indev_get_gesture_dir(lv_indev_t *p) { return p->direction; }
bool navigation_display_mode_allows_grid_gesture() { return allowed; }
bool screen_lock_enabled() { return locked; }
Modal &control_modal_active() { return modal; }
Modal &control_modal_nested_active() { return nested; }
lv_obj_t *lv_scr_act() { return active; }
std::vector<lv_obj_t *> &navigation_grid_screens() { return screens; }
void lv_indev_get_point(lv_indev_t *p,lv_point_t *out) { *out=p->point; }
void lv_indev_get_vect(lv_indev_t *p,lv_point_t *out) { *out=p->vector; }
int lv_obj_get_height(lv_obj_t *o) { return o->height; }
int lv_obj_get_width(lv_obj_t *o) { return o->width; }
bool lv_obj_is_valid(lv_obj_t *o) { return o->valid; }
void lv_obj_send_event(lv_obj_t *o, int code, void *data) {
  assert(o == &back_button && code == LV_EVENT_PRESSED && data == nullptr);
  // The rest of this press must be consumed before the Back/Close action runs.
  assert(waited == returned + 1);
  ++returned;
}
void lv_indev_wait_release(lv_indev_t *) { ++waited; }
lv_indev_t *lv_indev_get_next(lv_indev_t *p) { return p ? nullptr : &device; }
int lv_indev_get_type(lv_indev_t *) { return LV_INDEV_TYPE_POINTER; }
void lv_indev_set_gesture_min_distance(lv_indev_t *, int value) { distance=value; }
void lv_indev_set_gesture_min_velocity(lv_indev_t *, int value) { velocity=value; }
void lv_indev_add_event_cb(lv_indev_t *, void (*)(lv_event_t *), int, void *) { ++callbacks; }
struct NavigationSubpageEntry {
  std::string kind, title;
  lv_obj_t *screen=nullptr, *back_button=nullptr;
} entry;
std::vector<NavigationSubpageEntry> subpages;
std::vector<NavigationSubpageEntry> &navigation_subpages() { return subpages; }
struct NavigationHomeTargetEntry { std::string label, config; } parent;
int selected_slot = 0;
bool has_parent = false;
int navigation_active_subpage_slot() { return selected_slot; }
NavigationSubpageEntry *navigation_find_slot(int slot) { return slot ? &entry : nullptr; }
NavigationHomeTargetEntry *navigation_find_slot_target(int) { return has_parent ? &parent : nullptr; }
struct ParsedCfg { std::string entity; };
ParsedCfg parse_cfg(const std::string &) { return {}; }
bool companion_app_shortcuts_enabled(const ParsedCfg &) { return false; }
namespace companion_shortcut_catalog { std::string app_label(const std::string &) { return "App"; } }
'''
checks = r'''
void send(int code) { event.code=code; navigation_grid_screen_gesture(&event); }
void begin(int x, int y) { device.point={x,y}; send(LV_EVENT_PRESSED); }
void gesture(int x, int y, int direction) {
  device.point={x,y}; device.direction=direction; send(LV_EVENT_GESTURE);
}
int main() {
  navigation_register_grid_screen_gesture(nullptr);
  assert(callbacks==0);
  navigation_register_grid_screen_gesture(&grid);
  assert(distance==24 && velocity==1 && callbacks==7);
  navigation_register_grid_screen_gesture(&grid);
  assert(callbacks==7 && screens.size()==1);
  assert(navigation_active_subpage_label().empty());
  selected_slot=1; entry.kind="subpage"; has_parent=true; parent.label="Rooms";
  assert(navigation_active_subpage_label()=="Rooms");
  entry.kind="app_shortcuts"; assert(navigation_active_subpage_label().empty());

  navigation_grid_screen_gesture(nullptr);
  // A gesture without a touch-down never uses stale coordinates.
  gesture(30,240,LV_DIR_RIGHT);
  assert(returned==0 && waited==0);
  begin(40,240); gesture(70,240,LV_DIR_RIGHT); // Home has no Back action.
  assert(returned==0 && waited==0);
  entry.screen=&grid; entry.back_button=&back_button; subpages.push_back(entry);
  for (int direction : {LV_DIR_RIGHT, LV_DIR_TOP}) {
    const int x=direction==LV_DIR_RIGHT ? 40 : 240;
    const int y=direction==LV_DIR_TOP ? 440 : 240;
    begin(x,y); locked=true; gesture(x,y,direction); locked=false;
    begin(x,y); allowed=false; gesture(x,y,direction); allowed=true;
    begin(x,y); modal.overlay=&overlay; gesture(x,y,direction); modal.overlay=nullptr;
    begin(x,y); nested.overlay=&overlay; gesture(x,y,direction); nested.overlay=nullptr;
    begin(x,y); active=&other; gesture(x,y,direction); active=&grid;
    begin(x,y); has_pointer=false; gesture(x,y,direction); has_pointer=true;
    // A new press on an excluded screen cannot inherit the previous origin.
    active=&other; begin(x,y); active=&grid; gesture(x,y,direction);
    begin(x,y); send(LV_EVENT_RELEASED); gesture(x,y,direction);
  }
  begin(200,240); gesture(230,240,LV_DIR_RIGHT);
  begin(-1,240); gesture(30,240,LV_DIR_RIGHT);
  begin(40,240); grid.width=0; gesture(70,240,LV_DIR_RIGHT); grid.width=480;
  begin(40,240); gesture(10,240,LV_DIR_LEFT);
  begin(40,240); back_button.valid=false; gesture(70,240,LV_DIR_RIGHT); back_button.valid=true;
  begin(40,240); subpages[0].back_button=nullptr; gesture(70,240,LV_DIR_RIGHT);
  subpages[0].back_button=&back_button;
  begin(240,100); gesture(240,70,LV_DIR_TOP);
  assert(returned==0 && waited==0);
  for (const auto &kind : {"subpage", "app_shortcuts"}) {
    subpages[0].kind=kind;
    begin(40,240); gesture(70,240,LV_DIR_RIGHT);
  }
  assert(returned==2 && waited==2);
  // A slow swipe crosses the edge zone before LVGL recognizes 24 px travel.
  begin(70,240);
  for (int x=72; x<=96; x+=2) { device.vector={2,0}; device.point={x,240}; }
  gesture(96,240,LV_DIR_RIGHT);
  assert(returned==3 && waited==3);
  // A second gesture from the same held touch cannot navigate again.
  gesture(100,240,LV_DIR_RIGHT);
  assert(returned==3 && waited==3);
  // Moving toward the edge from outside never qualifies.
  begin(81,240); gesture(70,240,LV_DIR_RIGHT);
  assert(returned==3);
  grid.width=800; begin(130,240); gesture(156,240,LV_DIR_RIGHT);
  assert(returned==4 && waited==4);
  begin(134,240); gesture(160,240,LV_DIR_RIGHT);
  assert(returned==4);
  begin(240,440); gesture(240,410,LV_DIR_TOP);
  assert(returned==4 && waited==4);
  // Fork add-on (several home pages): a press reports whether it started on a
  // slider, a home-page swipe wins over Back, and the rest of a tap is handed on.
  grid.width=480; slider_card.parent=&grid; slider.parent=&slider_card; slider.slider=true;
  const int begins=tap_begins;
  event.target=&slider; begin(240,240); event.target=nullptr;
  assert(tap_begins==begins+1);
  gesture(260,240,LV_DIR_RIGHT);
  assert(last_on_slider);
  event.target=&slider_card; begin(240,240); event.target=nullptr;
  gesture(260,240,LV_DIR_LEFT);
  assert(!last_on_slider);
  home_swipe_result=true;
  begin(40,240); gesture(70,240,LV_DIR_RIGHT);
  assert(returned==4 && waited==4);
  home_swipe_result=false;
  const int follow_ups=tap_follow_ups;
  for (int code : {LV_EVENT_SHORT_CLICKED, LV_EVENT_CLICKED, LV_EVENT_LONG_PRESSED, LV_EVENT_RELEASED}) send(code);
  assert(tap_follow_ups==follow_ups+4);
  // Phase P8: only a downward swipe asks the pull-down, with its touch-down
  // point; it runs after the home-page swipe handler, which still sees it.
  const int pulls=pull_downs, swipes=home_swipes;
  begin(240,10); gesture(240,60,LV_DIR_BOTTOM);
  assert(pull_downs==pulls+1 && last_pull_down_start.y==10 && home_swipes==swipes+1);
  begin(240,10); gesture(260,10,LV_DIR_RIGHT);
  assert(pull_downs==pulls+1);
  locked=true; begin(240,10); gesture(240,60,LV_DIR_BOTTOM); locked=false;
  assert(pull_downs==pulls+1);
  // Phase N15: a drag without a gesture turns the page on release when it is
  // >= 40 px and mostly sideways; never with one page, on a slider or after a gesture.
  assert(navigation_home_release_swipe(-40,0)==LV_DIR_LEFT && navigation_home_release_swipe(45,20)==LV_DIR_RIGHT);
  assert(navigation_home_release_swipe(39,0)==LV_DIR_NONE && navigation_home_release_swipe(60,31)==LV_DIR_NONE);
  int before=home_swipes;
  begin(300,240); device.point={250,248}; send(LV_EVENT_RELEASED);
  assert(home_swipes==before);  // one page
  multiple_pages=true;
  begin(300,240); device.point={250,248}; send(LV_EVENT_RELEASED);
  assert(home_swipes==before+1 && last_swipe_dir==LV_DIR_LEFT);
  begin(300,240); device.point={280,240}; send(LV_EVENT_RELEASED);
  assert(home_swipes==before+1);  // too short: a tap
  begin(300,240); gesture(250,240,LV_DIR_LEFT); device.point={200,240}; send(LV_EVENT_RELEASED);
  assert(home_swipes==before+2);  // the gesture only
  event.target=&slider; begin(240,240); event.target=nullptr; device.point={160,240}; send(LV_EVENT_RELEASED);
  assert(home_swipes==before+2);  // a slider keeps the drag
  locked=true; begin(300,240); device.point={200,240}; send(LV_EVENT_RELEASED); locked=false;
  assert(home_swipes==before+2);
  multiple_pages=false;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    source=Path(tmp)/'test.cpp'
    binary=Path(tmp)/'test'
    source.write_text(stubs+press_state+handler+registration+label_handler+release_swipe+checks)
    subprocess.run([sys.argv[1] if len(sys.argv)>1 else 'c++','-std=c++17','-Wall','-Wextra','-Werror',str(source),'-o',str(binary)],check=True)
    subprocess.run([str(binary)],check=True)
print('Left-edge Back and gesture guards passed. Bottom-edge swipes do not navigate.')
