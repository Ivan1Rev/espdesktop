// Host tests for the Spotify now-playing pop-up: show/hide/wake policy,
// presentation helpers, the shared state store and the artwork frame rules.

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "now_playing_policy.h"
#include "now_playing_state.h"
#include "../companion/now_playing_protocol.h"

using namespace espdesktop;
using namespace espdesktop::now_playing;
namespace protocol = esphome::companion::protocol;

static int failures = 0;

#define CHECK(condition)                                                        \
  do {                                                                          \
    if (!(condition)) {                                                         \
      std::cerr << __FILE__ << ":" << __LINE__ << ": " #condition "\n";         \
      ++failures;                                                               \
    }                                                                           \
  } while (false)

static Snapshot song(uint32_t generation, PlaybackState state, const std::string &content = {}) {
  Snapshot snapshot;
  snapshot.generation = generation;
  snapshot.state = state;
  snapshot.content_id = content.empty() ? "spotify:track:" + std::to_string(generation) : content;
  snapshot.title = "Song " + std::to_string(generation);
  snapshot.duration_ms = 200000;
  snapshot.playback_rate = state == PlaybackState::PLAYING ? 1.0f : 0.0f;
  return snapshot;
}

static PopupConditions ready(uint32_t now, uint32_t touch_idle = 60000) {
  PopupConditions conditions;
  conditions.now_ms = now;
  conditions.display = DisplayState::READY;
  conditions.touch_idle_ms = touch_idle;
  return conditions;
}

static PopupConditions display(uint32_t now, DisplayState state) {
  PopupConditions conditions = ready(now);
  conditions.display = state;
  return conditions;
}

static void show_now(PopupPolicy &policy, uint32_t now) {
  CHECK(policy.next(ready(now)) == PopupAction::SHOW);
  policy.presented(now);
}

static void test_triggers() {
  PopupPolicy policy;
  CHECK(!policy.observe(song(1, PlaybackState::PAUSED), 0));  // paused start: no pop-up
  CHECK(!policy.wanted());
  CHECK(policy.observe(song(1, PlaybackState::PLAYING), 10));  // playback starts
  CHECK(policy.wanted());
  CHECK(!policy.observe(song(1, PlaybackState::PLAYING), 20));  // liked/queue/seek updates
  CHECK(!policy.observe(song(1, PlaybackState::PAUSED), 30));   // pause keeps it
  CHECK(policy.wanted());
  CHECK(!policy.observe(song(1, PlaybackState::PLAYING), 40));  // resume does not re-trigger
  CHECK(policy.observe(song(2, PlaybackState::PLAYING), 50));   // next song
  CHECK(!policy.observe(song(3, PlaybackState::PAUSED), 60));   // changed while paused...
  CHECK(policy.observe(song(3, PlaybackState::PLAYING), 70));   // ...shows once it starts
  // A reconnecting Companion may renumber the same track: same URI, no pop-up.
  CHECK(!policy.observe(song(9, PlaybackState::PLAYING, "spotify:track:3"), 80));
  CHECK(policy.trigger_generation() == 9);
  // Unavailable hides and forgets the track, so the next start shows again.
  CHECK(!policy.observe(song(10, PlaybackState::UNAVAILABLE), 90));
  CHECK(!policy.wanted());
  CHECK(policy.observe(song(11, PlaybackState::PLAYING, "spotify:track:3"), 100));
}

static void test_show_guards() {
  PopupPolicy policy;
  policy.observe(song(1, PlaybackState::PLAYING), 0);
  CHECK(policy.next(ready(0, 200)) == PopupAction::NONE);    // finger recently on the screen
  CHECK(policy.next(ready(10, 1499)) == PopupAction::NONE);
  PopupConditions blocked = ready(20);
  blocked.other_modal = true;                                 // user has another modal open
  CHECK(policy.next(blocked) == PopupAction::NONE);
  blocked = ready(30);
  blocked.grid_screen = false;                                // setup/loading page
  CHECK(policy.next(blocked) == PopupAction::NONE);
  CHECK(policy.next(display(40, DisplayState::BUSY)) == PopupAction::NONE);
  CHECK(policy.next(ready(50, 1500)) == PopupAction::SHOW);
  policy.presented(50);
  CHECK(!policy.accepts_press(50));                           // 400 ms press guard
  CHECK(!policy.accepts_press(449));
  CHECK(policy.accepts_press(450));
  CHECK(policy.next(ready(60)) == PopupAction::NONE);
}

