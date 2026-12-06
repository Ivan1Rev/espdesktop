#pragma once

// Behaviour of the Spotify now-playing pop-up, kept free of LVGL so the host
// tests can drive it. now_playing_popup.cpp feeds it snapshots and the current
// display/touch situation and applies the returned action to the widgets.
//
// Rules (user decisions, 2026-12):
// - A new song (or a song change while playing) shows the pop-up.
// - It wakes the idle clock/dim screensaver, but never during the night
//   schedule, a display that is off, or a manual sleep.
// - It stays until X. After X it returns on the next song change.
// - It does not hold the idle screensaver off: while the display is not
//   active the sheet steps aside (it is still wanted), comes back when the
//   display is active again, and the next song wakes the display again.
// - Unavailable playback hides it; pause keeps it (showing the play icon).
// - Other code that force-closes modals (for example the computer's focused
//   app opening a subpage) does not dismiss it: it is re-registered at once.

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>

#include "display_mode_controller.h"
#include "now_playing_state.h"

namespace espdesktop::now_playing {

inline constexpr uint32_t PRESS_ARM_MS = 400;
inline constexpr uint32_t TOUCH_IDLE_BEFORE_SHOW_MS = 1500;
inline constexpr uint32_t WAKE_TIMEOUT_MS = 4000;
inline constexpr uint32_t ARTWORK_REQUEST_DELAY_MS = 4000;
inline constexpr uint32_t OPTIMISTIC_HOLD_MS = 4000;

enum class DisplayState : uint8_t {
  READY,     // active, ordinary interaction allowed
  BUSY,      // becoming active (wake in progress, wake touch guard, blank page)
  WAKEABLE,  // idle clock or dim screensaver: a new song may wake it
  ASLEEP,    // night schedule, display off, manual sleep: never wake
};

struct PopupConditions {
  uint32_t now_ms{0};
  DisplayState display{DisplayState::READY};
  uint32_t touch_idle_ms{UINT32_MAX};
  bool grid_screen{true};   // an ordinary grid page (not setup/loading) is active
  bool other_modal{false};  // a different modal or a nested menu owns the screen
};

enum class PopupAction : uint8_t {
  NONE,
  WAKE,        // run the screensaver wake (touch-equivalent)
  SHOW,        // present the sheet and register the modal
  HIDE,        // hide the sheet and release the modal
  REREGISTER,  // sheet still visible; register the modal again after a force close
};

inline bool elapsed_at_least(uint32_t now_ms, uint32_t since_ms, uint32_t duration_ms) {
  return static_cast<uint32_t>(now_ms - since_ms) >= duration_ms;
}

// Maps the display controller's resolved request to what the pop-up may do.
// Only the automatic idle screensaver (clock or dim) may be woken; the night
// schedule, any display-off state and a manual sleep are respected.
// night_schedule is the panel's own night test (screen_schedule_night_active,
// as used by the idle check): with "always on" night modes the idle clock at
// night is requested by the idle timer, so the source alone is not enough.
inline DisplayState classify_display(DisplayMode target_mode,
                                     const std::optional<DisplayRequestSource> &winning_source,
                                     bool allows_focus_navigation, bool night_schedule = false) {
  if (target_mode == DisplayMode::ACTIVE)
    return allows_focus_navigation ? DisplayState::READY : DisplayState::BUSY;
  if (night_schedule) return DisplayState::ASLEEP;
  const bool idle_screensaver = winning_source.has_value() &&
      (*winning_source == DisplayRequestSource::IDLE_TIMER ||
       *winning_source == DisplayRequestSource::PRESENCE_SENSOR);
  const bool soft_mode = target_mode == DisplayMode::CLOCK || target_mode == DisplayMode::DIMMED;
  return idle_screensaver && soft_mode ? DisplayState::WAKEABLE : DisplayState::ASLEEP;
}

class PopupPolicy {
 public:
  // Returns true when the snapshot is an automatic-show trigger.
  bool observe(const Snapshot &snapshot, uint32_t now_ms) {
    if (snapshot.state == PlaybackState::UNAVAILABLE) {
      wanted_ = false;
      wake_pending_ = false;
      waking_ = false;
      have_trigger_ = false;
      trigger_generation_ = 0;
      trigger_content_.clear();
      return false;
    }
    if (snapshot.state != PlaybackState::PLAYING) return false;
    const bool same_track = have_trigger_ &&
        (snapshot.generation == trigger_generation_ ||
         (!snapshot.content_id.empty() && snapshot.content_id == trigger_content_));
    if (same_track) {
      // A reconnecting Companion may renumber the same track.
      trigger_generation_ = snapshot.generation;
      return false;
    }
    have_trigger_ = true;
    trigger_generation_ = snapshot.generation;
    trigger_content_ = snapshot.content_id;
    wanted_ = true;
    wake_pending_ = true;
    waking_ = false;
    triggered_at_ = now_ms;
    return true;
  }

