# Spotify pop-up fork (Guition ESP32-S3-4848S040)

Part of the ESP Desktop V2 fork (branch `v2`, based on tag `v1.6.2`). The panel shows the song the computer's Spotify plays in a
full-screen "now playing" sheet: the cover as the whole background with a
frosted-glass panel, title, artist and album, a seek bar that seeks,
lyrics / previous / play-pause / next / like, and an "Up next" view.
The Linux companion feeds it over the existing Companion WebSocket (protocol
v4, capability version 24: only optional fields were added, no new message
types).

**Reworked in V2 phase P4 (2026-12-03).** The first version (a hand-built
sheet in `now_playing_popup.cpp` that opened on every new song) was replaced by
two sheets of the sheet framework, `now_playing` and `now_playing_queue`, in
`components/espdesktop/sheets/now_playing_sheet.cpp`. What is different:
it opens only when asked (an app card with option `app_sheet=now_playing`, the
debug endpoint, later a widget) unless the panel setting
`now_playing_auto_open` is on; the cover is 480 x 480 and fills the screen; the
glass panel is painted into the cover once after decoding
(`sheets/now_playing_art.h`); the progress bar is a seek bar
(`spotify.seek.<generation>.<ms>`); the clock bar can show a note while a song
plays (`screen_clock_bar_now_playing`). The sections below are kept up to date.

## What changed

| File | Change |
| --- | --- |
| `product/v2/companion_capabilities.json` | Optional fields appended (below). Regenerated with `python3 scripts/build.py companion`: `components/espdesktop/companion_protocol_generated.h`, `macos/.../CompanionProtocol.generated.swift`, `product/generated/companion_compatibility.json`. |
| `compatibility/fixtures/companion_protocol_v4.json` | Valid and invalid fixtures for the new fields. |
| `components/companion/companion.{h,cpp}` | now_playing and pushed artwork restored from pre-#350 (`3c1595693^`), binary frames dispatched by magic (`ARTW` / `ICON`), binary cap raised to 12 300 bytes, `features` + `artworkSide` appended to `auth.accepted`, artwork state reset on disconnect with a 5 s grace period. All of it only when `ESPDESKTOP_NOW_PLAYING_POPUP` is defined; without it the stock behaviour (decline artwork) is kept. |
| `components/companion/now_playing_protocol.h` | Frame layout and transfer validity rules (pure C++, host tested). |
| `components/artwork_image/artwork_image.{h,cpp}` | `load_owned_buffer()`: adopts a complete JPEG and decodes it in slices from `loop()`, like the S3 background transfer. `set_post_process()` (P4): an optional hook that works on the decoded picture, in slices, before it is shown. |
| `components/espdesktop/now_playing_state.h` | Store shared by the Companion (writer, through `defer()`) and the pop-up (reader); own dirty flag. |
| `components/espdesktop/now_playing_policy.h` | New-song test, text helpers, seek and cover-choice rules (pure C++, host tested). |
| `components/espdesktop/now_playing_popup.{h,cpp}` | The public entry points (`popup_bind`, `popup_loop`, `playing`, `cover_summary`) and the do-nothing versions for builds without the feature. |
| `components/espdesktop/sheets/now_playing_sheet.{h,cpp}` | The two sheets and the service behind them (P4). |
| `components/espdesktop/sheets/now_playing_art.h` | Thumbnail, average colour and the frosted panel painted into the cover (pure C++, host tested). |
| `components/espdesktop/control_modal_service.h`, `button_grid_modal.h` | `ControlModalKind::NOW_PLAYING` (unused since P4: the sheets register as `SHEET`). |
| `components/espdesktop/espdesktop_app.cpp` | Calls `now_playing::popup_loop()` from `EspDesktopApp::loop`. |
| `common/device/now_playing_popup.yaml` | Build flag, 4-glyph transport font `font_icon_popup`, the 480x480 RGB565 artwork slot, the clock-bar now-playing icon, boot bindings (font, artwork, auto-open setting, clock-bar refresh). Needs `common/device/sheets.yaml`. |
| `builds/guition-esp32-s3-4848s040.factory.yaml`, `builds/spotify-popup.yaml` | Factory YAML + the now-playing and sheets packages + fork manifest slug + local `external_components` (the second one for development, with the debug remote as a commented-out opt-in). |
| `tests/firmware/now_playing_popup_test.cpp`, `now_playing_art_test.cpp`, `now_playing_wiring_test.py`, `artwork_post_process_test.py`, `companion_protocol_test.cpp`, `CMakeLists.txt` | Host tests. |

