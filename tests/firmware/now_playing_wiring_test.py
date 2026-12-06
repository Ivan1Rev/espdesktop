#!/usr/bin/env python3
"""Check the YAML side of the Spotify add-ons.

- The two panel settings (now_playing_auto_open, screen_clock_bar_now_playing)
  are off by default, stored as panel settings and bound at boot.
- The Spotify package gives the sheet its artwork slot and font and binds it.
- The clock-bar now-playing icon: the production lambda that the package
  appends to clock_bar_apply is compiled with the production packing helpers
  and only LVGL and the panel state stubbed.
"""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile
import yaml

parser = argparse.ArgumentParser()
parser.add_argument('--root', type=Path, default=Path(__file__).resolve().parents[2])
root = parser.parse_args().root


class Loader(yaml.SafeLoader):
    pass


Loader.add_constructor('!lambda', lambda loader, node: loader.construct_scalar(node))
Loader.add_constructor('!extend', lambda loader, node: 'extend ' + loader.construct_scalar(node))
Loader.add_constructor('!include', lambda loader, node: 'include ' + loader.construct_scalar(node))


def load(path):
    return yaml.load((root / path).read_text(), Loader)


display = load('common/config/display.yaml')
package = load('common/device/now_playing_popup.yaml')
settings = json.loads((root / 'product/v2/panel_settings.json').read_text())['scalar_settings']
entities = {entry['key']: entry
            for entry in json.loads((root / 'product/v2/entity_names.json').read_text())['entities']}

# ── Panel settings ───────────────────────────────────────────────────────────
switches = {s['id']: s for s in display['switch']}
boot = str(display['esphome']['on_boot'])
for key, switch_id, setting, triggers in (
        ('screen_clock_bar_now_playing', 'clock_bar_now_playing_enabled', 'SCREEN_CLOCK_BAR_NOW_PLAYING',
         [{'script.execute': 'clock_bar_apply'}]),
        ('now_playing_auto_open', 'now_playing_auto_open_enabled', 'NOW_PLAYING_AUTO_OPEN', None)):
    assert settings[key] == {'default': '0', 'type': 'switch'}, 'Add-on settings are off by default'
    assert entities[key]['domain'] == 'switch' and switch_id in entities[key]['objectIds']
    switch = switches[switch_id]
    assert switch['name'] == '${entity_' + key + '}'
    assert switch['internal'] is True and switch['optimistic'] is False
    assert f'ScalarSetting::{setting}, "1"' in switch['turn_on_action'][0]['lambda']
    assert f'ScalarSetting::{setting}, "0"' in switch['turn_off_action'][0]['lambda']
    for trigger in ('on_turn_on', 'on_turn_off'):
        assert switch.get(trigger) == triggers
    assert f'Setting::{setting}, [](std::string_view value)' in boot
    assert f'id({switch_id}).publish_state(value == "1");' in boot

# ── The Spotify package ──────────────────────────────────────────────────────
assert package['esphome']['build_flags'] == ['-DESPDESKTOP_NOW_PLAYING_POPUP']
bind = package['esphome']['on_boot'][0]['then'][0]['lambda']
assert 'bindings.transport_font = id(font_icon_popup)->get_lv_font();' in bind
assert 'bindings.artwork = id(now_playing_popup_artwork);' in bind
assert 'return id(now_playing_auto_open_enabled).state;' in bind
assert 'id(clock_bar_apply).execute();' in bind
assert 'espdesktop::now_playing::popup_bind(bindings);' in bind

fonts = {f['id']: f for f in package['font']}
transport = fonts['font_icon_popup']
assert sorted(transport['glyphs']) == sorted(['\U000F040A', '\U000F03E4', '\U000F04AD', '\U000F04AE'])
font_file = (root / 'builds' / transport['file']).resolve()
assert font_file.is_file(), 'The transport font is found from builds/'
# Phase P5: the lyrics view's small player strip.
small_transport = fonts['font_icon_popup_small']
assert sorted(small_transport['glyphs']) == sorted(['\U000F040A', '\U000F03E4', '\U000F04AD'])
assert small_transport['file'] == transport['file'] and small_transport['size'] < transport['size']
assert 'bindings.transport_font_small = id(font_icon_popup_small)->get_lv_font();' in bind