  // X button: hide until the next song.
  void user_closed() {
    wanted_ = false;
    wake_pending_ = false;
    waking_ = false;
    visible_ = false;
    registered_ = false;
  }

  // The shared modal service closed the active modal for someone else
  // (navigation, display takeover, another modal). The sheet stays as it is
  // until next() decides whether to re-register or hide it.
  void system_closed() { registered_ = false; }

  void presented(uint32_t now_ms) {
    visible_ = true;
    registered_ = true;
    shown_at_ = now_ms;
    wake_pending_ = false;
    waking_ = false;
  }

  void reregistered() { registered_ = true; }

  void hidden() {
    visible_ = false;
    registered_ = false;
  }

  PopupAction next(const PopupConditions &conditions) {
    if (!wanted_) return visible_ ? PopupAction::HIDE : PopupAction::NONE;
    switch (conditions.display) {
      case DisplayState::ASLEEP:
        // Never wake for this song; the sheet stays wanted and returns when
        // the user brings the display back.
        wake_pending_ = false;
        waking_ = false;
        return visible_ ? PopupAction::HIDE : PopupAction::NONE;
      case DisplayState::WAKEABLE:
        // The idle screensaver covers the sheet: step aside while it runs
        // (still wanted, so a touch wake brings it back). A pending wake for
        // a new song follows on the next pass.
        if (visible_) return PopupAction::HIDE;
        if (wake_pending_) {
          wake_pending_ = false;
          waking_ = true;
          wake_requested_at_ = conditions.now_ms;
          return PopupAction::WAKE;
        }
        expire_wake_(conditions.now_ms);
        return PopupAction::NONE;
      case DisplayState::BUSY:
        expire_wake_(conditions.now_ms);
        return PopupAction::NONE;
      case DisplayState::READY:
        break;
    }
    // The display is active.
    wake_pending_ = false;
    waking_ = false;
    const bool blocked = conditions.other_modal || !conditions.grid_screen;
    if (visible_) {
      if (registered_) return PopupAction::NONE;
      // Another screen or modal took over: step aside and come back later.
      return blocked ? PopupAction::HIDE : PopupAction::REREGISTER;
    }
    if (blocked || conditions.touch_idle_ms < TOUCH_IDLE_BEFORE_SHOW_MS) return PopupAction::NONE;
    return PopupAction::SHOW;
  }

  bool accepts_press(uint32_t now_ms) const {
    return visible_ && elapsed_at_least(now_ms, shown_at_, PRESS_ARM_MS);
  }

  bool wanted() const { return wanted_; }
  bool visible() const { return visible_; }
  bool registered() const { return registered_; }
  bool waking() const { return waking_; }
  uint32_t trigger_generation() const { return trigger_generation_; }
  uint32_t triggered_at() const { return triggered_at_; }
  uint32_t shown_at() const { return shown_at_; }

 private:
  // A wake that did not make the display active in time is not retried; the
  // sheet stays wanted and the next song tries again.
  void expire_wake_(uint32_t now_ms) {
    if (waking_ && elapsed_at_least(now_ms, wake_requested_at_, WAKE_TIMEOUT_MS)) waking_ = false;
  }