static void test_close_and_reappear() {
  PopupPolicy policy;
  policy.observe(song(1, PlaybackState::PLAYING), 0);
  show_now(policy, 0);
  policy.hidden();
  policy.user_closed();
  CHECK(policy.next(ready(1000)) == PopupAction::NONE);
  CHECK(!policy.observe(song(1, PlaybackState::PLAYING), 2000));
  CHECK(policy.next(ready(2000)) == PopupAction::NONE);       // stays closed for the same song
  CHECK(policy.observe(song(2, PlaybackState::PLAYING), 3000));
  CHECK(policy.next(ready(3000)) == PopupAction::SHOW);       // next song brings it back
}

static void test_navigation_does_not_close() {
  PopupPolicy policy;
  policy.observe(song(1, PlaybackState::PLAYING), 0);
  show_now(policy, 0);
  policy.system_closed();                                     // focus navigation force-closed modals
  CHECK(policy.visible());
  CHECK(policy.next(ready(16)) == PopupAction::REREGISTER);
  policy.reregistered();
  CHECK(policy.registered());
  // Another modal took over: step aside and return when it closes.
  policy.system_closed();
  PopupConditions blocked = ready(32);
  blocked.other_modal = true;
  CHECK(policy.next(blocked) == PopupAction::HIDE);
  policy.hidden();
  CHECK(policy.wanted());
  CHECK(policy.next(blocked) == PopupAction::NONE);
  CHECK(policy.next(ready(5000)) == PopupAction::SHOW);
}