slot = package['artwork_image'][0]
assert slot['id'] == 'now_playing_popup_artwork'
assert (slot['resize'], slot['resize_mode'], slot['type'], slot['byte_order'], slot['format']) == \
    ('480x480', 'COVER', 'RGB565', 'LITTLE_ENDIAN', 'JPEG')
state_header = (root / 'components/espdesktop/now_playing_state.h').read_text()
assert 'inline constexpr uint16_t ARTWORK_SIDE = 480;' in state_header, 'The advertised cover is the slot size'

icon = package['lvgl']['top_layer']['widgets'][0]['obj']
assert icon['id'] == 'now_playing_status_icon' and icon['hidden'] is True and icon['clickable'] is False
label = icon['widgets'][0]['label']
assert label['text'] == '\U000F0387' and label['text_font'] == 'font_icon_sheet' and label['text_color'] == 0x1ED760
sheet_glyphs = load('common/device/sheets.yaml')['font'][0]['glyphs']
for glyph in ('\U000F0387', '\U000F02D1', '\U000F02D5', '\U000F0411', '\U000F0CB8'):
    assert glyph in sheet_glyphs, 'The 24 px sheet font has every glyph the Spotify sheet and the bar draw'

scripts = {s['id']: s for s in package['script']}
assert set(scripts) == {'extend clock_bar_apply', 'extend clock_bar_hide'}
apply_lambda = scripts['extend clock_bar_apply']['then'][0]['lambda']
hide_lambda = scripts['extend clock_bar_hide']['then'][0]['lambda']
assert len(scripts['extend clock_bar_apply']['then']) == 1 and len(scripts['extend clock_bar_hide']['then']) == 1
for code in (apply_lambda, hide_lambda):
    assert '.execute()' not in code and 'delay' not in code, 'No timers and no other scripts: only on a change'
# The stock scripts they extend exist.
assert {'clock_bar_apply', 'clock_bar_hide'} <= {s['id'] for s in display['script']}

for name, value in (('screen_width', '480'), ('screen_height', '480'), ('main_page_pad_top', '40')):
    apply_lambda = apply_lambda.replace('${' + name + '}', value)
assert '${' not in apply_lambda

header = (root / 'components/espdesktop/clock_bar.h').read_text()
hidden_helper = header[header.index('inline void clock_bar_set_widget_hidden'):
                       header.index('inline void hide_clock_bar_top_layer_widgets')]
packing = header[header.index('struct ClockBarRightIcons'):header.index('inline void clock_bar_prepare_text_label')]