  bool wanted_{false};
  bool visible_{false};
  bool registered_{false};
  bool wake_pending_{false};
  bool waking_{false};
  bool have_trigger_{false};
  uint32_t trigger_generation_{0};
  std::string trigger_content_;
  uint32_t triggered_at_{0};
  uint32_t shown_at_{0};
  uint32_t wake_requested_at_{0};
};

// ---------------------------------------------------------------------------
// Pure presentation helpers
// ---------------------------------------------------------------------------

// Position now, from the position sampled when the snapshot was sent.
inline uint32_t interpolated_position_ms(const Snapshot &snapshot, uint32_t now_ms) {
  double position = snapshot.position_ms;
  if (snapshot.state == PlaybackState::PLAYING && snapshot.playback_rate > 0.0f) {
    position += static_cast<double>(static_cast<uint32_t>(now_ms - snapshot.received_at_ms)) *
        static_cast<double>(snapshot.playback_rate);
  }
  if (position < 0.0) position = 0.0;
  if (snapshot.duration_ms > 0 && position > snapshot.duration_ms) position = snapshot.duration_ms;
  if (position > 86400000.0) position = 86400000.0;
  return static_cast<uint32_t>(position);
}

// 0..1000 for lv_bar.
inline int32_t progress_permille(uint32_t position_ms, uint32_t duration_ms) {
  if (duration_ms == 0) return 0;
  if (position_ms >= duration_ms) return 1000;
  return static_cast<int32_t>((static_cast<uint64_t>(position_ms) * 1000u) / duration_ms);
}

// m:ss, or h:mm:ss from one hour.
inline std::string format_track_time(uint32_t milliseconds) {
  const uint32_t total = milliseconds / 1000u;
  const uint32_t hours = total / 3600u;
  const uint32_t minutes = (total / 60u) % 60u;
  const uint32_t seconds = total % 60u;
  char buffer[16];
  if (hours > 0) {
    std::snprintf(buffer, sizeof(buffer), "%u:%02u:%02u", static_cast<unsigned>(hours),
                  static_cast<unsigned>(minutes), static_cast<unsigned>(seconds));
  } else {
    std::snprintf(buffer, sizeof(buffer), "%u:%02u", static_cast<unsigned>(total / 60u),
                  static_cast<unsigned>(seconds));
  }
  return buffer;
}

// Delay until the displayed second next changes (keeps a 1 Hz timer aligned).
inline uint32_t next_second_delay_ms(uint32_t position_ms) {
  const uint32_t into_second = position_ms % 1000u;
  return 1000u - into_second + 20u;
}

inline std::string join_artist_album(const std::string &artist, const std::string &album) {
  if (artist.empty()) return album;
  if (album.empty()) return artist;
  return artist + " \xC2\xB7 " + album;  // U+00B7 middle dot
}

inline std::string queue_row_text(const std::string &title, const std::string &artist) {
  if (artist.empty()) return title;
  if (title.empty()) return artist;
  return title + " \xE2\x80\x94 " + artist;  // U+2014 em dash
}

// Songs queued beyond the visible rows ("+N more"), 0 when nothing is hidden.
inline uint32_t up_next_hidden_count(const Snapshot &snapshot, size_t visible_rows) {
  const uint32_t listed = static_cast<uint32_t>(snapshot.up_next.size());
  const uint32_t total = snapshot.has_up_next_total && snapshot.up_next_total > listed
      ? snapshot.up_next_total : listed;
  return total > visible_rows ? total - static_cast<uint32_t>(visible_rows) : 0;
}

inline std::string up_next_more_label(uint32_t hidden) {
  return hidden ? "+" + std::to_string(hidden) + " more" : std::string{};
}

// Panel-to-computer action identifiers (action.invoke kind "action").
inline constexpr const char *ACTION_PLAY_PAUSE = "spotify.play_pause";
inline constexpr const char *ACTION_NEXT = "spotify.next";
inline constexpr const char *ACTION_PREVIOUS = "spotify.previous";

inline std::string like_action_id(uint32_t generation, bool like) {
  return std::string(like ? "spotify.like." : "spotify.unlike.") + std::to_string(generation);
}

inline std::string queue_action_id(uint32_t generation, size_t index) {
  return "spotify.queue." + std::to_string(generation) + "." + std::to_string(index);
}

// A tap shows its result at once; the next snapshot that agrees (or a timeout)
// ends the override, so a lost command never leaves a wrong icon behind.
struct OptimisticFlag {
  bool active{false};
  bool value{false};
  uint32_t generation{0};
  uint32_t until_ms{0};

  void set(bool new_value, uint32_t for_generation, uint32_t now_ms) {
    active = true;
    value = new_value;
    generation = for_generation;
    until_ms = now_ms + OPTIMISTIC_HOLD_MS;
  }

