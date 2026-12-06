// The Music (now-playing) sheets and the service behind them. Phase N15: any
// player the companion follows (Spotify, SoundCloud, YouTube Music, Apple
// Music...); the source's name shows between the two times, and controls the
// player does not offer (now_playing `controls`) are hidden or dimmed.
//
// Service (runs every loop pass, whether or not a sheet is open): takes the
// snapshots and the pushed cover JPEG from now_playing_state.h, has the
// artwork slot decode the cover, paints the frosted panel into it before it is
// shown (now_playing_art.h, in slices), and asks the sheet host to open the
// player on a new song while the panel setting allows it.
//
// Sheets: "now_playing" draws its text and buttons straight onto the baked
// cover: no blending and no blur while it is on screen. "now_playing_queue"
// (Up next) and "now_playing_lyrics" (phase P5: five lines of time-synced
// lyrics and a small player strip) have a flat background from the cover's
// average colour. All are built when they appear and deleted when they go,
// like every sheet.
//
// Rules that need no LVGL are in now_playing_policy.h and now_playing_art.h
// (host tested); this file applies them.

#include "now_playing_sheet.h"

#if defined(ESPDESKTOP_NOW_PLAYING_POPUP)

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>

#include <esp_heap_caps.h>

#include "now_playing_art.h"
#include "sheet.h"
#include "sheet_ui.h"

#include "esphome/components/artwork_image/artwork_image.h"
#include "esphome/components/espdesktop/button_grid.h"
#include "esphome/components/espdesktop/debug_remote.h"
#include "esphome/components/espdesktop/media_display_text.h"
#include "esphome/components/espdesktop/now_playing_lyrics.h"
#include "esphome/components/espdesktop/now_playing_policy.h"
#include "esphome/components/espdesktop/now_playing_popup.h"
#include "esphome/components/espdesktop/now_playing_state.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