static void test_screensaver_and_wake() {
  // Visible when the idle screensaver starts: step aside, but stay wanted
  // ("stays until X"), so a touch wake brings it back once touch is idle.
  PopupPolicy policy;
  policy.observe(song(1, PlaybackState::PLAYING), 0);
  show_now(policy, 0);
  policy.system_closed();                                     // the idle timer returns home
  CHECK(policy.next(display(100, DisplayState::WAKEABLE)) == PopupAction::HIDE);
  policy.hidden();
  CHECK(policy.wanted());
  CHECK(policy.next(display(150, DisplayState::WAKEABLE)) == PopupAction::NONE);  // no wake: same song
  CHECK(policy.next(ready(200, 50)) == PopupAction::NONE);    // the wake touch itself
  CHECK(policy.next(ready(1800, 1600)) == PopupAction::SHOW); // back after 1.5 s without touch
  policy.presented(1800);
  CHECK(policy.next(display(1900, DisplayState::WAKEABLE)) == PopupAction::HIDE);
  policy.hidden();
  // A new song during the clock screensaver wakes the display once.
  CHECK(policy.observe(song(2, PlaybackState::PLAYING), 3000));
  CHECK(policy.next(display(3000, DisplayState::WAKEABLE)) == PopupAction::WAKE);
  CHECK(policy.next(display(3020, DisplayState::WAKEABLE)) == PopupAction::NONE);
  CHECK(policy.next(display(3100, DisplayState::BUSY)) == PopupAction::NONE);
  CHECK(policy.next(ready(3300)) == PopupAction::SHOW);
  // A song that starts just as the screensaver takes over: hide, then wake.
  PopupPolicy racing;
  racing.observe(song(1, PlaybackState::PLAYING), 0);
  show_now(racing, 0);
  CHECK(racing.observe(song(2, PlaybackState::PLAYING), 500));
  CHECK(racing.next(display(500, DisplayState::WAKEABLE)) == PopupAction::HIDE);
  racing.hidden();
  CHECK(racing.next(display(516, DisplayState::WAKEABLE)) == PopupAction::WAKE);
  // A wake that never completes is not retried; the next display wake shows it.
  PopupPolicy stuck;
  stuck.observe(song(1, PlaybackState::PLAYING), 0);
  CHECK(stuck.next(display(0, DisplayState::WAKEABLE)) == PopupAction::WAKE);
  CHECK(stuck.next(display(WAKE_TIMEOUT_MS + 1, DisplayState::WAKEABLE)) == PopupAction::NONE);
  CHECK(!stuck.waking());
  CHECK(stuck.next(display(WAKE_TIMEOUT_MS + 100, DisplayState::WAKEABLE)) == PopupAction::NONE);
  CHECK(stuck.wanted());
  CHECK(stuck.next(ready(WAKE_TIMEOUT_MS + 5000)) == PopupAction::SHOW);
  // Night schedule, display off or manual sleep: never wake, not even later
  // when the night ends in the idle clock; a manual wake shows the song.
  PopupPolicy night;
  night.observe(song(1, PlaybackState::PLAYING), 0);
  CHECK(night.next(display(0, DisplayState::ASLEEP)) == PopupAction::NONE);
  CHECK(night.wanted());
  CHECK(night.next(display(60000, DisplayState::WAKEABLE)) == PopupAction::NONE);
  CHECK(night.next(ready(70000)) == PopupAction::SHOW);
  night.presented(70000);
  CHECK(night.next(display(80000, DisplayState::ASLEEP)) == PopupAction::HIDE);
  night.hidden();
  CHECK(night.wanted());
  // X while hidden by the screensaver is not possible, but X before it is final.
  night.next(ready(90000));
  night.presented(90000);
  night.hidden();
  night.user_closed();
  CHECK(night.next(display(91000, DisplayState::WAKEABLE)) == PopupAction::NONE);
  CHECK(night.next(ready(99000)) == PopupAction::NONE);
  // Unavailable while visible hides it.
  PopupPolicy gone;
  gone.observe(song(1, PlaybackState::PLAYING), 0);
  show_now(gone, 0);
  gone.observe(song(2, PlaybackState::UNAVAILABLE), 50);
  CHECK(gone.next(ready(60)) == PopupAction::HIDE);
}

static void test_display_classification() {
  using Source = DisplayRequestSource;
  CHECK(classify_display(DisplayMode::ACTIVE, std::nullopt, true) == DisplayState::READY);
  CHECK(classify_display(DisplayMode::ACTIVE, Source::USER_WAKE, false) == DisplayState::BUSY);
  CHECK(classify_display(DisplayMode::CLOCK, Source::IDLE_TIMER, false) == DisplayState::WAKEABLE);
  CHECK(classify_display(DisplayMode::DIMMED, Source::IDLE_TIMER, false) == DisplayState::WAKEABLE);
  CHECK(classify_display(DisplayMode::CLOCK, Source::PRESENCE_SENSOR, false) == DisplayState::WAKEABLE);
  CHECK(classify_display(DisplayMode::DISPLAY_OFF, Source::IDLE_TIMER, false) == DisplayState::ASLEEP);
  CHECK(classify_display(DisplayMode::CLOCK, Source::SCREEN_SCHEDULE, false) == DisplayState::ASLEEP);
  CHECK(classify_display(DisplayMode::DISPLAY_OFF, Source::SCREEN_SCHEDULE, false) == DisplayState::ASLEEP);
  CHECK(classify_display(DisplayMode::CLOCK, Source::MANUAL_SLEEP, false) == DisplayState::ASLEEP);
  CHECK(classify_display(DisplayMode::DISPLAY_OFF, Source::REMOTE_DISPLAY_POWER, false) == DisplayState::ASLEEP);
  CHECK(classify_display(DisplayMode::DISPLAY_OFF, Source::MAC_DISPLAY_SLEEP, false) == DisplayState::ASLEEP);
  // "Always on" night modes leave the idle clock to the idle timer: the
  // panel's own night test still forbids the wake.
  CHECK(classify_display(DisplayMode::CLOCK, Source::IDLE_TIMER, false, true) == DisplayState::ASLEEP);
  CHECK(classify_display(DisplayMode::DIMMED, Source::IDLE_TIMER, false, true) == DisplayState::ASLEEP);
  CHECK(classify_display(DisplayMode::ACTIVE, Source::IDLE_TIMER, true, true) == DisplayState::READY);
  // The real controller: the idle timer's clock request is wakeable.
  DisplayModeController controller;
  controller.request(Source::IDLE_TIMER, DisplayMode::CLOCK);
  auto transition = controller.resolve();
  CHECK(classify_display(transition.target_mode, transition.winning_source, false) == DisplayState::WAKEABLE);
  controller.request(Source::SCREEN_SCHEDULE, DisplayMode::CLOCK);
  transition = controller.resolve();
  CHECK(classify_display(transition.target_mode, transition.winning_source, false) == DisplayState::ASLEEP);
}