  // Resolves the shown value from the confirmed one.
  bool resolve(bool confirmed, uint32_t current_generation, uint32_t now_ms) {
    if (active && (generation != current_generation || confirmed == value ||
                   static_cast<int32_t>(now_ms - until_ms) >= 0)) {
      active = false;
    }
    return active ? value : confirmed;
  }
};

// ---------------------------------------------------------------------------
// Seek bar (the rebuilt sheet)
// ---------------------------------------------------------------------------

// The slider runs 0..SEEK_RANGE over the song.
inline constexpr int32_t SEEK_RANGE = 1000;
// A snapshot within this distance of where the knob was put agrees with it.
inline constexpr uint32_t SEEK_AGREE_MS = 1500;

inline uint32_t seek_position_ms(int32_t value, uint32_t duration_ms) {
  if (value <= 0 || duration_ms == 0) return 0;
  if (value >= SEEK_RANGE) return duration_ms;
  return static_cast<uint32_t>((static_cast<uint64_t>(value) * duration_ms) / SEEK_RANGE);
}

// The slider value for a finger at `x` on a bar that starts at `left` and is
// `width` pixels wide (touching beside the bar gives its end).
inline int32_t seek_value_at(int32_t x, int32_t left, int32_t width) {
  if (width <= 0 || x <= left) return 0;
  if (x >= left + width) return SEEK_RANGE;
  return static_cast<int32_t>((static_cast<int64_t>(x - left) * SEEK_RANGE + width / 2) / width);
}

inline std::string seek_action_id(uint32_t generation, uint32_t position_ms) {
  return "spotify.seek." + std::to_string(generation) + "." + std::to_string(position_ms);
}

// After a seek the knob stays where the finger left it (moving on while the
// song plays) until a snapshot reports a position that agrees, or the hold
// time passes: a lost command never leaves the knob in a wrong place.
struct OptimisticSeek {
  bool active{false};
  uint32_t target_ms{0};
  uint32_t generation{0};
  uint32_t set_at_ms{0};
  bool playing{false};
  float rate{1.0f};

  void set(uint32_t position_ms, uint32_t for_generation, bool is_playing, float playback_rate, uint32_t now_ms) {
    active = true;
    target_ms = position_ms;
    generation = for_generation;
    playing = is_playing;
    rate = playback_rate > 0.0f ? playback_rate : 1.0f;
    set_at_ms = now_ms;
  }

  // Time since the knob was put there. A clock reading taken a moment before
  // set() (callers sample the clock at different points of a loop pass) counts
  // as no time at all, not as 49 days.
  uint32_t held_ms(uint32_t now_ms) const {
    return static_cast<int32_t>(now_ms - set_at_ms) < 0 ? 0u : static_cast<uint32_t>(now_ms - set_at_ms);
  }

  // Where the knob is expected to be now.
  uint32_t expected_ms(uint32_t duration_ms, uint32_t now_ms) const {
    double position = target_ms;
    if (playing) position += static_cast<double>(held_ms(now_ms)) * static_cast<double>(rate);
    if (duration_ms > 0 && position > duration_ms) position = duration_ms;
    return static_cast<uint32_t>(position);
  }

  // The position to show, from the confirmed (interpolated) one.
  uint32_t resolve(uint32_t confirmed_ms, uint32_t current_generation, uint32_t duration_ms, uint32_t now_ms) {
    if (!active) return confirmed_ms;
    const uint32_t expected = expected_ms(duration_ms, now_ms);
    const uint32_t distance = confirmed_ms > expected ? confirmed_ms - expected : expected - confirmed_ms;
    if (generation != current_generation || distance <= SEEK_AGREE_MS || held_ms(now_ms) >= OPTIMISTIC_HOLD_MS) {
      active = false;
      return confirmed_ms;
    }
    return expected;
  }
};

// ---------------------------------------------------------------------------
// Which background the sheet shows
// ---------------------------------------------------------------------------

// The previous song's cover stays this long while nothing has arrived for the
// next one (the computer first has to fetch it), instead of flashing the
// placeholder between two covers ...
inline constexpr uint32_t COVER_WAIT_MS = 4000;
// ... and this long once the next cover is here and is being decoded (a
// 480 x 480 JPEG takes the panel two to four seconds).
inline constexpr uint32_t COVER_WAIT_INCOMING_MS = 10000;

struct CoverInputs {
  bool has_artwork{false};      // the snapshot says the song has a cover
  bool picture{false};          // the artwork slot holds a finished picture
  bool picture_matches{false};  // ... and it is this song's
  bool incoming{false};         // this song's cover is being received or decoded
  uint32_t since_song_ms{0};    // time since this song became the current one
};

// True for the cover, false for the placeholder background.
inline bool show_cover(const CoverInputs &inputs) {
  if (!inputs.picture || !inputs.has_artwork) return false;
  if (inputs.picture_matches) return true;
  return inputs.since_song_ms < (inputs.incoming ? COVER_WAIT_INCOMING_MS : COVER_WAIT_MS);
}

// ---------------------------------------------------------------------------
// The player's banner (owner's note 12)
// ---------------------------------------------------------------------------

// A tap on the cover hides the frosted panel (title, seek bar, controls) and
// the "Up next" button; the next tap brings them back. No animation (owner,
// 2026-12-05): BANNER_SLIDE_MS is 0, so a toggle lands in one step and only
// the panel's own rectangle is redrawn once. While hidden, only the back
// button and the song's title (bottom left) are on the cover.
inline constexpr uint32_t BANNER_SLIDE_MS = 0;
inline constexpr int BANNER_STEPS = 1;
// The title over the bare cover is white; black only where the cover under
// it is so light that white would be lost (average luma 0..255).
// The banner stays as the user left it (owner's note 14, 2026-12-05): no
// timer hides it. Hidden by a tap, it stays hidden when the song changes.
inline constexpr uint32_t HIDDEN_TITLE_BLACK_LUMA = 170;
inline bool hidden_title_black(uint32_t average_luma) { return average_luma >= HIDDEN_TITLE_BLACK_LUMA; }
// A press that moves further than this is a swipe, not a tap on the cover.
inline constexpr int32_t BANNER_TAP_SLOP = 24;

class BannerSlide {
 public:
  enum class Phase : uint8_t { SHOWN, HIDING, HIDDEN, SHOWING };

