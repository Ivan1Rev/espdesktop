// Widget kind `now_playing` (V2 phase P4 section E, mock-up 01): what the
// computer's Spotify plays, on a home-screen card.
//
// Wide (2 columns): the rounded cover (104 px, from the player's 120 px
// thumbnail), "SPOTIFY · PLAYING" / "SPOTIFY · PAUSED" in green, title,
// artist and a thin progress line, on a dark green card. One column: the cover
// filling most of the card and the title under it. Nothing to show (Spotify
// closed, nothing loaded, a companion without the Spotify bridge): a music
// note and "Nothing playing".
//
// Redraws: the texts and the cover only when they change, the progress line at
// most every 5 s (its own few pixels). A tap opens the player sheet
// (button_grid_basic_action_driver.h).

#include "widget_card_internal.h"

#include <algorithm>
#include <cstring>

#include <esp_heap_caps.h>

#include "esphome/core/hal.h"
#include "src/misc/cache/instance/lv_image_cache.h"

#include "display_text.h"
#include "media_display_text.h"
#include "now_playing_policy.h"
#include "now_playing_popup.h"
#include "now_playing_state.h"

namespace espdesktop::widgets {
namespace {

namespace np = espdesktop::now_playing;

constexpr uint32_t CARD_GREEN = 0x123A25;   // mock-up 01
constexpr uint32_t SPOTIFY_GREEN = 0x1ED760;
constexpr uint32_t WHITE = 0xFFFFFF;
constexpr int32_t WIDE_PAD = 16;
constexpr int32_t WIDE_COVER = 104;
constexpr int32_t WIDE_GAP = 14;
constexpr int32_t COMPACT_COVER = 88;
constexpr int32_t COVER_RADIUS_WIDE = 18;
constexpr int32_t COVER_RADIUS_COMPACT = 14;
constexpr int32_t LINE_HEIGHT = 4;
constexpr size_t TEXT_LIMIT = 256;
const char *const ICON_MUSIC = "\U000F075A";  // mdi-music, in the 44 px card icon font

struct State {
  bool wide{false};
  uint32_t background{CARD_GREEN};
  int32_t cover_side{WIDE_COVER};
  int32_t line_width{0};
  lv_obj_t *cover{nullptr};        // the picture
  lv_obj_t *placeholder{nullptr};  // rounded box with a note, while there is no picture
  lv_obj_t *status{nullptr};
  lv_obj_t *title{nullptr};
  lv_obj_t *artist{nullptr};
  lv_obj_t *track{nullptr};
  lv_obj_t *fill{nullptr};
  uint8_t *pixels{nullptr};
  lv_image_dsc_t dsc{};
  // What is drawn.
  uint32_t snapshot_revision{0};
  uint32_t cover_revision{UINT32_MAX};
  uint32_t progress_at{0};
  int32_t fill_width{-1};
  int8_t mode{-1};  // 0 nothing playing, 1 a song
};

// One copy of the song for every widget, taken when the store says it changed.
np::Snapshot &song() {
  static np::Snapshot snapshot;
  return snapshot;
}

bool nothing_playing(const np::Snapshot &s) {
  return !np::playback_available(s) || (s.state == np::PlaybackState::STOPPED && s.title.empty());
}

lv_obj_t *plain(lv_obj_t *parent) {
  lv_obj_t *obj = lv_obj_create(parent);
  if (!obj) return nullptr;
  lv_obj_remove_style_all(obj);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(obj, LV_OBJ_FLAG_EVENT_BUBBLE);
  return obj;
}

lv_obj_t *text(lv_obj_t *parent, uint32_t colour) {
  lv_obj_t *label = lv_label_create(parent);
  if (!label) return nullptr;
  lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(label, LV_OBJ_FLAG_EVENT_BUBBLE);
  lv_label_set_text(label, "");
  lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
  lv_obj_set_style_text_color(label, lv_color_hex(colour), LV_PART_MAIN);
  return label;
}

void set_text(lv_obj_t *label, const std::string &value) {
  if (!label) return;
  const char *current = lv_label_get_text(label);
  if (current && value == current) return;
  lv_label_set_display_text(label, value.c_str());
}

void set_hidden(lv_obj_t *obj, bool hidden) {
  if (obj && lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) != hidden) {
    if (hidden) lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
  }
}

int32_t line_height(const lv_font_t *font) { return font ? lv_font_get_line_height(font) : 20; }

void build(Instance &instance) {
  auto *s = new State();
  instance.state = s;
  // A card colour chosen in the editor wins over the tint of the picture.
  const bool custom = !option_raw(instance.options, "card_off_color").empty();
  s->background = CARD_GREEN;
  lv_obj_t *root = instance.root;
  if (!custom) {
    lv_obj_set_style_bg_color(root, lv_color_hex(CARD_GREEN), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(root, lv_obj_get_style_radius(instance.button, LV_PART_MAIN), LV_PART_MAIN);
  } else {
    s->background = lv_color_to_u32(lv_obj_get_style_bg_color(instance.button, LV_PART_MAIN)) & 0xFFFFFF;
  }
  s->placeholder = plain(root);
  if (s->placeholder) {
    lv_obj_set_style_bg_color(s->placeholder, lv_color_hex(mix(s->background, WHITE, 26)), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s->placeholder, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_t *note = text(s->placeholder, SPOTIFY_GREEN);
    if (note) {
      lv_label_set_long_mode(note, LV_LABEL_LONG_MODE_CLIP);
      lv_label_set_text(note, ICON_MUSIC);
      lv_obj_center(note);
    }
  }
  s->cover = lv_image_create(root);
  if (s->cover) {
    lv_obj_remove_flag(s->cover, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s->cover, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(s->cover, LV_OBJ_FLAG_HIDDEN);
  }
  s->status = text(root, SPOTIFY_GREEN);
  s->title = text(root, WHITE);
  s->artist = text(root, mix(s->background, WHITE, 179));
  s->track = plain(root);
  if (s->track) {
    lv_obj_set_style_bg_color(s->track, lv_color_hex(mix(s->background, WHITE, 71)), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s->track, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s->track, LINE_HEIGHT / 2, LV_PART_MAIN);
    s->fill = plain(s->track);
    if (s->fill) {
      lv_obj_set_style_bg_color(s->fill, lv_color_hex(WHITE), LV_PART_MAIN);
      lv_obj_set_style_bg_opa(s->fill, LV_OPA_COVER, LV_PART_MAIN);
      lv_obj_set_style_radius(s->fill, LINE_HEIGHT / 2, LV_PART_MAIN);
      lv_obj_set_size(s->fill, 0, LINE_HEIGHT);
    }
  }
}

void layout(Instance &instance) {
  auto *s = static_cast<State *>(instance.state);
  if (!s) return;
  // The card's size: the root's own size is only applied at LVGL's next
  // layout pass.
  const int32_t width = instance.width;
  const int32_t height = instance.height;
  s->wide = instance.col_span >= 2;
  const lv_font_t *title_font = instance.fonts.title ? instance.fonts.title : instance.fonts.small;
  const lv_font_t *small_font = instance.fonts.small ? instance.fonts.small : title_font;
  const lv_font_t *status = status_font() ? status_font() : small_font;
  if (title_font) lv_obj_set_style_text_font(s->title, title_font, LV_PART_MAIN);
  if (small_font) lv_obj_set_style_text_font(s->artist, small_font, LV_PART_MAIN);
  if (status) {
    lv_obj_set_style_text_font(s->status, status, LV_PART_MAIN);
    lv_obj_set_style_text_letter_space(s->status, status_font() ? 1 : 0, LV_PART_MAIN);
  }
  lv_obj_t *note = s->placeholder ? lv_obj_get_child(s->placeholder, 0) : nullptr;
  if (note && instance.fonts.icon) lv_obj_set_style_text_font(note, instance.fonts.icon, LV_PART_MAIN);
  const int32_t title_h = line_height(title_font), small_h = line_height(small_font), status_h = line_height(status);
  if (s->wide) {
    s->cover_side = std::min<int32_t>(WIDE_COVER, height - 2 * 12);
    const int32_t cover_y = (height - s->cover_side) / 2;
    const int32_t text_x = WIDE_PAD + s->cover_side + WIDE_GAP;
    const int32_t text_w = width - text_x - WIDE_PAD;
    const int32_t centre = height / 2;
    lv_obj_set_pos(s->cover, WIDE_PAD, cover_y);
    lv_obj_set_pos(s->placeholder, WIDE_PAD, cover_y);
    lv_obj_set_size(s->placeholder, s->cover_side, s->cover_side);
    lv_obj_set_style_radius(s->placeholder, COVER_RADIUS_WIDE, LV_PART_MAIN);
    // Mock-up 01 (card 136 px tall): status centre 36, title 60, artist 82, line 104.
    const auto place = [&](lv_obj_t *label, int32_t centre_y, int32_t line_h) {
      if (!label) return;
      lv_obj_set_size(label, text_w, line_h);
      lv_obj_set_pos(label, text_x, centre_y - line_h / 2);
      lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
    };
    place(s->status, centre - 32, status_h);
    place(s->title, centre - 8, title_h);
    place(s->artist, centre + 14, small_h);
    s->line_width = text_w;
    if (s->track) {
      lv_obj_set_size(s->track, text_w, LINE_HEIGHT);
      lv_obj_set_pos(s->track, text_x, centre + 36 - LINE_HEIGHT / 2);
    }
  } else {
    // One column (about 150 px): the title in the small font, so a song name
    // or "Nothing playing" fits on one line.
    if (small_font) lv_obj_set_style_text_font(s->title, small_font, LV_PART_MAIN);
    s->cover_side = std::min<int32_t>(COMPACT_COVER, std::min(width - 24, height - small_h - 26));
    const int32_t top = (height - s->cover_side - 6 - small_h) / 2;
    const int32_t cover_x = (width - s->cover_side) / 2;
    lv_obj_set_pos(s->cover, cover_x, top);
    lv_obj_set_pos(s->placeholder, cover_x, top);
    lv_obj_set_size(s->placeholder, s->cover_side, s->cover_side);
    lv_obj_set_style_radius(s->placeholder, COVER_RADIUS_COMPACT, LV_PART_MAIN);
    if (s->title) {
      lv_obj_set_size(s->title, width - 12, small_h);
      lv_obj_set_pos(s->title, 6, top + s->cover_side + 6);
      lv_obj_set_style_text_align(s->title, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    }
    set_hidden(s->status, true);
    set_hidden(s->artist, true);
    set_hidden(s->track, true);
    s->line_width = 0;
  }
  if (note) lv_obj_center(note);
  // A new size needs a new picture.
  s->cover_revision = UINT32_MAX;
  s->mode = -1;
}

void free_pixels(State &s) {
  if (s.pixels) heap_caps_free(s.pixels);
  s.pixels = nullptr;
}

void update_cover(Instance &instance, State &s, bool force) {
  const np::CoverSummary summary = np::cover_summary();
  if (!force && summary.revision == s.cover_revision) return;
  s.cover_revision = summary.revision;
  const bool have = summary.available && summary.thumbnail != nullptr && s.cover_side > 0;
  if (have) {
    const size_t bytes = static_cast<size_t>(s.cover_side) * s.cover_side * 2;
    if (!s.pixels) s.pixels = static_cast<uint8_t *>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (s.pixels && rounded_cover(summary.thumbnail, 120, summary.big_endian, s.cover_side,
                                  s.wide ? COVER_RADIUS_WIDE : COVER_RADIUS_COMPACT, s.background, s.pixels)) {
      lv_image_cache_drop(&s.dsc);
      std::memset(&s.dsc, 0, sizeof(s.dsc));
      s.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
      s.dsc.header.cf = LV_COLOR_FORMAT_RGB565;
      s.dsc.header.w = s.cover_side;
      s.dsc.header.h = s.cover_side;
      s.dsc.header.stride = s.cover_side * 2;
      s.dsc.data = s.pixels;
      s.dsc.data_size = bytes;
      lv_image_set_src(s.cover, &s.dsc);
      lv_obj_invalidate(s.cover);
      set_hidden(s.cover, false);
      set_hidden(s.placeholder, true);
      return;
    }
  }
  set_hidden(s.cover, true);
  set_hidden(s.placeholder, false);
  free_pixels(s);
}

void update_progress(State &s, uint32_t now, bool force) {
  if (!s.wide || !s.fill) return;
  if (!force && now - s.progress_at < PROGRESS_PERIOD_MS) return;
  s.progress_at = now;
  const np::Snapshot &snapshot = song();
  const uint32_t position = np::playback_available(snapshot) ? np::interpolated_position_ms(snapshot, now) : 0;
  const int32_t fill = progress_width(position, snapshot.duration_ms, s.line_width);
  if (fill == s.fill_width) return;
  s.fill_width = fill;
  lv_obj_set_width(s.fill, fill);
}

void update(Instance &instance, uint32_t now, bool force) {
  auto *s = static_cast<State *>(instance.state);
  if (!s) return;
  // The song: copied once for all widgets when the store moved on.
  static uint32_t copied_revision = 0;
  const uint32_t revision = np::store().revision();
  if (revision != copied_revision) {
    copied_revision = revision;
    song() = np::store().snapshot();
  }
  const np::Snapshot &snapshot = song();
  const bool changed = force || s->snapshot_revision != revision;
  s->snapshot_revision = revision;
  if (changed) {
    const bool nothing = nothing_playing(snapshot);
    if (nothing) {
      set_text(s->status, "SPOTIFY");
      set_text(s->title, "Nothing playing");
      set_text(s->artist, "");
    } else {
      std::string title = espdesktop::media::normalize_media_display_text(snapshot.title, TEXT_LIMIT);
      if (title.empty()) title = "Spotify";
      set_text(s->status, status_line(snapshot.state == np::PlaybackState::PLAYING));
      set_text(s->title, title);
      set_text(s->artist, espdesktop::media::normalize_media_display_text(snapshot.artist, TEXT_LIMIT));
    }
    if (s->wide) set_hidden(s->track, nothing);
    s->mode = nothing ? 0 : 1;
  }
  update_cover(instance, *s, force);
  update_progress(*s, now, changed);
}

void destroy(Instance &instance) {
  auto *s = static_cast<State *>(instance.state);
  if (!s) return;
  lv_image_cache_drop(&s->dsc);
  free_pixels(*s);
  delete s;
  instance.state = nullptr;
}

}  // namespace

const KindOps &now_playing_ops() {
  static const KindOps ops{Kind::NOW_PLAYING, true, build, layout, update, destroy};
  return ops;
}

}  // namespace espdesktop::widgets