static void test_presentation_helpers() {
  CHECK(format_track_time(0) == "0:00");
  CHECK(format_track_time(59999) == "0:59");
  CHECK(format_track_time(61000) == "1:01");
  CHECK(format_track_time(599000) == "9:59");
  CHECK(format_track_time(3599999) == "59:59");
  CHECK(format_track_time(3600000) == "1:00:00");
  CHECK(format_track_time(3723000) == "1:02:03");
  CHECK(progress_permille(0, 0) == 0);
  CHECK(progress_permille(50, 100) == 500);
  CHECK(progress_permille(150, 100) == 1000);
  CHECK(next_second_delay_ms(1250) == 770);

  Snapshot playing = song(1, PlaybackState::PLAYING);
  playing.position_ms = 10000;
  playing.received_at_ms = 1000;
  CHECK(interpolated_position_ms(playing, 3500) == 12500);
  CHECK(interpolated_position_ms(playing, 1000 + 500000) == 200000);  // clamped to duration
  Snapshot paused = playing;
  paused.state = PlaybackState::PAUSED;
  CHECK(interpolated_position_ms(paused, 9000) == 10000);
  Snapshot wrapped = playing;
  wrapped.received_at_ms = 0xFFFFFF00u;
  CHECK(interpolated_position_ms(wrapped, 0x00000100u) == 10512);   // millis() wrap

  CHECK(join_artist_album("Artist", "Album") == "Artist \xC2\xB7 Album");
  CHECK(join_artist_album("", "Album") == "Album");
  CHECK(join_artist_album("Artist", "") == "Artist");
  CHECK(queue_row_text("Song", "Artist") == "Song \xE2\x80\x94 Artist");
  CHECK(queue_row_text("Song", "") == "Song");

  Snapshot queue = song(1, PlaybackState::PLAYING);
  queue.up_next.resize(10);
  CHECK(up_next_hidden_count(queue, 8) == 2);
  queue.has_up_next_total = true;
  queue.up_next_total = 42;
  CHECK(up_next_hidden_count(queue, 8) == 34);
  CHECK(up_next_more_label(34) == "+34 more");
  CHECK(up_next_more_label(0).empty());
  queue.up_next.resize(3);
  queue.up_next_total = 3;
  CHECK(up_next_hidden_count(queue, 3) == 0);

  CHECK(like_action_id(7, true) == "spotify.like.7");
  CHECK(like_action_id(7, false) == "spotify.unlike.7");
  CHECK(queue_action_id(7, 3) == "spotify.queue.7.3");
  CHECK(std::string(ACTION_PLAY_PAUSE) == "spotify.play_pause");
  CHECK(std::string(ACTION_NEXT) == "spotify.next");
  CHECK(std::string(ACTION_PREVIOUS) == "spotify.previous");
  CHECK(std::strlen("spotify.queue.4294967295.9") <= 96);  // action.invoke actionId limit

  OptimisticFlag liked;
  liked.set(true, 7, 1000);
  CHECK(liked.resolve(false, 7, 1100) == true);   // waiting for confirmation
  CHECK(liked.resolve(true, 7, 1200) == true);    // confirmed
  CHECK(!liked.active);
  liked.set(true, 7, 2000);
  CHECK(liked.resolve(false, 7, 2000 + OPTIMISTIC_HOLD_MS) == false);  // lost command reverts
  liked.set(true, 7, 3000);
  CHECK(liked.resolve(false, 8, 3100) == false);  // song changed
}

