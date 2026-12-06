// Widget kind `now_playing`, shown to the user as "Music" (V2 phase P4 section
// E, mock-up 01; phase N15): what the computer plays (Spotify, SoundCloud,
// YouTube Music, Apple Music, any player the companion follows), on a
// home-screen card.
//
// Card face (phase N15, owner's notes 15 and 17): by default ONLY our own
// music-note app icon (a rounded square with a warm red-pink gradient and a
// white note), centred on the card in every size and state: no title, no
// album, no text. Three small bars on the icon show that a song plays. With
// the non-default option `widget_cover` ("Card shows: Album cover and song")
// the face is the P4 look:
//
// Wide (2 columns): the rounded cover (104 px, from the player's 120 px
// thumbnail), "SOUNDCLOUD · PLAYING" (the source's name) in green, title,
// artist and a thin progress line, on a dark green card. One column: the cover
// filling most of the card and the title under it. Nothing to show: a music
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
constexpr int32_t ICON_FACE_MAX = 112;
constexpr int32_t BAR_WIDTH = 3;
constexpr int32_t BAR_GAP = 2;
constexpr int32_t BAR_HEIGHTS[3] = {7, 12, 9};

struct State {
  bool icon_face{true};  // false: the album cover (option widget_cover)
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
  lv_obj_t *icon_note{nullptr};    // the white note on the icon
  lv_obj_t *bars[3]{};             // "playing", bottom right on the icon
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
  // Keeps its own colour when the card is pressed (card_text_contrast.h).
  lv_obj_add_flag(label, LV_OBJ_FLAG_USER_2);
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
  s->icon_face = !option_flag(instance.options, "widget_cover");
  // A card colour chosen in the editor wins over the tint of the picture.
  const bool custom = !option_raw(instance.options, "card_off_color").empty();
  s->background = CARD_GREEN;
  lv_obj_t *root = instance.root;
  if (s->icon_face) {
    // The icon sits on the card's own colour, like an app on a tile.
    s->background = card_background(instance);
  } else if (!custom) {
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
  if (s->icon_face) {
    s->icon_note = text(root, WHITE);
    if (s->icon_note) {
      lv_label_set_long_mode(s->icon_note, LV_LABEL_LONG_MODE_CLIP);
      lv_label_set_text(s->icon_note, ICON_MUSIC);
    }
    for (lv_obj_t *&bar : s->bars) {
      bar = plain(root);
      if (!bar) continue;
      lv_obj_set_style_bg_color(bar, lv_color_hex(WHITE), LV_PART_MAIN);
      lv_obj_set_style_bg_opa(bar, LV_OPA_90, LV_PART_MAIN);
      lv_obj_set_style_radius(bar, 1, LV_PART_MAIN);
      lv_obj_add_flag(bar, LV_OBJ_FLAG_HIDDEN);
    }
    set_hidden(s->placeholder, true);
  }
  const uint32_t text_colour = s->icon_face ? card_text(instance) : WHITE;
  s->status = text(root, s->icon_face ? MUSIC_ACCENT : SPOTIFY_GREEN);
  s->title = text(root, text_colour);
  s->artist = text(root, mix(s->background, text_colour, 179));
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
  if (s->icon_face) {
    // Owner's note 17: the icon alone, centred, in every size and state: no
    // title, no album, no status text.
    for (lv_obj_t *obj : {s->status, s->title, s->artist, s->track}) set_hidden(obj, true);
    s->line_width = 0;
    s->cover_side = std::max<int32_t>(40, std::min<int32_t>(ICON_FACE_MAX, std::min(width, height) - 28));
    lv_obj_set_pos(s->cover, (width - s->cover_side) / 2, (height - s->cover_side) / 2);
    // The note in the middle of the icon, the bars in its bottom right corner.
    const int32_t cover_x = lv_obj_get_x_aligned(s->cover), cover_y = lv_obj_get_y_aligned(s->cover);
    if (s->icon_note) {
      if (instance.fonts.icon) lv_obj_set_style_text_font(s->icon_note, instance.fonts.icon, LV_PART_MAIN);
      const int32_t note_h = line_height(instance.fonts.icon);
      lv_obj_set_size(s->icon_note, s->cover_side, note_h);
      lv_obj_set_style_text_align(s->icon_note, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
      lv_obj_set_pos(s->icon_note, cover_x, cover_y + (s->cover_side - note_h) / 2);
    }
    // Bars scaled with the icon (sizes for an 88 px icon).
    const int32_t inset = std::max<int32_t>(8, s->cover_side / 9);
    const int32_t bar_w = std::max<int32_t>(BAR_WIDTH, BAR_WIDTH * s->cover_side / 88);
    const int32_t gap = std::max<int32_t>(BAR_GAP, BAR_GAP * s->cover_side / 88);
    int32_t x = cover_x + s->cover_side - inset - (3 * bar_w + 2 * gap);
    for (int i = 0; i < 3; ++i) {
      if (!s->bars[i]) continue;
      const int32_t bar_h = BAR_HEIGHTS[i] * s->cover_side / 88;
      lv_obj_set_size(s->bars[i], bar_w, bar_h);
      lv_obj_set_pos(s->bars[i], x, cover_y + s->cover_side - inset - bar_h);
      x += bar_w + gap;
    }
  }
  // A new size needs a new picture.
  s->cover_revision = UINT32_MAX;
  s->mode = -1;
}

void free_pixels(State &s) {
  if (s.pixels) heap_caps_free(s.pixels);
  s.pixels = nullptr;
}

// The icon face: the gradient square, made once per layout.
void update_icon(State &s) {
  if (s.cover_revision != UINT32_MAX || s.cover_side <= 0) return;
  s.cover_revision = 0;
  const size_t bytes = static_cast<size_t>(s.cover_side) * s.cover_side * 2;
  free_pixels(s);
  s.pixels = static_cast<uint8_t *>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!s.pixels || !music_icon(s.cover_side, s.cover_side * 22 / 100, s.background, s.pixels)) {
    free_pixels(s);
    set_hidden(s.cover, true);
    return;
  }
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
}

void update_cover(Instance &instance, State &s, bool force) {
  if (s.icon_face) {
    update_icon(s);
    return;
  }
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
  if (!s.wide || !s.fill || s.icon_face) return;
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
    const bool playing = !nothing && snapshot.state == np::PlaybackState::PLAYING;
    if (nothing) {
      set_text(s->status, "MUSIC");
      // The icon names itself, like an app: "Music".
      set_text(s->title, s->icon_face ? "Music" : "Nothing playing");
      set_text(s->artist, s->icon_face && s->wide ? "Nothing playing" : "");
    } else {
      std::string title = espdesktop::media::normalize_media_display_text(snapshot.title, TEXT_LIMIT);
      if (title.empty())
        title = snapshot.application_name.empty()
            ? std::string("Music") : espdesktop::media::normalize_media_display_text(snapshot.application_name,
                                                                                     TEXT_LIMIT);
      set_text(s->status, music_status_line(snapshot.application_name, playing));
      set_text(s->title, title);
      set_text(s->artist, espdesktop::media::normalize_media_display_text(snapshot.artist, TEXT_LIMIT));
    }
    for (lv_obj_t *bar : s->bars) set_hidden(bar, !playing);
    if (s->wide && !s->icon_face) set_hidden(s->track, nothing);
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