source = r'''
#include <cassert>
#include <cstdio>
constexpr int LV_OBJ_FLAG_HIDDEN = 1;
constexpr int LV_ALIGN_TOP_RIGHT = 3;
using lv_coord_t = int;
struct lv_obj_t { int width = 0; int height = 0; bool hidden = false; int x = 12345; int y = 12345; int aligns = 0; };
int lv_obj_get_width(lv_obj_t *obj) { return obj->width; }
int lv_obj_get_height(lv_obj_t *obj) { return obj->height; }
bool lv_obj_has_flag(lv_obj_t *obj, int) { return obj->hidden; }
void lv_obj_add_flag(lv_obj_t *obj, int) { obj->hidden = true; }
void lv_obj_clear_flag(lv_obj_t *obj, int) { obj->hidden = false; }
void lv_obj_align(lv_obj_t *obj, int align, int x, int y) {
  assert(align == LV_ALIGN_TOP_RIGHT);
  obj->x = x;
  obj->y = y;
  ++obj->aligns;
}
''' + hidden_helper + packing + r'''
lv_coord_t clock_bar_current_screen_width(lv_coord_t fallback) { return fallback; }
lv_coord_t clock_bar_current_screen_height(lv_coord_t fallback) { return fallback; }
struct ClockBarVisibility { bool reserve_space = false; bool visible = false; };
bool bar_visible = true;
ClockBarVisibility clock_bar_resolve_visibility(bool enabled, lv_obj_t *, int, bool) {
  ClockBarVisibility result;
  result.reserve_space = enabled;
  result.visible = enabled && bar_visible;
  return result;
}
struct App {
  App &display() { return *this; }
  int target_mode() const { return 0; }
  bool target_schedule_inactive() const { return false; }
} espdesktop_app;
struct Switch { bool state = false; };
Switch clock_bar_enabled{true}, clock_bar_now_playing_enabled{true};
struct Page { lv_obj_t *obj; };
lv_obj_t home_screen;
Page main_page_value{&home_screen};
Page *main_page = &main_page_value;
// 48 x 44 boxes with a 24 px glyph, as on the panel.
lv_obj_t wifi_box{48, 44}, wifi_glyph{24, 24};
lv_obj_t moon_box{48, 44, true}, moon_glyph{24, 24};
lv_obj_t note_box{48, 44, true}, note_glyph{24, 24};
lv_obj_t *network_status_button = &wifi_box, *network_status_icon_label = &wifi_glyph;
lv_obj_t *night_mode_status_icon = &moon_box, *night_mode_status_icon_label = &moon_glyph;
lv_obj_t *now_playing_status_icon = &note_box, *now_playing_status_icon_label = &note_glyph;
bool song_playing = true;
namespace espdesktop::now_playing { bool playing() { return song_playing; } }
#define id(x) x
void apply() {
''' + apply_lambda + r'''
}
void hide() {
''' + hide_lambda + r'''
}
// Distance from the screen's right edge to the glyph's left and right side.
int glyph_right(const lv_obj_t &box, const lv_obj_t &glyph) { return -box.x + (box.width - glyph.width) / 2; }
int glyph_left(const lv_obj_t &box, const lv_obj_t &glyph) { return glyph_right(box, glyph) + glyph.width; }
int main() {
  // Where the stock layout puts the Wi-Fi icon and, at night, the moon.
  wifi_box.x = -4;
  moon_box.x = -36;

  // Playing, setting on, bar visible: the note sits 8 px left of the Wi-Fi glyph.
  apply();
  assert(!note_box.hidden);
  assert(note_box.x == -36 && note_box.y == 0);  // (40 - 44) / 2 is clamped to 0
  assert(glyph_right(note_box, note_glyph) - glyph_left(wifi_box, wifi_glyph) == 8);

  // With the moon showing it moves one place further left.
  moon_box.hidden = false;
  apply();
  assert(!note_box.hidden && note_box.x == -68);
  assert(glyph_right(note_box, note_glyph) - glyph_left(moon_box, moon_glyph) == 8);
  assert(glyph_right(moon_box, moon_glyph) - glyph_left(wifi_box, wifi_glyph) == 8);
  moon_box.hidden = true;

  // Without the Wi-Fi icon it takes the rightmost place.
  wifi_box.hidden = true;
  apply();
  assert(!note_box.hidden && note_box.x == -4);
  wifi_box.hidden = false;

  // Paused or nothing known, setting off, bar not shown: hidden, never moved.
  const int aligns = note_box.aligns;
  song_playing = false;
  apply();
  assert(note_box.hidden);
  song_playing = true;
  apply();
  assert(!note_box.hidden);
  clock_bar_now_playing_enabled.state = false;
  apply();
  assert(note_box.hidden);
  clock_bar_now_playing_enabled.state = true;
  bar_visible = false;
  apply();
  assert(note_box.hidden);
  bar_visible = true;
  clock_bar_enabled.state = false;
  apply();
  assert(note_box.hidden);
  clock_bar_enabled.state = true;
  assert(note_box.aligns == aligns + 1);
  apply();
  assert(!note_box.hidden && note_box.x == -36);

  // Everything that hides the bar hides the note with it.
  hide();
  assert(note_box.hidden);
  std::puts("now_playing_wiring_test: ok");
  return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='now_playing_wiring') as directory:
    cpp = Path(directory) / 'test.cpp'
    cpp.write_text(source)
    for optimisation in ('-O0', '-O2'):
        binary = Path(directory) / ('test' + optimisation)
        subprocess.run(['c++', '-std=c++17', optimisation, '-Wall', '-Wextra', '-Werror', str(cpp), '-o', str(binary)],
                       check=True)
        subprocess.run([str(binary)], check=True)