  Phase phase() const { return phase_; }
  bool at_rest() const { return phase_ == Phase::SHOWN || phase_ == Phase::HIDDEN; }
  // The panel is (going) away: the clean cover must be drawn under it.
  bool away() const { return phase_ != Phase::SHOWN; }

  // Starts the slide away (when shown or coming back) or back (when hidden or
  // going away).
  void toggle(uint32_t now_ms) {
    const uint32_t from = fraction_q8(now_ms);
    const bool hide = phase_ == Phase::SHOWN || phase_ == Phase::SHOWING;
    phase_ = hide ? Phase::HIDING : Phase::SHOWING;
    from_q8_ = from;
    started_ms_ = now_ms;
  }

  // Shown at once (the player's widgets went away, the song changed).
  void reset() {
    phase_ = Phase::SHOWN;
    from_q8_ = 0;
  }

  // How far the panel is down, 0 (shown) .. 256 (gone), on the step grid.
  // Ends the slide when its time is up.
  uint32_t fraction_q8(uint32_t now_ms) {
    switch (phase_) {
      case Phase::SHOWN: return 0;
      case Phase::HIDDEN: return 256;
      default: break;
    }
    const uint32_t target = phase_ == Phase::HIDING ? 256 : 0;
    const uint32_t elapsed = static_cast<int32_t>(now_ms - started_ms_) < 0 ? 0 : now_ms - started_ms_;
    // A slide that starts part of the way only takes its share of the time.
    const uint32_t span = from_q8_ > target ? from_q8_ - target : target - from_q8_;
    const uint32_t duration = (BANNER_SLIDE_MS * span + 255) / 256;
    if (BANNER_SLIDE_MS == 0 || duration == 0 || span == 0 || elapsed >= duration) {
      phase_ = target == 256 ? Phase::HIDDEN : Phase::SHOWN;
      from_q8_ = target;
      return target;
    }
    // The step this moment falls in (1..BANNER_STEPS), then ease-out (cubic).
    const uint32_t divisor = duration > 0 ? duration : 1;  // never 0 here; keeps the compiler quiet when the slide is off
    const uint32_t step = (elapsed * BANNER_STEPS) / divisor + 1;
    const uint32_t t = (step * 256) / BANNER_STEPS;           // 0..256
    const uint32_t rest = 256 - t;
    const uint32_t eased = 256 - (rest * rest * rest) / (256 * 256);
    const uint32_t moved = (span * eased) / 256;
    return target > from_q8_ ? from_q8_ + moved : from_q8_ - moved;
  }

  // Pixels down for a panel that leaves the screen after `distance` pixels.
  int32_t offset(uint32_t now_ms, int32_t distance) {
    return static_cast<int32_t>((static_cast<int64_t>(fraction_q8(now_ms)) * distance + 128) / 256);
  }

 private:
  Phase phase_{Phase::SHOWN};
  uint32_t from_q8_{0};
  uint32_t started_ms_{0};
};

// Whether a released press on the player counts as a tap on the cover: the
// finger did not move, and it is not on the panel while the panel is there.
inline bool banner_tap(int32_t press_x, int32_t press_y, int32_t release_x, int32_t release_y, bool panel_shown,
                       int32_t panel_x0, int32_t panel_y0, int32_t panel_x1, int32_t panel_y1) {
  const int32_t dx = release_x - press_x;
  const int32_t dy = release_y - press_y;
  if (dx > BANNER_TAP_SLOP || dx < -BANNER_TAP_SLOP || dy > BANNER_TAP_SLOP || dy < -BANNER_TAP_SLOP) return false;
  if (!panel_shown) return true;
  return !(press_x >= panel_x0 && press_x <= panel_x1 && press_y >= panel_y0 && press_y <= panel_y1);
}

}  // namespace espdesktop::now_playing