static int released = 0;
static void count_release(uint8_t *data, size_t) {
  ++released;
  delete[] data;
}

static void test_seek() {
  CHECK(seek_action_id(7, 0) == "spotify.seek.7.0");
  CHECK(seek_action_id(4294967295u, 86400000u) == "spotify.seek.4294967295.86400000");

  CHECK(seek_position_ms(0, 200000) == 0);
  CHECK(seek_position_ms(-5, 200000) == 0);
  CHECK(seek_position_ms(500, 200000) == 100000);
  CHECK(seek_position_ms(750, 224000) == 168000);
  CHECK(seek_position_ms(SEEK_RANGE, 200000) == 200000);
  CHECK(seek_position_ms(SEEK_RANGE + 50, 200000) == 200000);
  CHECK(seek_position_ms(500, 0) == 0);
  CHECK(seek_position_ms(999, 86400000u) == 86313600u);  // no overflow on a day-long item

  // A bar from x = 33, 414 pixels wide.
  CHECK(seek_value_at(33, 33, 414) == 0);
  CHECK(seek_value_at(10, 33, 414) == 0);
  CHECK(seek_value_at(240, 33, 414) == 500);
  CHECK(seek_value_at(447, 33, 414) == SEEK_RANGE);
  CHECK(seek_value_at(470, 33, 414) == SEEK_RANGE);
  CHECK(seek_value_at(100, 33, 0) == 0);
  // The slider value and the bar value agree with the progress shown.
  CHECK(progress_permille(seek_position_ms(750, 224000), 224000) == 750);

  // The knob stays where it was put, moving on while the song plays.
  OptimisticSeek seek;
  CHECK(seek.resolve(30000, 5, 200000, 1000) == 30000);  // nothing pending
  seek.set(150000, 5, true, 1.0f, 1000);
  CHECK(seek.active);
  CHECK(seek.resolve(31000, 5, 200000, 2000) == 151000);  // the old position is ignored
  CHECK(seek.active);
  // A snapshot near the target ends the hold.
  CHECK(seek.resolve(152300, 5, 200000, 3000) == 152300);
  CHECK(!seek.active);

  // Nothing agrees: back to the confirmed position after the hold time.
  seek.set(150000, 5, true, 1.0f, 1000);
  CHECK(seek.resolve(33000, 5, 200000, 1000 + OPTIMISTIC_HOLD_MS - 1) == 150000 + OPTIMISTIC_HOLD_MS - 1);
  CHECK(seek.resolve(34000, 5, 200000, 1000 + OPTIMISTIC_HOLD_MS) == 34000);
  CHECK(!seek.active);

  // Another song ends it at once.
  seek.set(150000, 5, true, 1.0f, 1000);
  CHECK(seek.resolve(200, 6, 180000, 1200) == 200);
  CHECK(!seek.active);

  // Paused: the knob does not move on. Never past the end.
  seek.set(60000, 5, false, 0.0f, 1000);
  CHECK(seek.resolve(10000, 5, 200000, 3000) == 60000);
  seek.set(199500, 5, true, 1.0f, 1000);
  CHECK(seek.resolve(10000, 5, 200000, 3000) == 200000);
  // A faster playback rate (podcasts).
  seek.set(10000, 5, true, 2.0f, 1000);
  CHECK(seek.resolve(90000, 5, 200000, 2000) == 12000);
  // Backwards seeks work the same, across a millis() wrap too.
  seek.set(5000, 5, true, 1.0f, 0xFFFFFF00u);
  CHECK(seek.resolve(150000, 5, 200000, 0x00000100u) == 5512);
  CHECK(seek.resolve(5600, 5, 200000, 0x00000200u) == 5600);
  CHECK(!seek.active);
  // A clock sampled just before the seek was set does not end the hold or
  // move the knob.
  seek.set(90000, 5, true, 1.0f, 5000);
  CHECK(seek.resolve(20000, 5, 200000, 4997) == 90000);
  CHECK(seek.active);
  CHECK(seek.resolve(20000, 5, 200000, 5001) == 90001);
}