## Protocol additions (all optional)

`auth.accepted` (panel to computer), sent by this firmware:

| Field | Type | Sent value |
| --- | --- | --- |
| `features` | array (max 16) of string 1..32 bytes | `["now_playing_popup"]` |
| `artworkSide` | integer 64..480 | `480` (220 before P4) |

The companion sends `now_playing` and artwork only when `features` contains
`now_playing_popup`, so stock panels are unaffected. The Linux companion's
validator ignores fields it does not know, so a stock companion accepts this
`auth.accepted` unchanged.

`now_playing` (computer to panel), new fields:

| Field | Type | Meaning |
| --- | --- | --- |
| `liked` | boolean | Song is in Liked Songs. **Omit it when unknown** (ads, local files, playerctl fallback); `null` is invalid. Omitted: the heart is drawn muted and ignores taps. |
| `upNext` | array, max 10, of `{id: string 1..32 B, title: string 0..128 B, artist: string 0..128 B, durationMs?: number 0..86400000}` | Queue after the current song. The panel shows the first 8. |
| `upNextTotal` | integer 0..100000 | Total queued songs, for "+N more" (the panel uses the larger of this and the list length). |

Existing fields keep their meaning. `generation` changes only when the track
URI (`contentIdentifier`) changes or playback becomes unavailable; the panel
drops a `now_playing` whose generation is lower than the last one of the
session. `positionMs` is the position when the message is sent; the panel
interpolates with `playbackRate` (1 playing, 0 paused). String limits are UTF-8
bytes. All strings are limited to 256 bytes (`title`, `artist`, `album`, ...).

Text frames stay limited to 16 384 bytes. The largest legal `now_playing`
(every text field full, 10 up-next rows, every byte a quote or backslash) is
9 833 bytes (`companion_protocol_test`). Control characters are escaped to six
bytes each, so the companion must strip them (and should drop up-next rows
from the end if a message would still not fit). A text frame over the limit
closes the session.

## Album art transfer

Pre-#350 flow, unchanged messages, stop-and-wait:

1. Computer: `now_playing` with `hasArtwork: true` (and `artworkSHA256`).
2. Computer: `artwork.begin {generation, byteLength 12..262144, sha256 (hex), mimeType "image/jpeg"}`.
   The panel refuses with `artwork.abort {generation}` when the generation is not
   the current one, `hasArtwork` was false, the length is out of range, or no
   PSRAM is free.
3. Panel: `artwork.ack {generation, nextOffset: 0}`.
4. Computer: one binary frame at `nextOffset`; the panel copies it and answers
   `artwork.ack {generation, nextOffset}`. Repeat. Never send the next frame
   before its ack.
5. After the ack with `nextOffset == byteLength`, computer: `artwork.end {generation}`.
   The panel checks the byte count, the JPEG SOI/EOI markers and the SHA-256,
   then decodes. A failure answers `artwork.abort`.

`artwork.abort {generation}` from the computer cancels the transfer. The
panel sends `artwork.request {generation}` (at most once per song) when the
current song says `hasArtwork` but no picture arrived within 4 s; the computer
then sends the artwork again. A new generation, a now_playing without
artwork, or a disconnect discards a running transfer.

The JPEG should be baseline, `artworkSide` x `artworkSide` (480 x 480), at
most 262 144 bytes (pure noise at 480 x 480 and quality 85 is about 175 KB).
The panel decodes it to RGB565, 480 x 480, COVER, paints the glass panel into
it and shows it 1:1. App-icon and artwork transfers must never overlap.