namespace espdesktop::now_playing {
namespace {

namespace ui = espdesktop::sheets;

constexpr const char *const TAG = "now_playing";

constexpr const char *PLAYER_NAME = "now_playing";
constexpr const char *QUEUE_NAME = "now_playing_queue";
constexpr const char *LYRICS_NAME = "now_playing_lyrics";

// Glyphs of the transport font (font_icon_popup).
constexpr const char *ICON_PLAY = "\U000F040A";
constexpr const char *ICON_PAUSE = "\U000F03E4";
constexpr const char *ICON_SKIP_NEXT = "\U000F04AD";
constexpr const char *ICON_SKIP_PREVIOUS = "\U000F04AE";
// In the 44 px icon font of the cards.
constexpr const char *ICON_MUSIC = "\U000F075A";

constexpr uint32_t SPOTIFY_GREEN = 0x1ED760;  // a liked song, as in Spotify
constexpr size_t TEXT_LIMIT_BYTES = 256;
// The baker stops for this loop pass when its next piece would take it past
// this (one piece is about a millisecond).
constexpr uint32_t BAKE_BUDGET_US = 4000;
// A cover that is still not on screen after this long is not worth keeping the
// loop busy for.
constexpr uint32_t DECODE_HURRY_MS = 30000;

// The player (mock-up 03, 480 x 480). The panel itself is painted into the
// cover: art::PANEL_SHAPE.
constexpr int32_t TEXT_X = 38;
constexpr int32_t TEXT_WIDTH = 404;
constexpr int32_t TITLE_CENTRE_Y = 290;
constexpr int32_t SUBTITLE_CENTRE_Y = 315;
constexpr int32_t SEEK_X = 33;
constexpr int32_t SEEK_WIDTH = 414;
constexpr int32_t SEEK_Y = 338;
constexpr int32_t SEEK_HEIGHT = 6;
constexpr int32_t SEEK_KNOB_PAD = 6;     // an 18 px knob on the 6 px bar
constexpr int32_t SEEK_TOUCH_PAD = 19;   // a 44 px tall touch target
constexpr int32_t TIMES_CENTRE_Y = 361;
constexpr int32_t TIME_WIDTH = 120;
constexpr int32_t CONTROLS_CENTRE_Y = 404;
constexpr int32_t PLACEHOLDER_SIDE = 120;
constexpr int32_t PLACEHOLDER_CENTRE_Y = 158;

// The banner (owner's note 12): the frosted panel and everything on it slide
// down off the screen on a tap on the cover. Its rectangle is the panel's.
constexpr int32_t BANNER_X = art::PANEL_SHAPE.x0;
constexpr int32_t BANNER_Y = art::PANEL_SHAPE.y0;
constexpr int32_t BANNER_WIDTH = art::PANEL_SHAPE.x1 - art::PANEL_SHAPE.x0 + 1;
constexpr int32_t BANNER_HEIGHT = art::PANEL_SHAPE.y1 - art::PANEL_SHAPE.y0 + 1;
constexpr int32_t BANNER_DISTANCE = 480 - BANNER_Y;  // gone below the bottom edge
// The clean cover under the panel, kept while the panel is baked into the
// cover (189,696 bytes of PSRAM), copied in slices of this many rows.
constexpr size_t BANNER_BYTES = static_cast<size_t>(BANNER_WIDTH) * BANNER_HEIGHT * 2;
constexpr int32_t BANNER_COPY_ROWS = 26;

// Up next.
constexpr int32_t ROW_X = 12;
constexpr int32_t ROW_WIDTH = 456;
constexpr int32_t ROW_HEIGHT = 44;
constexpr int32_t ROW_PITCH = 48;
constexpr int32_t ROW_TOP = 66;
constexpr int32_t ROW_RADIUS = 14;
constexpr int32_t ROW_INDEX_WIDTH = 24;
constexpr int32_t ROW_TIME_WIDTH = 60;
constexpr int32_t HEADER_PICTURE_SIDE = 40;
constexpr int32_t HEADER_PICTURE_FACTOR = art::THUMB_SIDE / HEADER_PICTURE_SIDE;
constexpr int32_t HEADER_PICTURE_RADIUS = 9;
constexpr int32_t HEADER_GAP = 10;
constexpr int32_t HEADER_LEFT = 68;   // free part of the top row
constexpr int32_t HEADER_RIGHT = 412;

// Lyrics (mock-up 05). Two lines before the current one, the current one (up
// to two rows of the 34 px font, its slot always two rows tall so nothing
// moves when it wraps), two after; dim lines up to two rows of the 22 px
// font. A dim line that would not fit between the top row and the player
// strip is left out.
constexpr int32_t LYRICS_X = 26;
constexpr int32_t LYRICS_WIDTH = 428;
constexpr int32_t LYRICS_TOP = 62;        // nothing above (the top row ends at 56)
constexpr int32_t LYRICS_BOTTOM = 384;    // nothing below (the strip starts at 392)
constexpr int32_t LYRICS_CURRENT_CENTRE_Y = 200;
constexpr int32_t LYRICS_GAP = 16;
constexpr int32_t LYRICS_PAGE_GAP = 10;   // unsynced lyrics: five lines stacked
constexpr int32_t LYRICS_NOTE_Y = 360;
constexpr uint32_t LYRICS_DIM_Q8 = 87;    // dim lines: white at 34 % over the background
constexpr uint32_t LYRICS_TICK_MIN_MS = 250;  // the current line is looked at 4 times a second at most
constexpr size_t LYRICS_SLOTS = 5;
constexpr size_t LYRICS_CURRENT_SLOT = 2;
// The small player strip: dark glass x 12..467, y 392..467.
constexpr int32_t STRIP_X = 12;
constexpr int32_t STRIP_Y = 392;
constexpr int32_t STRIP_WIDTH = 456;
constexpr int32_t STRIP_HEIGHT = 76;
constexpr int32_t STRIP_RADIUS = 26;
constexpr int32_t STRIP_CENTRE_Y = STRIP_Y + STRIP_HEIGHT / 2;
constexpr int32_t STRIP_PLAY_SIZE = 46;
constexpr int32_t STRIP_PLAY_CENTRE_X = STRIP_X + 16 + STRIP_PLAY_SIZE / 2;
constexpr int32_t STRIP_NEXT_CENTRE_X = STRIP_X + STRIP_WIDTH - 16 - ui::ROUND_BUTTON_SIZE / 2;
constexpr int32_t STRIP_SEEK_X = STRIP_PLAY_CENTRE_X + STRIP_PLAY_SIZE / 2 + 14;
constexpr int32_t STRIP_SEEK_WIDTH = STRIP_NEXT_CENTRE_X - ui::ROUND_BUTTON_SIZE / 2 - 14 - STRIP_SEEK_X;
constexpr int32_t STRIP_SEEK_Y = 416;
constexpr int32_t STRIP_TIMES_CENTRE_Y = 438;
constexpr int32_t STRIP_TIME_WIDTH = 80;

// A seek bar with its two times (the player's and the lyrics strip's).
struct ProgressUi {
  lv_obj_t *seek{nullptr};
  lv_obj_t *elapsed{nullptr};
  lv_obj_t *total{nullptr};
};

// [small cover] title / artist, centred between the two top-row buttons
// (Up next and the lyrics view).
struct SongHeader {
  lv_obj_t *picture{nullptr};
  lv_obj_t *title{nullptr};
  lv_obj_t *subtitle{nullptr};
};

struct PlayerUi {
  lv_obj_t *root{nullptr};
  lv_obj_t *cover{nullptr};
  lv_obj_t *placeholder{nullptr};
  lv_obj_t *glass{nullptr};
  lv_obj_t *cover_tap{nullptr};    // takes the taps on the cover (note 12)
  lv_obj_t *clean_patch{nullptr};  // the clean cover where the panel is, while the panel is away
  lv_obj_t *banner{nullptr};       // container of the panel and everything on it; slides
  lv_obj_t *panel_view{nullptr};   // the panel as baked into the cover, moving with the banner
  lv_obj_t *title{nullptr};
  lv_obj_t *subtitle{nullptr};
  lv_obj_t *queue_button{nullptr};  // "Up next", hidden together with the banner
  lv_obj_t *hidden_title{nullptr};  // the song's title, bottom left, only while the banner is hidden
  ProgressUi progress{};
  lv_obj_t *lyrics{nullptr};
  lv_obj_t *previous{nullptr};
  lv_obj_t *play{nullptr};
  lv_obj_t *next{nullptr};
  lv_obj_t *like{nullptr};
  lv_obj_t *source{nullptr};  // the player's name ("SoundCloud"), between the two times (phase N15)
  int8_t heart{-1};  // what the heart shows: 0 plain, 1 liked (green), 2 unknown; -1 not drawn yet
};

struct QueueUi {
  lv_obj_t *root{nullptr};
  SongHeader header{};
  lv_obj_t *rows[MAX_UP_NEXT_ROWS]{};
  lv_obj_t *row_index[MAX_UP_NEXT_ROWS]{};
  lv_obj_t *row_text[MAX_UP_NEXT_ROWS]{};
  lv_obj_t *row_time[MAX_UP_NEXT_ROWS]{};
  lv_obj_t *footer{nullptr};
  lv_obj_t *empty{nullptr};
};

// What the lyrics view shows instead of lines.
enum class LyricsMode : uint8_t { NOTHING_DRAWN, MESSAGE, SYNCED, UNSYNCED };

struct LyricsBackdrop;

struct LyricsUi {
  lv_obj_t *root{nullptr};
  // The cover blurred and darkened behind everything (owner's request,
  // 2026-12-05); its pixels belong to the picture and go with it.
  lv_obj_t *backdrop{nullptr};
  LyricsBackdrop *backdrop_data{nullptr};
  SongHeader header{};
  lv_obj_t *lines[LYRICS_SLOTS]{};
  lv_obj_t *message{nullptr};
  lv_obj_t *note{nullptr};      // "Not time-synced"
  lv_obj_t *pager{nullptr};     // unsynced: taps on the upper / lower half
  lv_obj_t *strip{nullptr};
  ProgressUi progress{};
  lv_obj_t *play{nullptr};
  lv_obj_t *next{nullptr};
  // What is on screen, so a tick redraws only when it changes.
  LyricsMode mode{LyricsMode::NOTHING_DRAWN};
  uint32_t revision{0};
  int32_t index{INT32_MIN};     // synced: the current line; unsynced: the first line shown
  const char *message_text{nullptr};
  uint32_t colours{0};          // the background the dim colour was mixed for
};

// The cover: what the artwork slot holds, what is on its way, and the small
// things made from it.
struct Cover {
  bool decoding{false};
  std::string decoding_sha;
  uint32_t decoding_generation{0};
  uint32_t decoding_started_ms{0};
  // While a cover is being decoded and baked the main loop runs without its
  // idle pauses: the decoder gets a fixed slice of every pass, so this halves
  // the time until the cover is on screen. Touch and drawing run as always.
  esphome::HighFrequencyLoopRequester hurry;
  bool displayed_valid{false};  // the slot's picture is a finished, baked cover
  std::string displayed_sha;
  uint32_t displayed_generation{0};
  uint32_t requested_generation{0};
  // The bake in progress.
  art::CoverBaker baker;
  uint8_t *small{nullptr};
  uint16_t *lines{nullptr};
  bool bake_ok{false};
  uint32_t bake_started_ms{0};
  uint32_t bake_passes{0};
  uint32_t bake_longest_us{0};
  uint32_t bake_longest_step_us{0};
  // The two thumbnail buffers take turns (see CoverSummary): `current` is the
  // one that belongs to the picture on screen, -1 for none.
  uint8_t *thumbs[2]{nullptr, nullptr};
  // The clean pixels under the panel (note 12), copied before the bake.
  uint8_t *clean{nullptr};
  bool clean_valid{false};   // they belong to the picture on screen
  int32_t clean_rows{-1};    // rows copied for the cover being baked; -1 none wanted
  int8_t current{-1};
  int8_t building{-1};
  art::Rgb average{};
  // The last bake, for the debug state.
  uint32_t last_decode_ms{0};  // from the JPEG's arrival to the picture on screen
  uint32_t last_bake_ms{0};
  uint32_t last_bake_passes{0};
  uint32_t last_bake_longest_us{0};
  uint32_t bakes{0};
  uint32_t made_room{0};  // times the picture on screen had to go before the next could be decoded
  bool warned{false};
};

struct State {
  bool bound{false};
  PopupBindings bindings{};
  ui::SheetId player{ui::NO_SHEET};
  ui::SheetId queue{ui::NO_SHEET};
  ui::SheetId lyrics{ui::NO_SHEET};
  PopupPolicy policy{};  // only its new-song test is used: the sheet host owns showing and hiding
  Snapshot snapshot{};
  uint32_t song_started_ms{0};
  PlayerUi player_ui{};
  QueueUi queue_ui{};
  LyricsUi lyrics_ui{};
  Cover cover{};
  CoverSummary summary{};
  OptimisticFlag like_override{};
  OptimisticFlag play_override{};
  OptimisticSeek seek_override{};
  // The banner (note 12).
  BannerSlide banner{};
  int32_t banner_offset{0};
  lv_image_dsc_t clean_dsc{};
  lv_image_dsc_t panel_dsc{};
  lv_point_t banner_press{};
  esphome::HighFrequencyLoopRequester banner_hurry;
  uint32_t banner_toggles{0};
  bool banner_user_hidden{false};  // the user hid it (cover tap): it stays hidden across song changes
  bool banner_frozen{false};       // hidden while the next song's cover is being made: change nothing on screen
  bool seeking{false};       // a finger is on the seek bar
  bool cover_shown{false};   // the player shows the cover (not the placeholder)
  bool render_pending{false};
  bool alert_requested{false};
  bool auto_opened{false};   // the player was opened by a new song, not by the user
  bool was_playing{false};
  uint32_t queue_generation{0};
  size_t queue_count{0};
  uint32_t queue_cover_revision{0};
  // Lyrics view.
  uint32_t lyrics_cover_revision{0};
  uint32_t lyrics_requests{0};
  bool lyrics_paged{false};     // unsynced: the user moved the page; stop following the song
  size_t lyrics_page{0};
  uint32_t lyrics_page_generation{0};
};

State &state() {
  static State instance;
  return instance;
}

// Styles of the seek bar, shared by every build of the sheet.
struct SeekStyles {
  bool ready{false};
  lv_style_t track;
  lv_style_t fill;
  lv_style_t knob;
};

SeekStyles &seek_styles() {
  static SeekStyles s;
  if (s.ready) return s;
  s.ready = true;
  // .seek: 6 px, white 28 %; the played part solid white; an 18 px knob.
  lv_style_init(&s.track);
  lv_style_set_bg_color(&s.track, lv_color_hex(0xFFFFFF));
  lv_style_set_bg_opa(&s.track, 71);
  lv_style_set_radius(&s.track, SEEK_HEIGHT / 2);
  lv_style_init(&s.fill);
  lv_style_set_bg_color(&s.fill, lv_color_hex(0xFFFFFF));
  lv_style_set_bg_opa(&s.fill, LV_OPA_COVER);
  lv_style_set_radius(&s.fill, SEEK_HEIGHT / 2);
  lv_style_init(&s.knob);
  lv_style_set_bg_color(&s.knob, lv_color_hex(0xFFFFFF));
  lv_style_set_bg_opa(&s.knob, LV_OPA_COVER);
  lv_style_set_radius(&s.knob, LV_RADIUS_CIRCLE);
  lv_style_set_pad_all(&s.knob, SEEK_KNOB_PAD);
  return s;
}

std::string display_text(const std::string &text) {
  return espdesktop::media::normalize_media_display_text(text, TEXT_LIMIT_BYTES);
}

// Song texts can hold the two letters the fonts lack; the stock helper
// replaces them.
void set_song_text(lv_obj_t *label, const std::string &text) {
  if (!label) return;
  const char *current = lv_label_get_text(label);
  if (current && text == current) return;
  lv_label_set_display_text(label, text.c_str());
}

lv_obj_t *song_label(lv_obj_t *parent, const lv_font_t *font, int32_t width, lv_text_align_t align,
                     ui::TextTone tone = ui::TextTone::INHERIT) {
  lv_obj_t *label = ui::label(parent, font, "", tone);
  if (!label) return nullptr;
  ui::single_line(label, width, align);
  // Hebrew titles run right to left.
  lv_obj_set_style_base_dir(label, LV_BASE_DIR_AUTO, LV_PART_MAIN);
  return label;
}

bool player_shown(const State &s) { return s.player_ui.root != nullptr && ui::is_shown(s.player); }
bool queue_shown(const State &s) { return s.queue_ui.root != nullptr && ui::is_shown(s.queue); }
bool lyrics_shown(const State &s) { return s.lyrics_ui.root != nullptr && ui::is_shown(s.lyrics); }

// ---------------------------------------------------------------------------
// Actions to the computer
// ---------------------------------------------------------------------------

bool send_action(const std::string &action_id) {
  auto &sender = companion_action_sender();
  if (!sender || !companion_connected()) {
    ESP_LOGW(TAG, "Companion unavailable; %s not sent", action_id.c_str());
    return false;
  }
  const std::string request = "sp-" + std::to_string(companion_next_request_number());
  const bool sent = sender(action_id, request, "new_window", "");
  if (sent) ESP_LOGD(TAG, "Sent %s (%s)", action_id.c_str(), request.c_str());
  else ESP_LOGW(TAG, "Could not send %s", action_id.c_str());
  return sent;
}

bool shown_liked(State &s, uint32_t now) {
  return s.like_override.resolve(s.snapshot.liked == 1, s.snapshot.generation, now);
}

bool shown_playing(State &s, uint32_t now) {
  return s.play_override.resolve(s.snapshot.state == PlaybackState::PLAYING, s.snapshot.generation, now);
}

// The Companion omits "liked" when it cannot tell (ads, local files, the
// playerctl fallback); the heart is then drawn muted and ignores taps.
bool like_known(const State &s) {
  return playback_available(s.snapshot) && (s.snapshot.liked >= 0 || s.like_override.active);
}

uint32_t shown_position(State &s, uint32_t now) {
  return s.seek_override.resolve(interpolated_position_ms(s.snapshot, now), s.snapshot.generation,
                                 s.snapshot.duration_ms, now);
}

bool can_seek(const State &s) {
  return playback_available(s.snapshot) && s.snapshot.generation != 0 && s.snapshot.duration_ms > 0 &&
      offers(s.snapshot, CONTROL_SEEK);
}

// Phase N15: a control the player does not offer (now_playing `controls`)
// is left out (heart, Up next, lyrics) or dimmed (the transport buttons).
bool offers_queue(const State &s) { return offers(s.snapshot, CONTROL_QUEUE); }

// ---------------------------------------------------------------------------
// The cover
// ---------------------------------------------------------------------------

bool picture_ready(const State &s) {
  return s.cover.displayed_valid && s.bindings.artwork && s.bindings.artwork->has_image();
}

bool picture_matches(const State &s) {
  if (!picture_ready(s) || !s.snapshot.has_artwork) return false;
  return s.cover.displayed_generation == s.snapshot.generation ||
      (!s.snapshot.artwork_sha256.empty() && s.snapshot.artwork_sha256 == s.cover.displayed_sha);
}

bool cover_wanted(const State &s, uint32_t now) {
  CoverInputs inputs;
  inputs.has_artwork = playback_available(s.snapshot) && s.snapshot.has_artwork;
  inputs.picture = picture_ready(s);
  inputs.picture_matches = picture_matches(s);
  inputs.incoming = s.cover.decoding || store().artwork_pending();
  inputs.since_song_ms = now - s.song_started_ms;
  return show_cover(inputs);
}

// Shows the cover or the placeholder on the player. `picture_changed`: the
// artwork slot has a new picture, so the image widget must look again.
void apply_cover(State &s, uint32_t now, bool picture_changed) {
  if (!player_shown(s)) return;
  PlayerUi &w = s.player_ui;
  const bool show = w.cover != nullptr && cover_wanted(s, now);
  if (show && (picture_changed || !s.cover_shown)) {
    lv_image_set_src(w.cover, s.bindings.artwork->get_lv_image_dsc());
    lv_obj_invalidate(w.cover);
  }
  ui::set_hidden(w.cover, !show);
  ui::set_hidden(w.placeholder, show);
  ui::set_hidden(w.glass, show);
  // Under the cover the gradient would be drawn for nothing.
  ui::set_gradient_hidden(w.root, show);
  s.cover_shown = show;
}

// The largest piece of PSRAM that is free in one block.
size_t largest_free_block() { return heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM); }

void release_workspace(Cover &cover) {
  if (cover.small) {
    esphome::RAMAllocator<uint8_t>(esphome::RAMAllocator<uint8_t>::ALLOC_EXTERNAL).deallocate(cover.small,
                                                                                                art::SMALL_BYTES);
    cover.small = nullptr;
  }
  if (cover.lines) {
    esphome::RAMAllocator<uint16_t>(esphome::RAMAllocator<uint16_t>::ALLOC_EXTERNAL).deallocate(cover.lines,
                                                                                                  art::LINE_WORDS);
    cover.lines = nullptr;
  }
}

bool ensure_workspace(Cover &cover) {
  if (!cover.small)
    cover.small = esphome::RAMAllocator<uint8_t>(esphome::RAMAllocator<uint8_t>::ALLOC_EXTERNAL).allocate(
        art::SMALL_BYTES);
  if (!cover.lines)
    cover.lines = esphome::RAMAllocator<uint16_t>(esphome::RAMAllocator<uint16_t>::ALLOC_EXTERNAL).allocate(
        art::LINE_WORDS);
  if (cover.small && cover.lines) return true;
  release_workspace(cover);
  return false;
}

// The small long-lived buffers (two thumbnails, the baker's workspace) are
// taken when a song is first known, before any cover: taken later, in the
// middle of a song change, they would land between the two full-screen
// pictures and cut the free memory into pieces too small for the next cover.
void prepare_buffers(Cover &cover) {
  for (uint8_t *&thumb : cover.thumbs)
    if (!thumb)
      thumb = esphome::RAMAllocator<uint8_t>(esphome::RAMAllocator<uint8_t>::ALLOC_EXTERNAL).allocate(art::THUMB_BYTES);
  ensure_workspace(cover);
  // Note 12: without it the banner simply stays where it is.
  if (!cover.clean)
    cover.clean = esphome::RAMAllocator<uint8_t>(esphome::RAMAllocator<uint8_t>::ALLOC_EXTERNAL).allocate(BANNER_BYTES);
}

void release_clean(Cover &cover) {
  if (cover.clean)
    esphome::RAMAllocator<uint8_t>(esphome::RAMAllocator<uint8_t>::ALLOC_EXTERNAL).deallocate(cover.clean, BANNER_BYTES);
  cover.clean = nullptr;
  cover.clean_valid = false;
  cover.clean_rows = -1;
}

void reset_banner(State &s);
bool banner_available(const State &s);
bool banner_sources(State &s);
void apply_banner(State &s, uint32_t now);
void render_text(State &s);

// Runs between "decoded" and "shown" (ArtworkImage::set_post_process): paints
// the frosted panel into the decoded cover, a few milliseconds per loop pass.
// A cover that cannot be baked is not shown: the sheet keeps its placeholder.
bool bake_cover(uint8_t *pixels, int width, int height, bool first) {
  State &s = state();
  Cover &cover = s.cover;
  auto *image = s.bindings.artwork;
  if (first) {
    cover.baker.reset();
    cover.bake_ok = false;
    cover.building = -1;
    // The clean copy is about to be overwritten: the banner comes back first,
    // unless the user had hidden it (note 14). Then nothing in its rectangle
    // is redrawn until the new cover is on screen (cover_changed), so the
    // half-written copy is never drawn.
    if (s.banner_user_hidden && s.banner.away() && player_shown(s)) s.banner_frozen = true;
    else reset_banner(s);
    cover.clean_valid = false;
    cover.clean_rows = -1;
    const bool usable = image != nullptr && pixels != nullptr && width == art::COVER_SIDE &&
        height == art::COVER_SIDE && image->image_type() == esphome::image::IMAGE_TYPE_RGB565;
    if (!usable || !ensure_workspace(cover)) {
      if (!cover.warned) {
        cover.warned = true;
        ESP_LOGW(TAG, "Cover %dx%d cannot get its glass panel (%s); showing the placeholder instead", width, height,
                 usable ? "out of memory" : "unexpected picture format");
      }
      return true;
    }
    // The thumbnail buffer that is not on screen. They are kept once made.
    const int8_t slot = cover.current == 0 ? 1 : 0;
    if (!cover.thumbs[slot])
      cover.thumbs[slot] = esphome::RAMAllocator<uint8_t>(esphome::RAMAllocator<uint8_t>::ALLOC_EXTERNAL).allocate(
          art::THUMB_BYTES);
    cover.building = cover.thumbs[slot] ? slot : -1;
    art::Workspace workspace;
    workspace.small = cover.small;
    workspace.lines = cover.lines;
    if (!cover.baker.begin(pixels, image->is_big_endian(), cover.thumbs[slot], workspace, art::PANEL_SHAPE,
                           art::PANEL_LOOK))
      return true;
    cover.bake_started_ms = esphome::millis();
    cover.bake_passes = 0;
    cover.bake_longest_us = 0;
    cover.bake_longest_step_us = 0;
    if (cover.clean) cover.clean_rows = 0;
  }
  if (!cover.baker.busy()) return true;
  // Note 12: first keep the clean pixels under the panel, a few rows a pass.
  if (cover.clean && cover.clean_rows >= 0 && cover.clean_rows < BANNER_HEIGHT) {
    const int32_t rows = std::min(BANNER_COPY_ROWS, BANNER_HEIGHT - cover.clean_rows);
    for (int32_t r = 0; r < rows; ++r) {
      const int32_t y = BANNER_Y + cover.clean_rows + r;
      std::memcpy(cover.clean + static_cast<size_t>(cover.clean_rows + r) * BANNER_WIDTH * 2,
                  pixels + (static_cast<size_t>(y) * art::COVER_SIDE + BANNER_X) * 2,
                  static_cast<size_t>(BANNER_WIDTH) * 2);
    }
    cover.clean_rows += rows;
    ++cover.bake_passes;
    return false;
  }
  const uint32_t started = esphome::micros();
  bool done = false;
  uint32_t spent = 0;
  do {
    done = cover.baker.step();
    const uint32_t now = esphome::micros() - started;
    if (now - spent > cover.bake_longest_step_us) cover.bake_longest_step_us = now - spent;
    spent = now;
    // Go on only while another piece as long as the longest so far still fits.
  } while (!done && spent + cover.bake_longest_step_us <= BAKE_BUDGET_US);
  ++cover.bake_passes;
  if (spent > cover.bake_longest_us) cover.bake_longest_us = spent;
  if (!done) return false;
  cover.bake_ok = true;
  cover.last_bake_ms = esphome::millis() - cover.bake_started_ms;
  cover.last_bake_passes = cover.bake_passes;
  cover.last_bake_longest_us = cover.bake_longest_us;
  ++cover.bakes;
  // The workspace stays for the next cover (prepare_buffers).
  ESP_LOGD(TAG, "Cover baked in %u ms over %u loop passes (longest pass %u us, longest piece %u us)",
           static_cast<unsigned>(cover.last_bake_ms), static_cast<unsigned>(cover.last_bake_passes),
           static_cast<unsigned>(cover.last_bake_longest_us), static_cast<unsigned>(cover.bake_longest_step_us));
  return true;
}

void style_queue(State &s);
void style_lyrics(State &s);

// Works out what cover_summary() reports; its revision moves when that
// changes (a new cover, or a song the cover in the slot does not belong to).
void refresh_summary(State &s) {
  CoverSummary next;
  next.available = picture_matches(s);
  if (next.available) {
    next.thumbnail = s.cover.current >= 0 ? s.cover.thumbs[s.cover.current] : nullptr;
    next.big_endian = s.bindings.artwork->is_big_endian();
    next.average_rgb = art::to_hex(s.cover.average);
  }
  const CoverSummary &old = s.summary;
  if (next.available == old.available && next.thumbnail == old.thumbnail && next.big_endian == old.big_endian &&
      next.average_rgb == old.average_rgb)
    return;
  next.revision = old.revision + 1;
  if (next.revision == 0) next.revision = 1;
  s.summary = next;
}

// The artwork slot's picture changed (or went away): tell whoever shows it.
void cover_changed(State &s) {
  // The sub-pictures of the banner point into the old picture: back to shown,
  // or (note 14) pointed at the new one when the user keeps it hidden.
  const bool keep_hidden = s.banner_user_hidden && s.banner.away() && player_shown(s);
  s.banner_frozen = false;
  if (!keep_hidden || !banner_available(s) || !banner_sources(s)) reset_banner(s);
  refresh_summary(s);
  apply_cover(s, esphome::millis(), true);
  if (keep_hidden && s.banner.away()) {
    apply_banner(s, esphome::millis());
    render_text(s);  // the title on the bare cover, held back while frozen
  }
  if (queue_shown(s) && s.queue_cover_revision != s.summary.revision) style_queue(s);
  if (lyrics_shown(s) && s.lyrics_cover_revision != s.summary.revision) {
    style_lyrics(s);
    ui::tick_soon();
  }
}

void on_decode_finished(bool) {
  State &s = state();
  Cover &cover = s.cover;
  cover.hurry.stop();
  if (!cover.decoding) return;
  cover.decoding = false;
  cover.last_decode_ms = esphome::millis() - cover.decoding_started_ms;
  // The slot now holds the new picture whatever happened in the baker.
  cover.displayed_valid = cover.bake_ok;
  cover.displayed_sha = cover.decoding_sha;
  cover.displayed_generation = cover.decoding_generation;
  cover.clean_valid = cover.bake_ok && cover.clean != nullptr && cover.clean_rows == BANNER_HEIGHT;
  if (cover.bake_ok) {
    cover.current = cover.building;
    cover.average = cover.baker.average();
  } else {
    cover.current = -1;
  }
  cover.building = -1;
  cover_changed(s);
}

void on_decode_failed() {
  State &s = state();
  if (s.cover.decoding) ESP_LOGW(TAG, "Cover could not be decoded");
  s.cover.hurry.stop();
  s.cover.decoding = false;
  s.cover.building = -1;
  s.cover.baker.reset();
  // The slot still holds the previous picture.
  apply_cover(s, esphome::millis(), false);
}

// `now` is the caller's clock for this loop pass: the hurry watchdog in
// popup_loop() compares against the same clock (a later millis() here would
// look like a time in the future to it).
void consume_artwork(State &s, uint32_t now) {
  PendingArtwork artwork = store().take_artwork();
  if (!artwork) return;
  auto *image = s.bindings.artwork;
  Cover &cover = s.cover;
  if (!image || artwork.generation != s.snapshot.generation) {
    artwork.release();
    return;
  }
  // Same picture (for example the next song from the same album).
  if (picture_ready(s) && artwork.sha256 == cover.displayed_sha) {
    cover.displayed_generation = artwork.generation;
    artwork.release();
    refresh_summary(s);
    apply_cover(s, esphome::millis(), false);
    return;
  }
  if (cover.decoding && artwork.sha256 == cover.decoding_sha) {
    cover.decoding_generation = artwork.generation;
    artwork.release();
    return;
  }
  // While the next cover is decoded two full-screen pictures exist. When there
  // is no room for the second, the one on screen goes first: the sheet shows
  // its placeholder in between, and the cover still arrives.
  if (image->has_image() && largest_free_block() < art::COVER_BYTES) {
    ESP_LOGW(TAG, "No %u-byte block free for the next cover (largest %u): the current one goes first",
             static_cast<unsigned>(art::COVER_BYTES), static_cast<unsigned>(largest_free_block()));
    cover.displayed_valid = false;
    cover.current = -1;
    cover_changed(s);
    image->release();
    ++cover.made_room;
  }
  // Set before loading: a small image can finish inside load_owned_buffer().
  cover.decoding = true;
  cover.decoding_sha = artwork.sha256;
  cover.decoding_generation = artwork.generation;
  cover.decoding_started_ms = now;
  cover.hurry.start();
  if (!image->load_owned_buffer(artwork.data, artwork.size)) {
    cover.decoding = false;
    cover.hurry.stop();
    artwork.release();
    ESP_LOGW(TAG, "Cover for generation %u was rejected", static_cast<unsigned>(artwork.generation));
  }
}

void maybe_request_artwork(State &s, uint32_t now) {
  const Snapshot &snapshot = s.snapshot;
  if (!playback_available(snapshot) || !snapshot.has_artwork || picture_matches(s) || s.cover.decoding ||
      store().artwork_pending() || s.cover.requested_generation == snapshot.generation ||
      !elapsed_at_least(now, snapshot.received_at_ms, ARTWORK_REQUEST_DELAY_MS))
    return;
  s.cover.requested_generation = snapshot.generation;
  if (store().request_artwork(snapshot.generation))
    ESP_LOGD(TAG, "Requested missing cover for generation %u", static_cast<unsigned>(snapshot.generation));
}

// Nothing plays any more: give the big picture back.
void drop_cover(State &s) {
  Cover &cover = s.cover;
  if (!cover.displayed_valid && !cover.decoding && !(s.bindings.artwork && s.bindings.artwork->has_image())) return;
  cover.displayed_valid = false;
  cover.decoding = false;
  cover.hurry.stop();
  cover.current = -1;
  cover.building = -1;
  cover.baker.reset();
  release_workspace(cover);
  reset_banner(s);
  release_clean(cover);
  // First take it off the screen, then free it.
  cover_changed(s);
  if (s.bindings.artwork) s.bindings.artwork->release();
}

// ---------------------------------------------------------------------------
// The player: rendering
// ---------------------------------------------------------------------------

// Spotify is closed, the computer is away, or Spotify is open with nothing
// loaded: there is no song to name.
bool nothing_playing(const Snapshot &snapshot) {
  return !playback_available(snapshot) || (snapshot.state == PlaybackState::STOPPED && snapshot.title.empty());
}

void render_text(State &s) {
  PlayerUi &w = s.player_ui;
  const Snapshot &snapshot = s.snapshot;
  if (nothing_playing(snapshot)) {
    set_song_text(w.title, "Nothing playing");
    set_song_text(w.subtitle, "Play some music on the computer");
    if (!s.banner_frozen) set_song_text(w.hidden_title, "");
    set_song_text(w.source, "");
    return;
  }
  std::string title = display_text(snapshot.title);
  if (title.empty()) title = display_text(snapshot.application_name.empty() ? "Music" : snapshot.application_name);
  // Where the song plays (phase N15): "Spotify", "SoundCloud", "Firefox".
  set_song_text(w.source, display_text(snapshot.application_name));
  set_song_text(w.title, title);
  if (!s.banner_frozen) set_song_text(w.hidden_title, title);
  set_song_text(w.subtitle, join_artist_album(display_text(snapshot.artist), display_text(snapshot.album)));
}

void render_controls(State &s, uint32_t now) {
  PlayerUi &w = s.player_ui;
  ui::set_text(ui::button_label(w.play), shown_playing(s, now) ? ICON_PAUSE : ICON_PLAY);
  const Snapshot &snapshot = s.snapshot;
  // Phase N15: only what the player offers.
  ui::set_enabled(w.play, offers(snapshot, CONTROL_PLAY_PAUSE));
  ui::set_enabled(w.previous, offers(snapshot, CONTROL_PREVIOUS));
  ui::set_enabled(w.next, offers(snapshot, CONTROL_NEXT));
  ui::set_hidden(w.lyrics, !offers(snapshot, CONTROL_LYRICS));
  ui::set_hidden(w.like, !offers(snapshot, CONTROL_LIKE));
  if (w.queue_button) ui::set_hidden(w.queue_button, s.banner.away() || !offers_queue(s));
  // Lyrics need a song to belong to.
  ui::set_enabled(w.lyrics, !nothing_playing(s.snapshot) && s.lyrics != ui::NO_SHEET);
  const bool known = like_known(s);
  const bool liked = known && shown_liked(s, now);
  const int8_t heart_state = liked ? 1 : known ? 0 : 2;
  if (w.heart == heart_state) return;
  w.heart = heart_state;
  lv_obj_t *heart = ui::button_label(w.like);
  ui::set_text(heart, liked ? ui::ICON_HEART : ui::ICON_HEART_OUTLINE);
  // Unknown: dimmed, and it takes no taps.
  ui::set_enabled(w.like, known);
  if (heart) {
    // Green only for a liked song; otherwise the button's own colour.
    if (liked) lv_obj_set_style_text_color(heart, lv_color_hex(SPOTIFY_GREEN), LV_PART_MAIN);
    else lv_obj_remove_local_style_prop(heart, LV_STYLE_TEXT_COLOR, LV_PART_MAIN);
  }
}

void render_seek_time(State &s, ProgressUi &w) {
  if (!w.seek) return;
  ui::set_text(w.elapsed, format_track_time(seek_position_ms(lv_slider_get_value(w.seek), s.snapshot.duration_ms))
                              .c_str());
}

void render_progress(State &s, ProgressUi &w, uint32_t now) {
  const uint32_t duration = playback_available(s.snapshot) ? s.snapshot.duration_ms : 0;
  ui::set_text(w.total, duration > 0 ? format_track_time(duration).c_str() : "-:--");
  if (w.seek) lv_obj_set_clickable(w.seek, can_seek(s));
  // While a finger is on the bar the knob and the time belong to the finger.
  if (s.seeking) return;
  const uint32_t position = playback_available(s.snapshot) ? shown_position(s, now) : 0;
  if (w.seek) {
    const int32_t value = progress_permille(position, duration);
    if (lv_slider_get_value(w.seek) != value) lv_slider_set_value(w.seek, value, LV_ANIM_OFF);
  }
  ui::set_text(w.elapsed, format_track_time(position).c_str());
}

void render_player(State &s, uint32_t now) {
  render_text(s);
  render_controls(s, now);
  render_progress(s, s.player_ui.progress, now);
  apply_cover(s, now, false);
}

// ---------------------------------------------------------------------------
// The player: the banner slides away (owner's note 12)
// ---------------------------------------------------------------------------
//
// At rest and shown, nothing extra is drawn: the cover has the panel baked in.
// While the panel slides or is away, two more pictures are on screen, both
// pointing at memory that already exists: the clean copy of the panel's
// rectangle (on top of the cover, where the panel was) and the panel's
// rectangle of the baked cover (inside the banner, moving with it). The
// banner moves BANNER_STEPS times; each step redraws only its rectangle.

// The title shown while the banner is hidden.
constexpr int32_t HIDDEN_TITLE_X = ui::TOP_ROW_X;
constexpr int32_t HIDDEN_TITLE_WIDTH = ui::SHEET_SIDE - 2 * ui::TOP_ROW_X;
constexpr int32_t HIDDEN_TITLE_BOTTOM = 16;
const lv_font_t *hidden_title_font() {
  const lv_font_t *bold = state().bindings.title_bold_font;
  return bold ? bold : ui::fonts().body;
}
int32_t hidden_title_y(const lv_font_t *font) { return ui::SHEET_SIDE - HIDDEN_TITLE_BOTTOM - ui::line_height(font); }

// White, or black where the clean cover under the title is very light.
void colour_hidden_title(State &s) {
  PlayerUi &w = s.player_ui;
  if (!w.hidden_title) return;
  bool black = false;
  const lv_font_t *font = hidden_title_font();
  const int32_t top = hidden_title_y(font) - BANNER_Y;
  const int32_t rows = ui::line_height(font);
  const int32_t columns = std::min<int32_t>(HIDDEN_TITLE_WIDTH,
      std::max<int32_t>(40, ui::text_width(font, lv_label_get_text(w.hidden_title))));
  const int32_t left = HIDDEN_TITLE_X - BANNER_X;
  if (s.cover.clean && s.cover.clean_valid && s.bindings.artwork && top >= 0 && top + rows <= BANNER_HEIGHT &&
      left >= 0 && left + columns <= BANNER_WIDTH) {
    const bool big_endian = s.bindings.artwork->is_big_endian();
    uint32_t sum = 0, count = 0;
    for (int32_t y = top; y < top + rows; y += 2) {
      const uint8_t *row = s.cover.clean + (static_cast<size_t>(y) * BANNER_WIDTH + left) * 2;
      for (int32_t x = 0; x < columns; x += 2) {
        const uint16_t pixel = big_endian ? static_cast<uint16_t>((row[x * 2] << 8) | row[x * 2 + 1])
                                          : static_cast<uint16_t>((row[x * 2 + 1] << 8) | row[x * 2]);
        const uint32_t r = ((pixel >> 11) & 0x1f) * 255 / 31, g = ((pixel >> 5) & 0x3f) * 255 / 63,
                       b = (pixel & 0x1f) * 255 / 31;
        sum += (r * 77 + g * 150 + b * 29) >> 8;
        ++count;
      }
    }
    black = count > 0 && hidden_title_black(sum / count);
  }
  lv_obj_set_style_text_color(w.hidden_title, black ? lv_color_black() : lv_color_white(), LV_PART_MAIN);
}

bool banner_available(const State &s) {
  const PlayerUi &w = s.player_ui;
  return s.cover_shown && s.cover.clean_valid && s.cover.clean != nullptr && !s.cover.decoding &&
      s.bindings.artwork != nullptr && s.bindings.artwork->has_image() && w.banner && w.clean_patch && w.panel_view;
}

// Points the two banner pictures at the clean copy and at the cover on screen.
bool banner_sources(State &s) {
  PlayerUi &w = s.player_ui;
  const lv_image_dsc_t *cover = s.bindings.artwork ? s.bindings.artwork->get_lv_image_dsc() : nullptr;
  if (!cover || !cover->data || cover->header.w != art::COVER_SIDE || cover->header.h != art::COVER_SIDE ||
      !s.cover.clean)
    return false;
  lv_image_dsc_t clean{};
  clean.header = cover->header;
  clean.header.w = BANNER_WIDTH;
  clean.header.h = BANNER_HEIGHT;
  clean.header.stride = BANNER_WIDTH * 2;
  clean.data = s.cover.clean;
  clean.data_size = BANNER_BYTES;
  lv_image_dsc_t panel{};
  panel.header = cover->header;
  panel.header.w = BANNER_WIDTH;
  panel.header.h = BANNER_HEIGHT;
  panel.data = cover->data + static_cast<size_t>(BANNER_Y) * cover->header.stride + BANNER_X * 2;
  panel.data_size = static_cast<uint32_t>(BANNER_HEIGHT - 1) * cover->header.stride + BANNER_WIDTH * 2;
  lv_image_cache_drop(&s.clean_dsc);
  lv_image_cache_drop(&s.panel_dsc);
  s.clean_dsc = clean;
  s.panel_dsc = panel;
  lv_image_set_src(w.clean_patch, &s.clean_dsc);
  lv_image_set_src(w.panel_view, &s.panel_dsc);
  return true;
}

// Moves the banner to where the slide is now; redraws only on a change.
void apply_banner(State &s, uint32_t now) {
  PlayerUi &w = s.player_ui;
  const int32_t offset = s.banner.offset(now, BANNER_DISTANCE);
  const bool away = s.banner.away();
  if (w.banner) {
    // Shown pictures first, then the move: one redraw of the rectangle.
    ui::set_hidden(w.clean_patch, !away);
    ui::set_hidden(w.panel_view, !away);
    if (offset != s.banner_offset) lv_obj_set_y(w.banner, BANNER_Y + offset);
    ui::set_hidden(w.banner, s.banner.phase() == BannerSlide::Phase::HIDDEN);
  }
  // With the banner gone, "Up next" goes too and the title appears.
  if (w.queue_button) ui::set_hidden(w.queue_button, away || !offers_queue(s));
  if (w.hidden_title) {
    if (away) colour_hidden_title(s);
    ui::set_hidden(w.hidden_title, !away);
  }
  s.banner_offset = offset;
  // The steps land on time only while the loop runs without its idle pauses.
  if (s.banner.at_rest()) s.banner_hurry.stop();
  else s.banner_hurry.start();
}

void reset_banner(State &s) {
  if (s.banner.phase() == BannerSlide::Phase::SHOWN && s.banner_offset == 0) return;
  s.banner.reset();
  s.banner_frozen = false;
  apply_banner(s, esphome::millis());
}

// Hides the banner without a tap (the next song's cover, note 14); false when it cannot.
bool hide_banner(State &s, uint32_t now) {
  if (s.banner.away() || !banner_available(s) || !banner_sources(s)) return false;
  s.banner.toggle(now);
  ++s.banner_toggles;
  apply_banner(s, now);
  return true;
}

void on_cover_pressed(lv_event_t *event) {
  lv_indev_t *indev = lv_event_get_indev(event);
  if (indev) lv_indev_get_point(indev, &state().banner_press);
}

// A tap on the cover (outside the panel while it is there) slides the panel
// away or back.
void on_cover_tap(lv_event_t *event) {
  State &s = state();
  const uint32_t now = esphome::millis();
  lv_indev_t *indev = lv_event_get_indev(event);
  if (!indev) return;
  lv_point_t point{};
  lv_indev_get_point(indev, &point);
  const bool panel_there = s.banner.phase() == BannerSlide::Phase::SHOWN;
  if (!banner_tap(s.banner_press.x, s.banner_press.y, point.x, point.y, panel_there, art::PANEL_SHAPE.x0,
                  art::PANEL_SHAPE.y0, art::PANEL_SHAPE.x1, art::PANEL_SHAPE.y1))
    return;
  if (!banner_available(s)) {
    reset_banner(s);
    return;
  }
  if (panel_there && !banner_sources(s)) return;
  s.banner.toggle(now);
  ++s.banner_toggles;
  apply_banner(s, now);
  // Note 14: what the user chose holds when the song changes.
  s.banner_user_hidden = s.banner.away();
}

// ---------------------------------------------------------------------------
// The player: taps
// ---------------------------------------------------------------------------

void on_close_tap(lv_event_t *) { ui::back(); }

void on_queue_tap(lv_event_t *) {
  if (offers_queue(state())) ui::open(state().queue);
}

void on_lyrics_tap(lv_event_t *) { ui::open(state().lyrics); }

void on_like(lv_event_t *) {
  State &s = state();
  const uint32_t now = esphome::millis();
  if (s.snapshot.generation == 0 || !like_known(s)) return;
  const bool like = !shown_liked(s, now);
  if (!send_action(like_action_id(s.snapshot.generation, like))) return;
  s.like_override.set(like, s.snapshot.generation, now);
  render_controls(s, now);
}

void on_previous(lv_event_t *) { send_action(ACTION_PREVIOUS); }

void on_next(lv_event_t *) { send_action(ACTION_NEXT); }

void on_play_pause(lv_event_t *) {
  State &s = state();
  const uint32_t now = esphome::millis();
  const bool was_playing = shown_playing(s, now);
  if (!send_action(ACTION_PLAY_PAUSE)) return;
  s.play_override.set(!was_playing, s.snapshot.generation, now);
  render_controls(s, now);
}

// The seek bar handles its own presses (it is a slider, not a button): the
// knob jumps to the finger at once, follows it, and the song follows on
// release.
void on_seek_event(lv_event_t *event) {
  State &s = state();
  // The seek bar's own ProgressUi (the player's or the lyrics strip's).
  auto *progress = static_cast<ProgressUi *>(lv_event_get_user_data(event));
  lv_obj_t *slider = lv_event_get_target_obj(event);
  if (!progress || !slider || slider != progress->seek) return;
  ProgressUi &w = *progress;
  const uint32_t now = esphome::millis();
  switch (lv_event_get_code(event)) {
    case LV_EVENT_PRESSED: {
      lv_indev_t *indev = lv_event_get_indev(event);
      if (!ui::accepts_press() || !can_seek(s)) {
        // Too early after the sheet appeared, or nothing to seek in: this
        // press does nothing (LVGL reports it as lost when it lifts).
        s.seeking = false;
        if (indev) lv_indev_wait_release(indev);
        break;
      }
      s.seeking = true;
      if (indev) {
        lv_point_t point{};
        lv_indev_get_point(indev, &point);
        lv_area_t area{};
        lv_obj_get_coords(slider, &area);
        lv_slider_set_value(slider, seek_value_at(point.x, area.x1, lv_area_get_width(&area)), LV_ANIM_OFF);
      }
      render_seek_time(s, w);
      break;
    }
    case LV_EVENT_VALUE_CHANGED:
      if (s.seeking) render_seek_time(s, w);
      break;
    case LV_EVENT_RELEASED: {
      if (!s.seeking) break;
      s.seeking = false;
      if (can_seek(s)) {
        const uint32_t target = seek_position_ms(lv_slider_get_value(slider), s.snapshot.duration_ms);
        if (send_action(seek_action_id(s.snapshot.generation, target)))
          s.seek_override.set(target, s.snapshot.generation, shown_playing(s, now), s.snapshot.playback_rate, now);
      }
      render_progress(s, w, now);
      // The lyrics view finds the new line on this tick.
      ui::tick_soon();
      break;
    }
    case LV_EVENT_PRESS_LOST:
      // LVGL moved the knob to where the press ended: put it back.
      s.seeking = false;
      render_progress(s, w, now);
      break;
    default:
      break;
  }
}

// ---------------------------------------------------------------------------
// The player: sheet
// ---------------------------------------------------------------------------

// A seek bar (thin, round knob, 44 px touch target) with the elapsed time
// under its left end and the length under its right end.
void build_progress(lv_obj_t *root, ProgressUi &w, int32_t x, int32_t y, int32_t width, int32_t times_centre_y,
                    int32_t time_width) {
  const ui::Fonts &fonts = ui::fonts();
  w.seek = lv_slider_create(root);
  if (w.seek) {
    SeekStyles &styles = seek_styles();
    lv_obj_remove_style_all(w.seek);
    lv_obj_add_style(w.seek, &styles.track, LV_PART_MAIN);
    lv_obj_add_style(w.seek, &styles.fill, LV_PART_INDICATOR);
    lv_obj_add_style(w.seek, &styles.knob, LV_PART_KNOB);
    lv_obj_set_pos(w.seek, x, y);
    lv_obj_set_size(w.seek, width, SEEK_HEIGHT);
    lv_slider_set_range(w.seek, 0, SEEK_RANGE);
    lv_slider_set_value(w.seek, 0, LV_ANIM_OFF);
    lv_obj_set_ext_click_area(w.seek, SEEK_TOUCH_PAD);
    lv_obj_set_scroll_on_focus(w.seek, false);
    for (const lv_event_code_t code :
         {LV_EVENT_PRESSED, LV_EVENT_VALUE_CHANGED, LV_EVENT_RELEASED, LV_EVENT_PRESS_LOST})
      lv_obj_add_event_cb(w.seek, on_seek_event, code, &w);
  }
  const int32_t times_top = times_centre_y - ui::line_height(fonts.small) / 2;
  w.elapsed = ui::label(root, fonts.small, "0:00", ui::TextTone::SECONDARY);
  ui::single_line(w.elapsed, time_width, LV_TEXT_ALIGN_LEFT);
  ui::place(w.elapsed, x, times_top);
  w.total = ui::label(root, fonts.small, "-:--", ui::TextTone::SECONDARY);
  ui::single_line(w.total, time_width, LV_TEXT_ALIGN_RIGHT);
  ui::place(w.total, x + width - time_width, times_top);
}

void build_player(lv_obj_t *root) {
  State &s = state();
  PlayerUi &w = s.player_ui;
  w = PlayerUi{};
  w.root = root;
  s.cover_shown = false;
  s.seeking = false;
  const ui::Fonts &fonts = ui::fonts();

  // The cover, under everything else: the artwork slot's own picture, shown
  // one to one. It covers the sheet, so nothing below it is drawn.
  w.cover = lv_image_create(root);
  if (w.cover) {
    lv_obj_remove_style_all(w.cover);
    lv_obj_set_clickable(w.cover, false);
    lv_obj_set_pos(w.cover, 0, 0);
    lv_obj_set_size(w.cover, ui::SHEET_SIDE, ui::SHEET_SIDE);
    lv_obj_set_hidden(w.cover, true);
  }

  // Without a cover: a large note where the picture would be, and the panel
  // as plain dark glass.
  w.placeholder = ui::glass_panel(root, (ui::SHEET_SIDE - PLACEHOLDER_SIDE) / 2,
                                  PLACEHOLDER_CENTRE_Y - PLACEHOLDER_SIDE / 2, PLACEHOLDER_SIDE, PLACEHOLDER_SIDE,
                                  true);
  if (w.placeholder) {
    lv_obj_set_style_radius(w.placeholder, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_t *note = ui::label(w.placeholder, fonts.icon, ICON_MUSIC, ui::TextTone::SECONDARY);
    if (note) lv_obj_center(note);
  }
  // Taps on the cover slide the banner away and back (note 12). Above the
  // cover, below everything else; taps on the panel's empty glass land here
  // too and are left alone while the panel is there.
  w.cover_tap = ui::box(root);
  if (w.cover_tap) {
    ui::place(w.cover_tap, 0, 0, ui::SHEET_SIDE, ui::SHEET_SIDE);
    ui::bind_tap(w.cover_tap, on_cover_tap);
    lv_obj_add_event_cb(w.cover_tap, on_cover_pressed, LV_EVENT_PRESSED, nullptr);
  }
  w.clean_patch = lv_image_create(root);
  if (w.clean_patch) {
    lv_obj_remove_style_all(w.clean_patch);
    lv_obj_set_clickable(w.clean_patch, false);
    ui::place(w.clean_patch, BANNER_X, BANNER_Y, BANNER_WIDTH, BANNER_HEIGHT);
    lv_obj_set_hidden(w.clean_patch, true);
  }

  // The banner: the panel's rectangle, holding everything that slides. Its
  // children are placed relative to it (bx, by convert from the screen).
  w.banner = ui::box(root);
  lv_obj_t *banner = w.banner ? w.banner : root;
  const int32_t bx = w.banner ? BANNER_X : 0;
  const int32_t by = w.banner ? BANNER_Y : 0;
  if (w.banner) ui::place(w.banner, BANNER_X, BANNER_Y, BANNER_WIDTH, BANNER_HEIGHT);
  w.panel_view = lv_image_create(banner);
  if (w.panel_view) {
    lv_obj_remove_style_all(w.panel_view);
    lv_obj_set_clickable(w.panel_view, false);
    ui::place(w.panel_view, 0, 0, BANNER_WIDTH, BANNER_HEIGHT);
    lv_obj_set_hidden(w.panel_view, true);
  }
  w.glass = ui::glass_panel(banner, BANNER_X - bx, BANNER_Y - by, BANNER_WIDTH, BANNER_HEIGHT, true);
  if (w.glass) lv_obj_set_style_radius(w.glass, art::PANEL_SHAPE.radius, LV_PART_MAIN);

  // Top row: close on the left, "Up next" on the right, both on the picture.
  // The close button is an arrow pointing left (owner, 2026-12-05).
  ui::place(ui::round_button_on_picture(root, ui::ICON_CHEVRON_LEFT, on_close_tap), ui::TOP_ROW_X, ui::TOP_ROW_Y);
  w.queue_button = ui::round_button_on_picture(root, ui::ICON_QUEUE, on_queue_tap);
  ui::place(w.queue_button, ui::SHEET_SIDE - ui::TOP_ROW_X - ui::ROUND_BUTTON_SIZE, ui::TOP_ROW_Y);

  // The song's title on the bare cover, bottom left, between the left edge of
  // the back button and the right edge of "Up next"; shown only while the
  // banner is hidden. A plain label: taps go through to the cover.
  w.hidden_title = song_label(root, hidden_title_font(), HIDDEN_TITLE_WIDTH, LV_TEXT_ALIGN_LEFT);
  if (w.hidden_title) {
    ui::place(w.hidden_title, HIDDEN_TITLE_X, hidden_title_y(hidden_title_font()));
    lv_obj_set_style_text_color(w.hidden_title, lv_color_white(), LV_PART_MAIN);
    lv_obj_set_hidden(w.hidden_title, true);
  }

  // Title and "Artist · Album", one centred line each.
  w.title = song_label(banner, fonts.body, TEXT_WIDTH, LV_TEXT_ALIGN_CENTER);
  ui::place(w.title, TEXT_X - bx, TITLE_CENTRE_Y - ui::line_height(fonts.body) / 2 - by);
  w.subtitle = song_label(banner, fonts.small, TEXT_WIDTH, LV_TEXT_ALIGN_CENTER, ui::TextTone::SECONDARY);
  ui::place(w.subtitle, TEXT_X - bx, SUBTITLE_CENTRE_Y - ui::line_height(fonts.small) / 2 - by);

  // The seek bar: a thin bar with a round knob and a tall touch target.
  build_progress(banner, w.progress, SEEK_X - bx, SEEK_Y - by, SEEK_WIDTH, TIMES_CENTRE_Y - by, TIME_WIDTH);
  // The player's name, small, centred between the two times (phase N15).
  w.source = song_label(banner, fonts.small, SEEK_WIDTH - 2 * TIME_WIDTH - 8, LV_TEXT_ALIGN_CENTER,
                        ui::TextTone::SECONDARY);
  ui::place(w.source, SEEK_X + TIME_WIDTH + 4 - bx, TIMES_CENTRE_Y - ui::line_height(fonts.small) / 2 - by);

  // Five round controls, symmetric around play / pause.
  const auto control = [banner, bx, by](const char *icon, ui::TapHandler tap, int32_t centre_x, int32_t size,
                                        bool primary, const lv_font_t *font) {
    lv_obj_t *button = ui::round_button(banner, icon, tap, nullptr, primary);
    if (!button) return button;
    lv_obj_set_size(button, size, size);
    ui::place(button, centre_x - size / 2 - bx, CONTROLS_CENTRE_Y - size / 2 - by);
    if (font) ui::set_font(ui::button_label(button), font);
    return button;
  };
  const lv_font_t *transport = s.bindings.transport_font;
  // Lyrics (phase P5): the lyrics view, on top of the player.
  w.lyrics = control(ui::ICON_LYRICS, on_lyrics_tap, 61, 44, false, nullptr);
  w.previous = control(ICON_SKIP_PREVIOUS, on_previous, 145, 52, false, transport);
  w.play = control(ICON_PLAY, on_play_pause, 240, 66, true, transport);
  w.next = control(ICON_SKIP_NEXT, on_next, 335, 52, false, transport);
  w.like = control(ui::ICON_HEART_OUTLINE, on_like, 419, 44, false, nullptr);
}

void player_opened(ui::OpenReason reason) {
  State &s = state();
  if (reason == ui::OpenReason::OPENED) {
    s.auto_opened = s.alert_requested;
    ESP_LOGD(TAG, "Player opened %s (generation %u, %s)", s.auto_opened ? "by a new song" : "by the user",
             static_cast<unsigned>(s.snapshot.generation), playback_state_name(s.snapshot.state));
  }
  s.alert_requested = false;
  render_player(s, esphome::millis());
  // The first tick lands on the next full second of the song.
  ui::tick_soon();
}

void player_closed(ui::CloseReason reason) {
  State &s = state();
  // The banner is back when the player is next built (note 12).
  s.banner.reset();
  s.banner_offset = 0;
  s.banner_user_hidden = false;
  s.banner_frozen = false;
  s.banner_hurry.stop();
  s.player_ui = PlayerUi{};
  s.cover_shown = false;
  s.seeking = false;
  if (reason == ui::CloseReason::CLOSED) s.auto_opened = false;
}

uint32_t player_tick(uint32_t now) {
  State &s = state();
  if (!player_shown(s)) return 0;
  render_progress(s, s.player_ui.progress, now);
  render_controls(s, now);
  // The previous cover gives way to the placeholder when nothing arrives.
  apply_cover(s, now, false);
  // No cover any more (or not this song's): the banner comes back.
  // While the next song's cover is on its way, a banner the user hid stays
  // hidden (note 14): the old cover and its clean copy are still on screen.
  if (s.banner.away() && !s.banner_frozen && !(s.banner_user_hidden && s.cover.decoding) && !banner_available(s))
    reset_banner(s);
  if (s.snapshot.state != PlaybackState::PLAYING || s.seeking) return 1000;
  return next_second_delay_ms(shown_position(s, now));
}

// ---------------------------------------------------------------------------
// Up next
// ---------------------------------------------------------------------------

void on_close_all_tap(lv_event_t *) { ui::close_all(); }

void on_queue_row(lv_event_t *event) {
  State &s = state();
  const auto index = reinterpret_cast<uintptr_t>(lv_event_get_user_data(event));
  if (index >= s.queue_count || s.queue_generation == 0) return;
  send_action(queue_action_id(s.queue_generation, index));
}

// The view's flat background: the cover's average colour, darkened.
art::Rgb queue_background(const State &s) {
  if (s.summary.available) return art::backdrop(art::from_hex(s.summary.average_rgb));
  return art::from_hex(ui::gradient(ui::Background::NIGHT).bottom);
}

void on_picture_deleted(lv_event_t *event) {
  auto *buffer = static_cast<lv_draw_buf_t *>(lv_event_get_user_data(event));
  if (buffer) lv_draw_buf_destroy(buffer);
}

void layout_header(SongHeader &w);

// The header picture: the thumbnail shrunk to 40 px, its round corners
// already mixed into the view's background `base`.
void style_header(State &s, lv_obj_t *root, SongHeader &w, art::Rgb base, bool with_picture = true) {
  if (w.picture) {
    lv_obj_delete(w.picture);
    w.picture = nullptr;
  }
  if (with_picture && s.summary.thumbnail) {
    lv_draw_buf_t *buffer =
        lv_draw_buf_create(HEADER_PICTURE_SIDE, HEADER_PICTURE_SIDE, LV_COLOR_FORMAT_RGB565, LV_STRIDE_AUTO);
    lv_obj_t *picture = buffer && buffer->data ? lv_image_create(root) : nullptr;
    if (picture) {
      art::header_picture(s.summary.thumbnail, s.summary.big_endian, HEADER_PICTURE_FACTOR, HEADER_PICTURE_RADIUS,
                          base, buffer->data, buffer->header.stride, false);
      lv_obj_remove_style_all(picture);
      lv_obj_set_clickable(picture, false);
      lv_image_set_src(picture, buffer);
      lv_obj_add_event_cb(picture, on_picture_deleted, LV_EVENT_DELETE, buffer);
      w.picture = picture;
    } else if (buffer) {
      lv_draw_buf_destroy(buffer);
    }
  }
  layout_header(w);
}

// Header: [picture] title / artist, centred as a group between the buttons.
void layout_header(SongHeader &w) {
  if (!w.title || !w.subtitle) return;
  const ui::Fonts &fonts = ui::fonts();
  const int32_t picture = w.picture ? HEADER_PICTURE_SIDE + HEADER_GAP : 0;
  const int32_t available = HEADER_RIGHT - HEADER_LEFT - picture;
  const int32_t wanted = std::max(ui::text_width(fonts.small, lv_label_get_text(w.title)),
                                  ui::text_width(fonts.small, lv_label_get_text(w.subtitle))) + 2;
  const int32_t text_width = std::max<int32_t>(40, std::min(available, wanted));
  const int32_t left = HEADER_LEFT + (HEADER_RIGHT - HEADER_LEFT - picture - text_width) / 2;
  const int32_t line = ui::line_height(fonts.small);
  const int32_t top = ui::TOP_ROW_Y + (ui::TOP_ROW_HEIGHT - 2 * line) / 2;
  if (w.picture) ui::place(w.picture, left, ui::TOP_ROW_Y + (ui::TOP_ROW_HEIGHT - HEADER_PICTURE_SIDE) / 2);
  lv_obj_set_width(w.title, text_width);
  lv_obj_set_width(w.subtitle, text_width);
  ui::place(w.title, left + picture, top);
  ui::place(w.subtitle, left + picture, top + line);
}

void build_header(lv_obj_t *root, SongHeader &w, lv_text_align_t align = LV_TEXT_ALIGN_LEFT) {
  const ui::Fonts &fonts = ui::fonts();
  w.title = song_label(root, fonts.small, 100, align);
  w.subtitle = song_label(root, fonts.small, 100, align, ui::TextTone::SECONDARY);
}

void render_header(State &s, SongHeader &w) {
  const Snapshot &snapshot = s.snapshot;
  const bool nothing = nothing_playing(snapshot);
  std::string title = nothing ? std::string("Nothing playing") : display_text(snapshot.title);
  if (title.empty()) title = snapshot.application_name.empty() ? std::string("Music")
                                                                : display_text(snapshot.application_name);
  set_song_text(w.title, title);
  set_song_text(w.subtitle, nothing ? std::string() : display_text(snapshot.artist));
  layout_header(w);
}

// Dark glass and its light border over a flat background, mixed here so
// nothing is blended while drawing.
art::Rgb dark_glass(art::Rgb base) { return art::mix(base, art::Rgb{0x12, 0x12, 0x18}, 102); }
art::Rgb glass_border(art::Rgb glass) { return art::mix(glass, art::Rgb{255, 255, 255}, 46); }

// Colours that depend on the cover: the background, the rows and the small
// picture in the header.
void style_queue(State &s) {
  QueueUi &w = s.queue_ui;
  if (!w.root) return;
  const art::Rgb base = queue_background(s);
  lv_obj_set_style_bg_color(w.root, lv_color_hex(art::to_hex(base)), LV_PART_MAIN);
  ui::set_gradient_hidden(w.root, s.summary.available);
  const art::Rgb glass = dark_glass(base);
  const art::Rgb border = glass_border(glass);
  const art::Rgb pressed = art::mix(base, art::Rgb{255, 255, 255}, 46);
  const auto pressed_selector =
      static_cast<lv_style_selector_t>(LV_PART_MAIN) | static_cast<lv_style_selector_t>(LV_STATE_PRESSED);
  for (lv_obj_t *row : w.rows) {
    if (!row) continue;
    lv_obj_set_style_bg_color(row, lv_color_hex(art::to_hex(glass)), LV_PART_MAIN);
    lv_obj_set_style_border_color(row, lv_color_hex(art::to_hex(border)), LV_PART_MAIN);
    lv_obj_set_style_bg_color(row, lv_color_hex(art::to_hex(pressed)), pressed_selector);
  }
  style_header(s, w.root, w.header, base);
  s.queue_cover_revision = s.summary.revision;
}

void render_queue(State &s) {
  QueueUi &w = s.queue_ui;
  if (!w.root) return;
  const Snapshot &snapshot = s.snapshot;
  const bool available = playback_available(snapshot);
  render_header(s, w.header);

  const size_t count = available ? std::min(snapshot.up_next.size(), MAX_UP_NEXT_ROWS) : 0;
  for (size_t i = 0; i < MAX_UP_NEXT_ROWS; ++i) {
    const bool used = i < count;
    ui::set_hidden(w.rows[i], !used);
    if (!used) continue;
    const QueueItem &item = snapshot.up_next[i];
    ui::set_text(w.row_index[i], std::to_string(i + 1).c_str());
    set_song_text(w.row_text[i], queue_row_text(display_text(item.title), display_text(item.artist)));
    ui::set_text(w.row_time[i], item.has_duration ? format_track_time(item.duration_ms).c_str() : "");
  }
  const uint32_t hidden = available ? up_next_hidden_count(snapshot, count) : 0;
  ui::set_text(w.footer, up_next_more_label(hidden).c_str());
  ui::set_hidden(w.footer, hidden == 0);
  ui::set_hidden(w.empty, count != 0);
  s.queue_generation = available ? snapshot.generation : 0;
  s.queue_count = count;
}

void build_queue(lv_obj_t *root) {
  State &s = state();
  QueueUi &w = s.queue_ui;
  w = QueueUi{};
  w.root = root;
  const ui::Fonts &fonts = ui::fonts();

  // Back on the left (the framework's), close everything on the right; the
  // song in between.
  ui::top_row(root, "", nullptr, ui::ICON_CLOSE, on_close_all_tap);
  build_header(root, w.header);

  // Eight rows, built once; no scrolling.
  const int32_t small_height = ui::line_height(fonts.small);
  const int32_t body_height = ui::line_height(fonts.body);
  const int32_t text_x = 12 + ROW_INDEX_WIDTH + 12;
  const int32_t text_width = ROW_WIDTH - text_x - ROW_TIME_WIDTH - 14 - 8;
  for (size_t i = 0; i < MAX_UP_NEXT_ROWS; ++i) {
    lv_obj_t *row = ui::box(root);
    w.rows[i] = row;
    if (!row) continue;
    ui::place(row, ROW_X, ROW_TOP + static_cast<int32_t>(i) * ROW_PITCH, ROW_WIDTH, ROW_HEIGHT);
    lv_obj_set_style_radius(row, ROW_RADIUS, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(row, 1, LV_PART_MAIN);
    lv_obj_set_style_border_opa(row, LV_OPA_COVER, LV_PART_MAIN);
    w.row_index[i] = ui::label(row, fonts.small, "", ui::TextTone::SECONDARY);
    ui::single_line(w.row_index[i], ROW_INDEX_WIDTH, LV_TEXT_ALIGN_RIGHT);
    ui::place(w.row_index[i], 12, (ROW_HEIGHT - small_height) / 2 - 1);
    w.row_text[i] = song_label(row, fonts.body, text_width, LV_TEXT_ALIGN_LEFT);
    ui::place(w.row_text[i], text_x, (ROW_HEIGHT - body_height) / 2 - 1);
    w.row_time[i] = ui::label(row, fonts.small, "", ui::TextTone::SECONDARY);
    ui::single_line(w.row_time[i], ROW_TIME_WIDTH, LV_TEXT_ALIGN_RIGHT);
    ui::place(w.row_time[i], ROW_WIDTH - 14 - ROW_TIME_WIDTH, (ROW_HEIGHT - small_height) / 2 - 1);
    ui::bind_tap(row, on_queue_row, reinterpret_cast<void *>(static_cast<uintptr_t>(i)));
    ui::set_hidden(row, true);
  }
  w.footer = ui::label(root, fonts.small, "", ui::TextTone::SECONDARY);
  ui::single_line(w.footer, ROW_WIDTH, LV_TEXT_ALIGN_CENTER);
  ui::place(w.footer, ROW_X, ROW_TOP + static_cast<int32_t>(MAX_UP_NEXT_ROWS) * ROW_PITCH);
  ui::set_hidden(w.footer, true);
  w.empty = ui::label(root, fonts.body, "Nothing queued", ui::TextTone::SECONDARY);
  ui::single_line(w.empty, ROW_WIDTH, LV_TEXT_ALIGN_CENTER);
  ui::place(w.empty, ROW_X, 228);
}

void queue_opened(ui::OpenReason) {
  State &s = state();
  style_queue(s);
  render_queue(s);
}

void queue_closed(ui::CloseReason) {
  // The header picture's buffer goes with its widget.
  state().queue_ui = QueueUi{};
}

// ---------------------------------------------------------------------------
// Lyrics (phase P5, mock-up 05)
// ---------------------------------------------------------------------------

namespace lyr = espdesktop::now_playing::lyrics;

constexpr const char *LYRICS_LOADING = "Loading lyrics...";
constexpr const char *LYRICS_NONE = "No lyrics for this song";
constexpr const char *LYRICS_UNSUPPORTED = "These lyrics are not in a script this panel can show";
constexpr const char *LYRICS_NOTHING = "Nothing playing";

std::string lyrics_action_id(uint32_t generation) { return "spotify.lyrics." + std::to_string(generation); }

// Asks the computer for the lyrics of the song on screen, once per song while
// the view is open (the store forgets them when the view closes).
void ensure_lyrics_request(State &s, uint32_t now) {
  if (!ui::on_stack(s.lyrics) || nothing_playing(s.snapshot) || s.snapshot.generation == 0) return;
  const lyr::Summary summary = lyr::store().summary();
  if (summary.generation == s.snapshot.generation && summary.state != lyr::State::IDLE) return;
  // Wait for the answer of this song only; the previous song's lines go now.
  lyr::store().request(s.snapshot.generation, now);
  ++s.lyrics_requests;
  if (!send_action(lyrics_action_id(s.snapshot.generation)))
    ESP_LOGD(TAG, "Lyrics request for generation %u not sent", static_cast<unsigned>(s.snapshot.generation));
}

art::Rgb lyrics_dim_colour(art::Rgb base) { return art::mix(base, art::Rgb{255, 255, 255}, LYRICS_DIM_Q8); }

// The lyrics background (owner's request, 2026-12-05): the cover blurred,
// darkened and stretched over the whole view, made from the thumbnail when the
// view appears or the cover changes. 460,800 bytes of PSRAM, only while the
// view is on screen; without them the view keeps its flat colour.
struct LyricsBackdrop {
  lv_image_dsc_t dsc{};
  uint8_t *pixels{nullptr};
};

void on_backdrop_deleted(lv_event_t *event) {
  auto *data = static_cast<LyricsBackdrop *>(lv_event_get_user_data(event));
  if (!data) return;
  lv_image_cache_drop(&data->dsc);
  if (data->pixels)
    esphome::RAMAllocator<uint8_t>(esphome::RAMAllocator<uint8_t>::ALLOC_EXTERNAL).deallocate(data->pixels,
                                                                                                art::COVER_BYTES);
  delete data;
}

// Paints the background for the current cover. False: the flat colour shows.
bool paint_lyrics_backdrop(State &s) {
  LyricsUi &w = s.lyrics_ui;
  if (!w.backdrop) return false;
  const uint8_t *thumb = s.summary.available ? s.summary.thumbnail : nullptr;
  if (!thumb) {
    ui::set_hidden(w.backdrop, true);
    return false;
  }
  esphome::RAMAllocator<uint8_t> bytes(esphome::RAMAllocator<uint8_t>::ALLOC_EXTERNAL);
  esphome::RAMAllocator<uint16_t> words(esphome::RAMAllocator<uint16_t>::ALLOC_EXTERNAL);
  if (!w.backdrop_data) {
    auto *data = new (std::nothrow) LyricsBackdrop();
    if (data) data->pixels = bytes.allocate(art::COVER_BYTES);
    if (!data || !data->pixels) {
      delete data;
      ESP_LOGW(TAG, "No room for the lyrics background (largest PSRAM block %u)",
               static_cast<unsigned>(largest_free_block()));
      ui::set_hidden(w.backdrop, true);
      return false;
    }
    data->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    data->dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    data->dsc.header.w = art::COVER_SIDE;
    data->dsc.header.h = art::COVER_SIDE;
    data->dsc.header.stride = art::COVER_SIDE * 2;
    data->dsc.data = data->pixels;
    data->dsc.data_size = art::COVER_BYTES;
    lv_obj_add_event_cb(w.backdrop, on_backdrop_deleted, LV_EVENT_DELETE, data);
    w.backdrop_data = data;
  }
  uint8_t *small = bytes.allocate(art::SMALL_BYTES);
  uint16_t *lines = words.allocate(art::LINE_WORDS);
  const bool made = small && lines;
  if (made)
    art::lyrics_backdrop(thumb, s.summary.big_endian, small, lines, w.backdrop_data->pixels, false);
  if (small) bytes.deallocate(small, art::SMALL_BYTES);
  if (lines) words.deallocate(lines, art::LINE_WORDS);
  if (!made) {
    ui::set_hidden(w.backdrop, true);
    return false;
  }
  lv_image_cache_drop(&w.backdrop_data->dsc);
  lv_image_set_src(w.backdrop, &w.backdrop_data->dsc);
  lv_obj_invalidate(w.backdrop);
  ui::set_hidden(w.backdrop, false);
  return true;
}

// Colours that depend on the cover: the background, the strip, the dim lines
// and the header picture.
void style_lyrics(State &s) {
  LyricsUi &w = s.lyrics_ui;
  if (!w.root) return;
  const art::Rgb base = queue_background(s);
  lv_obj_set_style_bg_color(w.root, lv_color_hex(art::to_hex(base)), LV_PART_MAIN);
  ui::set_gradient_hidden(w.root, s.summary.available);
  paint_lyrics_backdrop(s);
  if (w.strip) {
    const art::Rgb glass = dark_glass(base);
    lv_obj_set_style_bg_color(w.strip, lv_color_hex(art::to_hex(glass)), LV_PART_MAIN);
    lv_obj_set_style_border_color(w.strip, lv_color_hex(art::to_hex(glass_border(glass))), LV_PART_MAIN);
  }
  // No small cover here (the whole background is the cover): the song and
  // the artist alone, centred.
  style_header(s, w.root, w.header, base, false);
  s.lyrics_cover_revision = s.summary.revision;
  // The dim colour is mixed for this background: draw the lines again.
  w.colours = art::to_hex(base);
  w.mode = LyricsMode::NOTHING_DRAWN;
}

// Sets a lyric label's text, font and colour and sizes it to one or two rows
// (two at most: "..." after that). Returns its height, 0 when hidden.
int32_t set_lyric_line(lv_obj_t *label, const std::string &text, const lv_font_t *font, uint32_t colour) {
  if (!label) return 0;
  if (text.empty()) {
    ui::set_hidden(label, true);
    return 0;
  }
  ui::set_font(label, font);
  lv_obj_set_style_text_color(label, lv_color_hex(colour), LV_PART_MAIN);
  const char *current = lv_label_get_text(label);
  if (!current || text != current) lv_label_set_text(label, text.c_str());
  const int32_t row = ui::line_height(font);
  lv_point_t size{};
  lv_text_get_size(&size, text.c_str(), font, 0, 0, LYRICS_WIDTH, LV_TEXT_FLAG_NONE);
  const int32_t height = size.y > row + row / 2 ? 2 * row : row;
  lv_obj_set_size(label, LYRICS_WIDTH, height);
  ui::set_hidden(label, false);
  return height;
}

void hide_lyric_lines(LyricsUi &w) {
  for (lv_obj_t *label : w.lines) ui::set_hidden(label, true);
  ui::set_hidden(w.note, true);
  ui::set_hidden(w.pager, true);
}

void draw_lyrics_message(LyricsUi &w, const char *text) {
  if (w.mode == LyricsMode::MESSAGE && w.message_text == text) return;
  hide_lyric_lines(w);
  ui::set_text(w.message, text);
  ui::set_hidden(w.message, false);
  w.mode = LyricsMode::MESSAGE;
  w.message_text = text;
}

std::string lyric_line(size_t index) {
  std::string text;
  lyr::store().line(index, text);
  return text;
}

// Time-synced: two lines before the current one, the current one large and
// white, two after. The current line's slot is always two rows tall.
void draw_synced(State &s, int32_t index) {
  LyricsUi &w = s.lyrics_ui;
  const ui::Fonts &fonts = ui::fonts();
  const uint32_t dim = art::to_hex(lyrics_dim_colour(art::from_hex(w.colours)));
  ui::set_hidden(w.message, true);
  ui::set_hidden(w.note, true);
  ui::set_hidden(w.pager, true);
  const int32_t title_row = ui::line_height(fonts.title);
  const int32_t slot_top = LYRICS_CURRENT_CENTRE_Y - title_row;
  const int32_t slot_bottom = slot_top + 2 * title_row;
  const auto text_at = [&](int32_t line) -> std::string {
    if (line < 0) return std::string();
    return lyric_line(static_cast<size_t>(line));
  };
  // Before the first line the current slot shows a pause mark.
  std::string current = index < 0 ? std::string("...") : text_at(index);
  if (current.empty()) current = "...";
  lv_obj_t *now_label = w.lines[LYRICS_CURRENT_SLOT];
  const int32_t height = set_lyric_line(now_label, current, fonts.title, ui::COLOR_TEXT);
  ui::place(now_label, LYRICS_X, height < 2 * title_row ? LYRICS_CURRENT_CENTRE_Y - height / 2 : slot_top);
  // Upwards from the slot.
  int32_t bottom = slot_top - LYRICS_GAP;
  for (int k = 1; k <= 2; ++k) {
    lv_obj_t *label = w.lines[LYRICS_CURRENT_SLOT - k];
    const int32_t h = set_lyric_line(label, text_at(index - k), fonts.body, dim);
    if (h > 0 && bottom - h >= LYRICS_TOP) {
      ui::place(label, LYRICS_X, bottom - h);
      bottom -= h + LYRICS_GAP;
    } else {
      ui::set_hidden(label, true);
      bottom = LYRICS_TOP - 1;  // nothing further up
    }
  }
  // Downwards.
  int32_t top = slot_bottom + LYRICS_GAP;
  for (int k = 1; k <= 2; ++k) {
    lv_obj_t *label = w.lines[LYRICS_CURRENT_SLOT + k];
    const int32_t h = set_lyric_line(label, text_at(index + k), fonts.body, dim);
    if (h > 0 && top + h <= LYRICS_BOTTOM) {
      ui::place(label, LYRICS_X, top);
      top += h + LYRICS_GAP;
    } else {
      ui::set_hidden(label, true);
      top = LYRICS_BOTTOM + 1;
    }
  }
  w.mode = LyricsMode::SYNCED;
  w.index = index;
  w.message_text = nullptr;
}

// Lyrics without times: five lines, white, stacked in the middle; a tap on
// the upper / lower half moves one screen.
void draw_unsynced(State &s, size_t start, size_t total) {
  LyricsUi &w = s.lyrics_ui;
  const ui::Fonts &fonts = ui::fonts();
  ui::set_hidden(w.message, true);
  int32_t heights[LYRICS_SLOTS]{};
  int32_t sum = 0;
  size_t shown = 0;
  for (size_t k = 0; k < LYRICS_SLOTS; ++k) {
    const size_t line = start + k;
    std::string text = line < total ? lyric_line(line) : std::string();
    if (line < total && text.empty()) text = "...";
    heights[k] = set_lyric_line(w.lines[k], text, fonts.body, ui::COLOR_TEXT);
    if (heights[k] > 0) {
      sum += heights[k] + (shown > 0 ? LYRICS_PAGE_GAP : 0);
      ++shown;
    }
  }
  const int32_t area = LYRICS_NOTE_Y - 6 - LYRICS_TOP;
  int32_t y = LYRICS_TOP + (sum < area ? (area - sum) / 2 : 0);
  for (size_t k = 0; k < LYRICS_SLOTS; ++k) {
    if (heights[k] == 0) continue;
    ui::place(w.lines[k], LYRICS_X, y);
    y += heights[k] + LYRICS_PAGE_GAP;
  }
  ui::set_hidden(w.note, false);
  ui::set_hidden(w.pager, total > lyr::LINES_PER_PAGE ? false : true);
  w.mode = LyricsMode::UNSYNCED;
  w.index = static_cast<int32_t>(start);
  w.message_text = nullptr;
}

void render_lyrics_controls(State &s, uint32_t now) {
  LyricsUi &w = s.lyrics_ui;
  ui::set_text(ui::button_label(w.play), shown_playing(s, now) ? ICON_PAUSE : ICON_PLAY);
  ui::set_enabled(w.play, playback_available(s.snapshot) && offers(s.snapshot, CONTROL_PLAY_PAUSE));
  ui::set_enabled(w.next, playback_available(s.snapshot) && offers(s.snapshot, CONTROL_NEXT));
}

// Draws what the lyrics are now and returns the delay until the next look.
uint32_t render_lyrics(State &s, uint32_t now) {
  LyricsUi &w = s.lyrics_ui;
  if (!w.root) return 1000;
  if (nothing_playing(s.snapshot)) {
    draw_lyrics_message(w, LYRICS_NOTHING);
    return 1000;
  }
  const lyr::Summary summary = lyr::store().summary();
  const bool this_song = summary.generation == s.snapshot.generation;
  const lyr::State state = this_song ? summary.state : lyr::State::LOADING;
  switch (state) {
    case lyr::State::IDLE:
    case lyr::State::LOADING: {
      const uint32_t waited = now - summary.requested_at_ms;
      if (this_song && waited >= lyr::LOADING_TIMEOUT_MS) {
        draw_lyrics_message(w, LYRICS_NONE);
        return 1000;
      }
      draw_lyrics_message(w, LYRICS_LOADING);
      return this_song ? std::max<uint32_t>(LYRICS_TICK_MIN_MS, lyr::LOADING_TIMEOUT_MS - waited) : 500;
    }
    case lyr::State::NONE:
      draw_lyrics_message(w, LYRICS_NONE);
      return 1000;
    case lyr::State::UNSUPPORTED:
      draw_lyrics_message(w, LYRICS_UNSUPPORTED);
      return 1000;
    case lyr::State::OK:
      break;
  }
  const uint32_t position = shown_position(s, now);
  const bool redraw = w.mode == LyricsMode::NOTHING_DRAWN || w.mode == LyricsMode::MESSAGE ||
      w.revision != summary.revision;
  if (!summary.synced) {
    if (s.lyrics_page_generation != s.snapshot.generation || redraw) {
      if (s.lyrics_page_generation != s.snapshot.generation) s.lyrics_paged = false;
      s.lyrics_page_generation = s.snapshot.generation;
    }
    if (!s.lyrics_paged)
      s.lyrics_page = lyr::page_start_for(position, s.snapshot.duration_ms, summary.total);
    if (redraw || w.mode != LyricsMode::UNSYNCED || w.index != static_cast<int32_t>(s.lyrics_page)) {
      draw_unsynced(s, s.lyrics_page, summary.total);
      w.revision = summary.revision;
    }
    return 1000;
  }
  const int32_t index = lyr::store().line_at(position);
  if (redraw || w.mode != LyricsMode::SYNCED || w.index != index) {
    draw_synced(s, index);
    w.revision = summary.revision;
  }
  if (!shown_playing(s, now) || s.seeking) return 1000;
  // Next look: when the next line starts or the next second of the clock,
  // whichever is first, but not more often than four times a second.
  const uint32_t until_line = lyr::store().ms_until_next(index, position);
  const uint32_t until_second = next_second_delay_ms(position);
  return std::max<uint32_t>(LYRICS_TICK_MIN_MS, std::min(until_line, until_second));
}

void on_lyrics_play_pause(lv_event_t *event) {
  on_play_pause(event);
  State &s = state();
  render_lyrics_controls(s, esphome::millis());
}

void on_lyrics_pager(lv_event_t *event) {
  State &s = state();
  LyricsUi &w = s.lyrics_ui;
  const lyr::Summary summary = lyr::store().summary();
  if (!w.pager || summary.state != lyr::State::OK || summary.synced) return;
  lv_indev_t *indev = lv_event_get_indev(event);
  if (!indev) indev = lv_indev_active();
  if (!indev) return;
  lv_point_t point{};
  lv_indev_get_point(indev, &point);
  lv_area_t area{};
  lv_obj_get_coords(w.pager, &area);
  const int direction = point.y < (area.y1 + area.y2) / 2 ? -1 : +1;
  s.lyrics_paged = true;
  s.lyrics_page = lyr::page_step(s.lyrics_page, direction, summary.total);
  ui::tick_soon();
}

void build_lyrics(lv_obj_t *root) {
  State &s = state();
  LyricsUi &w = s.lyrics_ui;
  w = LyricsUi{};
  w.root = root;
  const ui::Fonts &fonts = ui::fonts();

  // The blurred cover first, so everything else is drawn over it.
  w.backdrop = lv_image_create(root);
  if (w.backdrop) {
    lv_obj_remove_style_all(w.backdrop);
    lv_obj_set_clickable(w.backdrop, false);
    ui::place(w.backdrop, 0, 0, art::COVER_SIDE, art::COVER_SIDE);
    ui::set_hidden(w.backdrop, true);
  }

  // Back on the left (the framework's), close everything on the right; the
  // song in between, centred.
  ui::top_row(root, "", nullptr, ui::ICON_CLOSE, on_close_all_tap);
  build_header(root, w.header, LV_TEXT_ALIGN_CENTER);

  // Unsynced lyrics: the upper / lower half of the text area turn the page.
  // Under the lines, so it takes the taps on them too.
  w.pager = ui::box(root);
  if (w.pager) {
    ui::place(w.pager, 0, LYRICS_TOP, ui::SHEET_SIDE, LYRICS_BOTTOM - LYRICS_TOP);
    ui::bind_tap(w.pager, on_lyrics_pager);
    ui::set_hidden(w.pager, true);
  }
  for (lv_obj_t *&line : w.lines) {
    line = ui::label(root, fonts.body, "");
    if (!line) continue;
    lv_label_set_long_mode(line, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(line, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
    lv_obj_set_style_base_dir(line, LV_BASE_DIR_LTR, LV_PART_MAIN);
    ui::set_hidden(line, true);
  }
  w.message = ui::label(root, fonts.body, "", ui::TextTone::SECONDARY);
  if (w.message) {
    lv_label_set_long_mode(w.message, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(w.message, LYRICS_WIDTH);
    lv_obj_set_style_text_align(w.message, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    ui::place(w.message, LYRICS_X, LYRICS_CURRENT_CENTRE_Y - ui::line_height(fonts.body));
    ui::set_hidden(w.message, true);
  }
  w.note = ui::label(root, fonts.small, "Not time-synced", ui::TextTone::SECONDARY);
  ui::single_line(w.note, LYRICS_WIDTH, LV_TEXT_ALIGN_CENTER);
  ui::place(w.note, LYRICS_X, LYRICS_NOTE_Y);
  ui::set_hidden(w.note, true);

  // The small player strip: dark glass (colours mixed in style_lyrics), play /
  // pause, the seek bar with its times, next.
  w.strip = ui::box(root);
  if (w.strip) {
    ui::place(w.strip, STRIP_X, STRIP_Y, STRIP_WIDTH, STRIP_HEIGHT);
    lv_obj_set_style_radius(w.strip, STRIP_RADIUS, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(w.strip, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(w.strip, 1, LV_PART_MAIN);
    lv_obj_set_style_border_opa(w.strip, LV_OPA_COVER, LV_PART_MAIN);
  }
  const lv_font_t *transport = s.bindings.transport_font_small ? s.bindings.transport_font_small
                                                               : s.bindings.transport_font;
  w.play = ui::round_button(root, ICON_PLAY, on_lyrics_play_pause, nullptr, true);
  if (w.play) {
    lv_obj_set_size(w.play, STRIP_PLAY_SIZE, STRIP_PLAY_SIZE);
    ui::place(w.play, STRIP_PLAY_CENTRE_X - STRIP_PLAY_SIZE / 2, STRIP_CENTRE_Y - STRIP_PLAY_SIZE / 2);
    if (transport) ui::set_font(ui::button_label(w.play), transport);
  }
  w.next = ui::round_button(root, ICON_SKIP_NEXT, on_next);
  if (w.next) {
    ui::place(w.next, STRIP_NEXT_CENTRE_X - ui::ROUND_BUTTON_SIZE / 2, STRIP_CENTRE_Y - ui::ROUND_BUTTON_SIZE / 2);
    if (transport) ui::set_font(ui::button_label(w.next), transport);
  }
  build_progress(root, w.progress, STRIP_SEEK_X, STRIP_SEEK_Y, STRIP_SEEK_WIDTH, STRIP_TIMES_CENTRE_Y,
                 STRIP_TIME_WIDTH);
}

void lyrics_opened(ui::OpenReason) {
  State &s = state();
  const uint32_t now = esphome::millis();
  style_lyrics(s);
  render_header(s, s.lyrics_ui.header);
  ensure_lyrics_request(s, now);
  render_lyrics_controls(s, now);
  render_progress(s, s.lyrics_ui.progress, now);
  render_lyrics(s, now);
  ui::tick_soon();
}

void lyrics_closed(ui::CloseReason reason) {
  State &s = state();
  s.lyrics_ui = LyricsUi{};
  s.seeking = false;
  // Left for good (back, close): the lines go too. Covered or stepping aside
  // keeps them for when the view comes back.
  if (reason == ui::CloseReason::CLOSED) {
    lyr::store().clear();
    s.lyrics_paged = false;
    s.lyrics_page_generation = 0;
  }
}

uint32_t lyrics_tick(uint32_t now) {
  State &s = state();
  if (!lyrics_shown(s)) return 0;
  render_progress(s, s.lyrics_ui.progress, now);
  render_lyrics_controls(s, now);
  const uint32_t lines = render_lyrics(s, now);
  const uint32_t clock = s.snapshot.state == PlaybackState::PLAYING && !s.seeking
      ? next_second_delay_ms(shown_position(s, now))
      : 1000;
  return std::max<uint32_t>(LYRICS_TICK_MIN_MS, std::min(lines, clock));
}

// ---------------------------------------------------------------------------
// Following the song
// ---------------------------------------------------------------------------

// Leaves the player and its views, whatever is on top of them.
void close_sheets(State &s) {
  for (int i = 0; i < 4 && (ui::on_stack(s.player) || ui::on_stack(s.queue) || ui::on_stack(s.lyrics)); ++i) {
    const ui::SheetId top = ui::current();
    if (top != s.player && top != s.queue && top != s.lyrics) break;  // another sheet is on top: leave it alone
    ui::back();
  }
}

void on_new_song(State &s, uint32_t now) {
  s.song_started_ms = now;
  // A press that began on the previous song (its heart, a row of its queue,
  // its seek bar) must not act on this one when it lifts.
  if (player_shown(s) || queue_shown(s) || lyrics_shown(s)) ui::cancel_presses();
  s.seeking = false;
  // A new song brings the banner back (note 12), unless the user had hidden
  // it (note 14): then it stays hidden.
  if (player_shown(s) && !(s.banner_user_hidden && s.banner.away())) reset_banner(s);
  // The queue view was about the previous song: back to the player. The
  // lyrics view stays and asks for the new song's lyrics (popup_loop).
  if (ui::current() == s.queue) ui::back();
}

void append_json_text(std::string &json, const std::string &text) {
  json.push_back('"');
  for (const char c : text) {
    const auto byte = static_cast<unsigned char>(c);
    if (c == '"' || c == '\\') {
      json.push_back('\\');
      json.push_back(c);
    } else if (byte >= 0x20) {
      json.push_back(c);
    }
  }
  json.push_back('"');
}

// Debug remote state: what the tests need to see without a screenshot.
void describe_json(std::string &json) {
  State &s = state();
  const uint32_t now = esphome::millis();
  const Snapshot &snapshot = s.snapshot;
  char buffer[400];
  json += "{\"state\":\"";
  json += playback_state_name(snapshot.state);
  std::snprintf(buffer, sizeof(buffer),
                "\",\"generation\":%u,\"duration_ms\":%u,\"position_ms\":%u,\"shown_position_ms\":%u,\"liked\":%d,"
                "\"up_next\":%u,\"has_artwork\":%s,\"title\":",
                static_cast<unsigned>(snapshot.generation), static_cast<unsigned>(snapshot.duration_ms),
                static_cast<unsigned>(interpolated_position_ms(snapshot, now)),
                static_cast<unsigned>(playback_available(snapshot) ? shown_position(s, now) : 0),
                static_cast<int>(snapshot.liked), static_cast<unsigned>(snapshot.up_next.size()),
                snapshot.has_artwork ? "true" : "false");
  json += buffer;
  append_json_text(json, snapshot.title);
  json += ",\"source\":";
  append_json_text(json, snapshot.application_name);
  std::snprintf(buffer, sizeof(buffer), ",\"controls\":%u", static_cast<unsigned>(snapshot.controls));
  json += buffer;
  std::snprintf(buffer, sizeof(buffer),
                ",\"auto_open\":%s,\"auto_opened\":%s,\"seeking\":%s,\"seek_pending\":%s,\"cover\":{\"shown\":%s,"
                "\"ready\":%s,\"matches\":%s,\"decoding\":%s,\"thumbnail\":%s,\"average\":\"%06x\",\"revision\":%u,"
                "\"bakes\":%u,\"made_room\":%u,\"decode_ms\":%u,\"bake_ms\":%u,\"bake_passes\":%u,"
                "\"bake_longest_us\":%u}}",
                s.bindings.auto_open && s.bindings.auto_open() ? "true" : "false", s.auto_opened ? "true" : "false",
                s.seeking ? "true" : "false", s.seek_override.active ? "true" : "false",
                s.cover_shown ? "true" : "false", picture_ready(s) ? "true" : "false",
                picture_matches(s) ? "true" : "false", s.cover.decoding ? "true" : "false",
                s.summary.thumbnail != nullptr ? "true" : "false", static_cast<unsigned>(s.summary.average_rgb),
                static_cast<unsigned>(s.summary.revision), static_cast<unsigned>(s.cover.bakes),
                static_cast<unsigned>(s.cover.made_room), static_cast<unsigned>(s.cover.last_decode_ms),
                static_cast<unsigned>(s.cover.last_bake_ms), static_cast<unsigned>(s.cover.last_bake_passes),
                static_cast<unsigned>(s.cover.last_bake_longest_us));
  json += buffer;
  // Lyrics (phase P5): the store and what the view draws. "line_ms" / "line"
  // are the start time and text of the highlighted line (synced) or of the
  // first line shown (unsynced).
  json.pop_back();  // the closing brace of the object
  const lyr::Summary lyrics = lyr::store().summary();
  const LyricsUi &view = s.lyrics_ui;
  const bool drawn = view.root != nullptr && (view.mode == LyricsMode::SYNCED || view.mode == LyricsMode::UNSYNCED);
  std::string line_text;
  uint32_t line_ms = 0;
  if (drawn && view.index >= 0) lyr::store().line(static_cast<size_t>(view.index), line_text, &line_ms);
  std::snprintf(buffer, sizeof(buffer),
                ",\"lyrics\":{\"state\":\"%s\",\"generation\":%u,\"synced\":%s,\"total\":%u,\"received\":%u,"
                "\"text_bytes\":%u,\"held_bytes\":%u,\"requests\":%u,\"shown\":%s,\"mode\":%u,\"index\":%d,"
                "\"paged\":%s,\"line_ms\":%u,\"message\":",
                lyr::state_name(lyrics.state), static_cast<unsigned>(lyrics.generation), lyrics.synced ? "true" : "false",
                static_cast<unsigned>(lyrics.total), static_cast<unsigned>(lyrics.received),
                static_cast<unsigned>(lyrics.text_bytes), static_cast<unsigned>(lyr::store().held_bytes()),
                static_cast<unsigned>(s.lyrics_requests), lyrics_shown(s) ? "true" : "false",
                static_cast<unsigned>(view.mode), drawn ? static_cast<int>(view.index) : -1,
                s.lyrics_paged ? "true" : "false", static_cast<unsigned>(line_ms));
  json += buffer;
  append_json_text(json, view.mode == LyricsMode::MESSAGE && view.message_text ? view.message_text : "");
  json += ",\"line\":";
  append_json_text(json, line_text);
  // The banner (note 12).
  static const char *const PHASES[] = {"shown", "hiding", "hidden", "showing"};
  std::snprintf(buffer, sizeof(buffer),
                "},\"banner\":{\"phase\":\"%s\",\"offset\":%d,\"available\":%s,\"clean\":%s,\"toggles\":%u}}",
                PHASES[static_cast<int>(s.banner.phase())], static_cast<int>(s.banner_offset),
                banner_available(s) ? "true" : "false", s.cover.clean_valid ? "true" : "false",
                static_cast<unsigned>(s.banner_toggles));
  json += buffer;
}

}  // namespace

// ---------------------------------------------------------------------------
// now_playing_sheet.h / now_playing_popup.h
// ---------------------------------------------------------------------------

void register_now_playing_sheets() {
  State &s = state();
  if (s.player != ui::NO_SHEET) return;
  ui::SheetDef player;
  player.name = PLAYER_NAME;
  player.background = ui::Background::NIGHT;
  player.build = build_player;
  player.on_open = player_opened;
  player.on_close = player_closed;
  player.on_tick = player_tick;
  player.tick_period_ms = 1000;
  s.player = ui::register_sheet(player);
  ui::SheetDef queue;
  queue.name = QUEUE_NAME;
  queue.background = ui::Background::NIGHT;
  queue.build = build_queue;
  queue.on_open = queue_opened;
  queue.on_close = queue_closed;
  s.queue = ui::register_sheet(queue);
  ui::SheetDef lyrics;
  lyrics.name = LYRICS_NAME;
  lyrics.background = ui::Background::NIGHT;
  lyrics.build = build_lyrics;
  lyrics.on_open = lyrics_opened;
  lyrics.on_close = lyrics_closed;
  lyrics.on_tick = lyrics_tick;
  lyrics.tick_period_ms = 1000;
  s.lyrics = ui::register_sheet(lyrics);
}

void popup_bind(const PopupBindings &bindings) {
  State &s = state();
  const bool first = !s.bound;
  s.bindings = bindings;
  s.bound = bindings.transport_font != nullptr;
  if (bindings.artwork && first) {
    bindings.artwork->set_post_process(bake_cover);
    bindings.artwork->add_on_finished_callback(on_decode_finished);
    bindings.artwork->add_on_error_callback(on_decode_failed);
  }
  if (first) debug_remote::register_state_section("now_playing", describe_json);
  ESP_LOGI(TAG, "Spotify sheet %s (cover %s)", s.bound ? "ready" : "missing its font", bindings.artwork ? "on" : "off");
}

void popup_loop(bool ui_ready) {
  State &s = state();
  if (!s.bound || s.player == ui::NO_SHEET) return;
  const uint32_t now = esphome::millis();
  // The store's flag covers both snapshots and pushed covers.
  if (store().consume_dirty()) {
    Snapshot next = store().snapshot();
    if (next.revision != s.snapshot.revision) {
      const bool new_generation = next.generation != s.snapshot.generation;
      const bool was_available = playback_available(s.snapshot);
      s.snapshot = std::move(next);
      s.render_pending = true;
      if (playback_available(s.snapshot)) prepare_buffers(s.cover);
      if (new_generation) on_new_song(s, now);
      if (s.policy.observe(s.snapshot, now)) {
        ESP_LOGD(TAG, "New song (generation %u)", static_cast<unsigned>(s.snapshot.generation));
        if (s.bindings.auto_open && s.bindings.auto_open()) {
          // The host wakes the idle screensaver for it, never the night
          // schedule or a display that is off, and waits for an idle touch.
          s.alert_requested = !ui::is_shown(s.player);
          ui::alert(s.player);
        }
      }
      if (was_available && !playback_available(s.snapshot)) {
        // A sheet nobody asked for does not stay to say "Nothing playing".
        if (s.auto_opened) close_sheets(s);
        s.auto_opened = false;
        s.alert_requested = false;
        drop_cover(s);
      }
      const bool playing_now = s.snapshot.state == PlaybackState::PLAYING;
      if (playing_now != s.was_playing) {
        s.was_playing = playing_now;
        if (s.bindings.playing_changed) s.bindings.playing_changed();
      }
    }
    consume_artwork(s, now);
    // The picture in the slot may no longer be this song's.
    refresh_summary(s);
  }
  if (s.cover.decoding && elapsed_at_least(now, s.cover.decoding_started_ms, DECODE_HURRY_MS)) s.cover.hurry.stop();
  if (!ui_ready) return;
  if (s.render_pending) {
    s.render_pending = false;
    if (player_shown(s)) {
      render_player(s, now);
      ui::tick_soon();
    }
    if (queue_shown(s)) {
      if (s.queue_cover_revision != s.summary.revision) style_queue(s);
      render_queue(s);
    }
    if (lyrics_shown(s)) {
      if (s.lyrics_cover_revision != s.summary.revision) style_lyrics(s);
      render_header(s, s.lyrics_ui.header);
      render_lyrics_controls(s, now);
      // A seek on the computer, a pause, a new song: look again at once.
      ui::tick_soon();
    }
  }
  if (ui::on_stack(s.lyrics)) {
    ensure_lyrics_request(s, now);
    // Lines arrived (or the answer "none"): draw them on the next tick.
    if (lyr::store().consume_dirty() && lyrics_shown(s)) ui::tick_soon();
  }
  if (player_shown(s) || queue_shown(s) || lyrics_shown(s)) maybe_request_artwork(s, now);
  // The banner's slide: one step when its time comes.
  if (player_shown(s) && !s.banner.at_rest()) apply_banner(s, now);
}

bool playing() { return state().snapshot.state == PlaybackState::PLAYING; }

CoverSummary cover_summary() { return state().summary; }

}  // namespace espdesktop::now_playing

#else

namespace espdesktop::now_playing {
void register_now_playing_sheets() {}
}  // namespace espdesktop::now_playing

#endif