static void test_cover_choice() {
  CoverInputs inputs;
  CHECK(!show_cover(inputs));  // nothing at all
  inputs.has_artwork = true;
  CHECK(!show_cover(inputs));  // no picture yet: placeholder
  inputs.picture = true;
  inputs.picture_matches = true;
  inputs.since_song_ms = 999999;
  CHECK(show_cover(inputs));   // this song's cover, for as long as it plays
  // The song has no cover: the previous one goes at once.
  inputs.has_artwork = false;
  CHECK(!show_cover(inputs));
  // The previous song's cover bridges the gap to the next one.
  inputs.has_artwork = true;
  inputs.picture_matches = false;
  inputs.since_song_ms = 0;
  CHECK(show_cover(inputs));
  inputs.since_song_ms = COVER_WAIT_MS - 1;
  CHECK(show_cover(inputs));
  inputs.since_song_ms = COVER_WAIT_MS;
  CHECK(!show_cover(inputs));  // nothing arrived: stop showing the wrong cover
  // While the next cover is on its way the old one waits longer.
  inputs.incoming = true;
  CHECK(show_cover(inputs));
  inputs.since_song_ms = COVER_WAIT_INCOMING_MS;
  CHECK(!show_cover(inputs));
  // The waits cover what the panel really needs: the computer answers a
  // missing-cover request after ARTWORK_REQUEST_DELAY_MS, and decoding a
  // full-screen cover takes a few seconds.
  CHECK(COVER_WAIT_MS >= ARTWORK_REQUEST_DELAY_MS);
  CHECK(COVER_WAIT_INCOMING_MS >= COVER_WAIT_MS + 5000);
}

static void test_store() {
  Store store;
  CHECK(!store.consume_dirty());
  Snapshot first = song(3, PlaybackState::PLAYING);
  store.set(first);
  CHECK(store.consume_dirty());
  CHECK(!store.consume_dirty());
  const Snapshot read = store.snapshot();
  CHECK(read.generation == 3);
  CHECK(read.revision != 0);
  store.set(first);
  CHECK(store.snapshot().revision != read.revision);   // every set is a new revision

  released = 0;
  store.offer_artwork(3, "aa", new uint8_t[16], 16, count_release);
  CHECK(store.artwork_pending());
  store.offer_artwork(3, "bb", new uint8_t[16], 16, count_release);  // replaces, releases the first
  CHECK(released == 1);
  PendingArtwork taken = store.take_artwork();
  CHECK(taken && taken.sha256 == "bb" && taken.size == 16);
  CHECK(!store.artwork_pending());
  taken.release();
  CHECK(released == 2);
  store.offer_artwork(4, "cc", new uint8_t[8], 8, count_release);
  CHECK(store.mark_unavailable());                      // grace expiry also drops pending art
  CHECK(released == 3);
  CHECK(store.snapshot().state == PlaybackState::UNAVAILABLE);
  CHECK(!store.mark_unavailable());

  uint32_t requested = 0;
  CHECK(!store.request_artwork(5));
  store.set_artwork_requester([&requested](uint32_t generation) { requested = generation; });
  CHECK(store.request_artwork(5));
  CHECK(requested == 5);
  CHECK(!store.request_artwork(0));
}

static std::vector<uint8_t> artwork_frame(uint32_t generation, uint32_t offset, size_t payload,
                                          const char *magic = "ARTW") {
  std::vector<uint8_t> frame(12 + payload, 0x5a);
  std::memcpy(frame.data(), magic, 4);
  for (int i = 0; i < 4; ++i) {
    frame[4 + i] = static_cast<uint8_t>(generation >> (24 - 8 * i));
    frame[8 + i] = static_cast<uint8_t>(offset >> (24 - 8 * i));
  }
  return frame;
}