### Binary artwork frame (exact layout)

All integers are big-endian. The only change from pre-#350 is the 4-byte magic.

| Offset | Size | Content |
| --- | --- | --- |
| 0 | 4 | ASCII `ARTW` (`0x41 0x52 0x54 0x57`) |
| 4 | 4 | `generation` (u32, the transfer's now_playing generation, not 0) |
| 8 | 4 | byte offset (u32, must equal the last `artwork.ack` `nextOffset`) |
| 12 | 1..12 288 | JPEG bytes (`artworkChunkBytes` = 12 288) |

Frame size 13..12 300 bytes. Larger binary frames close the session. Frames
starting with `ICON` stay app-icon frames (unchanged layout:
`ICON`, u32 generation, u32 offset, 1..4096 bytes). A chunk for an unknown or
replaced generation is answered with `artwork.abort` for that generation; a
wrong offset or malformed frame cancels the transfer and sends
`artwork.abort`.

## Button actions (panel to computer)

`action.invoke` with `kind: "action"`, a request id `sp-<n>`, and `actionId`:

| actionId | When |
| --- | --- |
| `spotify.play_pause` | play/pause button |
| `spotify.next` / `spotify.previous` | skip buttons |
| `spotify.like.<generation>` / `spotify.unlike.<generation>` | heart; the generation the user saw |
| `spotify.queue.<generation>.<index>` | up-next row; `index` is the 0-based row in that generation's `upNext` |
| `spotify.seek.<generation>.<milliseconds>` | seek bar released (P4); whole milliseconds from the start, 0..duration, only for the generation on screen |

| `spotify.lyrics.<generation>` | lyrics view opened, or the song changed while it is open (P5) |

Longest id: `spotify.seek.4294967295.86400000` (32 of the 96 allowed bytes).

## Lyrics (V2 phase P5)

The panel also lists `now_playing_lyrics` in `auth.accepted.features`. After
`spotify.lyrics.<generation>` the computer sends one or more
`now_playing.lyrics` frames (declared in `product/v2/companion_capabilities.json`):
`{generation, state: ok|none|loading|unsupported, synced, total (0..400),
offset (0..400), lines: [{t?: ms, text: 0..96 bytes}] (max 64)}`; frames of one
song arrive in order, `offset` = index of the first line. The panel keeps only
the song it asked for (`components/espdesktop/now_playing_lyrics.h`, PSRAM,
at most 400 lines / 38,800 bytes, freed when the view closes or the song
changes). View: sheet `now_playing_lyrics` (lyrics button of the player).
Player banner (owner's note 12): a tap on the cover slides the glass panel
away and back; see the P5 entry of the V2 build spec.
A computer that does not know `spotify.seek` answers `not_allowed` or
`not_found`; the knob then goes back by itself.
Buttons work while the computer is locked: the sheet sits above the "Locked"
overlay (the companion must then accept `spotify.*` while locked).

## Behaviour

- **Opens when asked:** an app card whose option `app_sheet` is `now_playing`
  (the tap still sends the app's action to the computer and, for this tap,
  does not open the app's shortcut page), the debug endpoint
  (`POST /api/v1/debug/sheet` with `{"open":"now_playing"}`, debug builds only),
  the Spotify widget card: all through
  `espdesktop::sheets::open_by_name("now_playing")`. It works while nothing
  plays ("Nothing playing").
- **Panel setting `now_playing_auto_open`** (off by default; editor: Settings,
  Spotify): on, a new song or a song change while playing also opens it, as
  the first version did. The sheet host then wakes the idle clock / dim
  screensaver for it, never the night schedule, a display that is off or a
  manual sleep, and waits until the touch screen has been idle for 1.5 s. A
  sheet opened this way closes again when playback becomes unavailable.
- **Stays until closed** (chevron top-left, or a swipe right from the left
  edge). While the display is not active or a stock modal owns the screen it
  steps aside and comes back afterwards; navigation that force-closes modals
  does not dismiss it. All of this is the sheet framework's
  (`sheets/sheet_logic.h`).
- **Layout (mock-up 03, 480 x 480, covers the clock bar):** the cover is the
  background. A glass panel (x 12..467, y 260..467, radius 28) holds the title
  (one line, ellipsis), "Artist · Album", the seek bar with elapsed left and
  total right (`m:ss`, `h:mm:ss` from one hour, `-:--` when unknown) and five
  round controls: lyrics (drawn, switched off until phase P5), previous,
  play / pause (largest, solid white), next, like (green when liked, dimmed and
  inert when the computer does not know). Top row: close left, "Up next"
  right, both dark discs so they read on any cover.
- **Frosted panel without blending:** after the JPEG is decoded the artwork
  slot calls the sheet's post-process hook: a 120 x 120 thumbnail and the
  average colour of the clean cover, then the panel area is replaced by a
  blurred (about 22 px), richer (saturation 1.5), darkened (50 % towards
  `#121218`, bright areas pressed down to keep white text readable) copy of
  itself with a lighter one-pixel border, ordered-dithered. About 0.3 s of
  work in pieces of a few milliseconds; the main loop runs without its idle
  pauses meanwhile, so a new cover is on screen about 0.7 s after it arrived.
- **Without a cover** (nothing playing, a song without art, a cover that could
  not be decoded): a dark gradient, a large note, the panel as plain dark
  glass. The previous song's cover stays for up to 4 s (10 s while the next is
  being decoded) instead of flashing the placeholder between two covers.
- **Seek bar:** touching it jumps the knob there, dragging moves it, the
  elapsed time follows the finger and the 1 Hz updates pause; on release the
  panel sends `spotify.seek.<generation>.<ms>` and keeps the knob there until
  a `now_playing` within 1.5 s of that position arrives, or 4 s pass. The
  touch target is 44 px tall.
- **Up next** (`now_playing_queue`, top-right button): its own sheet with a
  flat background from the cover's average colour, a small cover with title
  and artist in the top row, up to 8 rows (`n  Title — Artist  m:ss`) plus
  "+N more". A row tap plays that song. A new song returns to the player.
- **Guards:** taps are ignored for 400 ms after a sheet appears; a press that
  began before a song change does nothing on release (buttons, rows, the seek
  bar).
- **Optimistic taps:** heart and play / pause change at once; the next
  `now_playing` that agrees confirms it, otherwise it reverts after 4 s.
- **Clock-bar icon** (panel setting `screen_clock_bar_now_playing`, off by
  default): a small green note left of the status icons while a song is
  playing; laid out only when playing / paused or the setting changes.
- **Performance:** no animations or shadows; nothing is blended over the
  cover except small static pieces (the two top discs, the control discs, the
  bar's track); a 1 Hz tick only while the player is on screen; a sheet's
  widgets exist only while it is shown.
- **Memory:** the cover is 460 800 bytes of PSRAM and a second one exists while
  the next is decoded; two thumbnails (57 600 bytes) and the painter's
  workspace (48 960 bytes) are taken when a song is first known, so they do not
  end up between the two big pictures. When no 460 800-byte block is free for
  the next cover, the one on screen is released first (placeholder in
  between). Everything is freed when playback becomes unavailable, except the
  thumbnails.

## Build

`builds/guition-esp32-s3-4848s040.factory.yaml` is the V2 release build (the
upstream factory YAML plus the now-playing and sheets packages, the fork
manifest slug and local `external_components`). `builds/spotify-popup.yaml` is
the same firmware for development, with the debug remote as an opt-in that is
commented out. Do not build the plain YAML (`guition-esp32-s3-4848s040.yaml`)
for a panel in use: its compiled-in CI Wi-Fi network replaces the saved one and
the panel drops off Wi-Fi.

Prepare the web editor bundle first (from the repository root):

```sh
npm ci
python3 scripts/build.py www
```

Then compile with the pinned ESPHome (see the README for the version), from
the repository root, `<repo>` being its absolute path:

```sh
cd builds && TZ=UTC esphome \
  -s firmware_version v1.6.2-v2.1 \
  -s espdesktop_component_url file://<repo> \
  -s mdi_font_file <repo>/common/assets/fonts/espdesktop-icons-1.ttf \
  compile guition-esp32-s3-4848s040.factory.yaml
```

Output: `builds/.esphome/build/espdesktop-4848s040/build/firmware.ota.bin` and
`firmware.factory.bin` (app slot 0x6f0000; the V2 image is about 5.06 MB, about
2.2 MB of the slot stays free, CI needs 128 KiB). An incremental rebuild takes
about a minute.

The stock auto-updater looks for
`https://espdesktop.com/firmware/guition-esp32-s3-4848s040-v2-fork/manifest.json`,
which does not exist, so it never installs stock over the fork. Updates of the
fork are manual (next release from the fork's GitHub releases page).
`firmware_update.yaml` is kept, so browser `POST /update` still works for
recovery.

Checks:

```sh
python3 scripts/build.py companion --check   # never run build.py without a target
cmake -S tests/firmware -B build/fwtests -DCMAKE_CXX_STANDARD=17 \
  -DPython3_EXECUTABLE=<python with esphome installed>
cmake --build build/fwtests -j8
ctest --test-dir build/fwtests --output-on-failure
```

(`-DCMAKE_CXX_STANDARD=17`: GCC 16 defaults to C++20, which breaks the stock
`media_display_text_test`; CI uses C++17. Three YAML tests need a Python with
the `esphome` module.)

## Install over Wi-Fi (panel already running ESP Desktop)

1. In the web editor: export a layout backup (System, Backup) and switch
   Firmware, Auto updates OFF (defence in depth; the setting survives updates).
2. `curl -s http://<panel-ip>/espdesktop/version.json` and check the device
   slug is `guition-esp32-s3-4848s040`.
3. Native OTA (keeps the 10 s rollback window; do not use `POST /update` for a
   first install, it confirms the image at once):

   ```sh
   esphome upload \
     --file builds/.esphome/build/espdesktop-4848s040/build/firmware.ota.bin \
     --device <panel-ip> --ota-port 3232
   ```

   Never send `firmware.factory.bin` over OTA.
4. Keep the panel powered for more than 10 s after it boots, then check
   `version.json` shows the new version.

If the web UI ever offers a firmware update, do not press Install: it would
put stock back (the V2 features disappear, nothing else is lost).

## Recovery (least destructive first)

1. Native OTA of the official v1.6.2 image
   (`https://github.com/jtenniswood/espdesktop/releases/download/v1.6.2/guition-esp32-s3-4848s040.ota.bin`;
   check its SHA-256 against the release) with the command above.
2. After 10 failed boots the panel enters safe mode (Wi-Fi and port 3232 only):
   upload again.
3. USB, keeping data (`<port>` is the panel's serial port, for example
   `/dev/ttyUSB0` on Linux):
   `esptool --chip esp32s3 --port <port> --baud 460800 write-flash 0x16000 <build>/ota_data_initial.bin 0x20000 <good>.ota.bin`
4. USB full image (erases NVS: Wi-Fi setup through the panel's hotspot and
   companion pairing again; the layout and card images stay):
   `esptool --chip esp32s3 --port <port> --baud 460800 write-flash 0x0 guition-esp32-s3-4848s040.factory.bin`

## Companion checklist (Linux bridge)

- Send `now_playing` / artwork only if `auth.accepted.features` contains
  `now_playing_popup`; scale art to `artworkSide`.
- Omit optional fields instead of sending `null`; keep text frames within
  16 384 bytes; strip control characters.
- `generation`: new value only for a new track URI or for unavailable.
- Artwork: `ARTW` frames as above, stop-and-wait, never interleaved with
  `ICON` transfers; answer `artwork.request` by resending the current art.
- Accept the `spotify.*` actions, also while the desktop is locked.