static void test_artwork_protocol() {
  CHECK(protocol::MAX_ARTWORK_FRAME_BYTES == 12 + COMPANION_ARTWORK_CHUNK_BYTES);
  CHECK(protocol::MAX_BINARY_FRAME_BYTES == 12300);   // 'ARTW' + generation + offset + 12288
  CHECK(protocol::MAX_APP_ICON_FRAME_BYTES == 4108);  // stock app-icon frame limit

  const auto frame = artwork_frame(0x01020304u, 12288, 100);
  protocol::ArtworkFrame parsed;
  CHECK(protocol::binary_frame_kind(frame.data(), frame.size()) == protocol::BinaryFrameKind::ARTWORK);
  CHECK(protocol::parse_artwork_frame(frame.data(), frame.size(), parsed));
  CHECK(parsed.generation == 0x01020304u);
  CHECK(parsed.offset == 12288);
  CHECK(parsed.payload_size == 100);
  CHECK(parsed.payload == frame.data() + 12);

  const auto icon = artwork_frame(1, 0, 10, "ICON");
  CHECK(protocol::binary_frame_kind(icon.data(), icon.size()) == protocol::BinaryFrameKind::APP_ICON);
  CHECK(!protocol::parse_artwork_frame(icon.data(), icon.size(), parsed));
  const auto unknown = artwork_frame(1, 0, 10, "UED1");
  CHECK(protocol::binary_frame_kind(unknown.data(), unknown.size()) == protocol::BinaryFrameKind::UNKNOWN);
  const auto empty = artwork_frame(1, 0, 0);
  CHECK(!protocol::parse_artwork_frame(empty.data(), empty.size(), parsed));      // no payload
  const auto zero_generation = artwork_frame(0, 0, 10);
  CHECK(!protocol::parse_artwork_frame(zero_generation.data(), zero_generation.size(), parsed));
  const auto largest = artwork_frame(1, 0, COMPANION_ARTWORK_CHUNK_BYTES);
  CHECK(protocol::parse_artwork_frame(largest.data(), largest.size(), parsed));
  const auto oversized = artwork_frame(1, 0, COMPANION_ARTWORK_CHUNK_BYTES + 1);
  CHECK(!protocol::parse_artwork_frame(oversized.data(), oversized.size(), parsed));
  CHECK(protocol::binary_frame_kind(frame.data(), 3) == protocol::BinaryFrameKind::UNKNOWN);

  // Stop-and-wait chunk rules (pre-#350).
  CHECK(protocol::artwork_chunk_valid(true, 7, 7, 0, 0, 100, 300));
  CHECK(!protocol::artwork_chunk_valid(true, 7, 7, 100, 0, 100, 300));  // skipped ahead
  CHECK(!protocol::artwork_chunk_valid(true, 6, 7, 0, 0, 100, 300));    // stale generation
  CHECK(!protocol::artwork_chunk_valid(true, 7, 7, 200, 200, 101, 300)); // overruns the length
  CHECK(protocol::artwork_begin_valid(true, 7, 7, true, 20000, true, true));
  CHECK(!protocol::artwork_begin_valid(true, 7, 8, true, 20000, true, true));   // replaced song
  CHECK(!protocol::artwork_begin_valid(true, 7, 7, false, 20000, true, true));  // no artwork expected
  CHECK(!protocol::artwork_begin_valid(true, 7, 7, true, 11, true, true));
  CHECK(!protocol::artwork_begin_valid(true, 7, 7, true, COMPANION_MAXIMUM_ARTWORK_BYTES + 1, true, true));
  const uint8_t jpeg[] = {0xff, 0xd8, 0x00, 0x00, 0xff, 0xd9};
  const uint8_t truncated[] = {0xff, 0xd8, 0x00, 0x00, 0x00, 0x00};
  CHECK(protocol::jpeg_signature_valid(jpeg, sizeof(jpeg)));
  CHECK(!protocol::jpeg_signature_valid(truncated, sizeof(truncated)));
}

static void test_banner_slide() {
  BannerSlide slide;
  CHECK(slide.phase() == BannerSlide::Phase::SHOWN);
  CHECK(slide.offset(1000, 220) == 0);
  // Away: at once, no animation (BANNER_SLIDE_MS is 0).
  CHECK(BANNER_SLIDE_MS == 0);
  slide.toggle(1000);
  CHECK(slide.away());
  CHECK(slide.offset(1000, 220) == 220);
  CHECK(slide.phase() == BannerSlide::Phase::HIDDEN);
  CHECK(slide.at_rest());
  CHECK(slide.offset(5000, 220) == 220);
  // Back: at once too.
  slide.toggle(6000);
  CHECK(slide.offset(6000, 220) == 0);
  CHECK(slide.phase() == BannerSlide::Phase::SHOWN);
  CHECK(!slide.away());
  CHECK(slide.at_rest());
  // The title over the bare cover: white unless the cover is very light.
  CHECK(!hidden_title_black(0));
  CHECK(!hidden_title_black(HIDDEN_TITLE_BLACK_LUMA - 1));
  CHECK(hidden_title_black(HIDDEN_TITLE_BLACK_LUMA));
  CHECK(hidden_title_black(255));
  // Reset: shown at once, whatever it was doing.
  slide.toggle(12000);
  slide.offset(12000 + 50, 220);
  slide.reset();
  CHECK(slide.phase() == BannerSlide::Phase::SHOWN);
  CHECK(slide.offset(12000 + 60, 220) == 0);
  // A clock that goes backwards counts as no time.
  slide.toggle(20000);
  CHECK(slide.offset(19990, 220) >= 0);

  // Taps: on the cover (not on the panel while it is there), not a swipe.
  CHECK(banner_tap(240, 150, 242, 152, true, 12, 260, 467, 467));
  CHECK(!banner_tap(240, 300, 240, 300, true, 12, 260, 467, 467));   // on the panel
  CHECK(banner_tap(240, 300, 240, 300, false, 12, 260, 467, 467));   // panel away: anywhere
  CHECK(!banner_tap(20, 200, 200, 210, true, 12, 260, 467, 467));    // a swipe (the left-edge back gesture)
  CHECK(!banner_tap(240, 100, 240, 160, false, 12, 260, 467, 467));  // a vertical drag
}

// Phase N15: the optional `controls` list of now_playing.
static void test_controls() {
  using namespace espdesktop::now_playing;
  Snapshot snapshot;
  CHECK(snapshot.controls == ALL_CONTROLS);  // absent: every control
  CHECK(offers(snapshot, CONTROL_LIKE) && offers(snapshot, CONTROL_QUEUE));
  snapshot.controls = 0;
  for (const char *name : {"play_pause", "next", "previous", "seek", "lyrics"}) snapshot.controls |= control_bit(name);
  CHECK(offers(snapshot, CONTROL_SEEK) && offers(snapshot, CONTROL_LYRICS));
  CHECK(!offers(snapshot, CONTROL_LIKE) && !offers(snapshot, CONTROL_QUEUE) && !offers(snapshot, CONTROL_SHUFFLE));
  CHECK(control_bit("shuffle") == CONTROL_SHUFFLE && control_bit("bogus") == 0 && control_bit("") == 0);
}

int main() {
  test_controls();
  test_triggers();
  test_show_guards();
  test_close_and_reappear();
  test_navigation_does_not_close();
  test_screensaver_and_wake();
  test_display_classification();
  test_presentation_helpers();
  test_seek();
  test_cover_choice();
  test_store();
  test_artwork_protocol();
  test_banner_slide();
  if (failures) {
    std::cerr << failures << " now-playing pop-up check(s) failed\n";
    return 1;
  }
  std::cout << "Now-playing pop-up policy, store and artwork framing tests passed\n";
  return 0;
}
