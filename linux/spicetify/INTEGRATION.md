# Spotify pop-up: wiring the bridge into client.py

The bridge modules are self-contained and unit-tested:

- `espdesktop_companion/local_ws.py`: loopback WebSocket server (127.0.0.1:24848, path `/spotify`,
  Origin `https://xpui.app.spotify.com`, at most 2 connections, 64 KiB frame/message limits).
- `espdesktop_companion/spotify_bridge.py`: `SpotifyBridge` (token, hello/welcome, state/queue
  parsing, commands with 3 s timeouts, `playerctl -p spotify` fallback).
- `espdesktop_companion/now_playing.py`: `NowPlayingService` (now_playing messages, generations,
  album art download and the artwork transfer, `spotify.*` actions) and `BinaryTransferSlot`.

`client.py` in the main checkout is being changed by another workflow, so the hook points below are
described by function and behaviour, not by line number. Function names are the ones in
`CompanionClient` on branch companion-platform.

## 1. Construction and lifetime (`__init__`, `shutdown`)

Create the bridge once per companion process. It runs whether or not a display is connected, so
the extension stays connected and its last state is ready when the display connects.

```python
from .now_playing import NowPlayingService, BinaryTransferSlot, parse_session_features
from .spotify_bridge import SpotifyBridge

self.binary_slot = BinaryTransferSlot()
self.spotify = SpotifyBridge(parent=self)
self.now_playing = NowPlayingService(
    self.spotify,
    send_message=self._send_now_playing_message,   # see section 5
    send_binary=self._send_artwork_frame,          # see section 4
    slot=self.binary_slot,
    icons_pending=lambda: self._icon_transfer is not None or bool(self._icon_queue),
    logger=log,
    parent=self,
)
self.spotify.start()        # creates ~/.config/espdesktop-companion/spotify-token if missing
```

In `shutdown` call `self.now_playing.end_session()` and then `self.spotify.stop()`. A busy port is
not fatal: `start()` logs it and retries every 30 s.

## 2. Reading the panel's features (`_authenticated`)

After the existing auth.accepted handling, once the state is `connected`:

```python
features = parse_session_features(message)   # optional auth.accepted features + artworkSide
self.now_playing.start_session(
    features.features,
    features.artwork_side,
    self.protocol.maximum_binary_frame_bytes,  # the contract's maximumArtworkBytes
)
```

`start_session` does nothing visible unless `features` contains `now_playing_popup`, so stock
firmware never gets now_playing or artwork messages. On a popup display it sends a fresh
now_playing straight away (with the artwork forced), asks the extension for its state, and starts
the 15 s resync while playing. This is also the "republish on reconnect" hook: every new display
session goes through `_authenticated`, and generations and their liked/queue records survive the
reconnect.

The extra auth.accepted fields are not in the companion-platform contract. `Protocol.validate`
only checks declared fields, so they pass through untouched (covered by
`test_auth_accepted_with_features_passes_the_companion_contract`).

## 3. Ending a session (`_stop`, `_on_close`, `pair.reset`, `forget_display`)

Wherever the client drops the display connection and clears `_icon_transfer` / `_icon_queue`,
also call:

```python
self.now_playing.end_session()   # stops timers, forgets the in-flight artwork transfer
self.binary_slot.reset()         # the icon owner is gone too; do not wake anyone
```

## 4. Sharing the one binary transfer slot with app icons

Only one binary transfer may run at a time (both are stop-and-wait). App icons have priority.

- Before the icon code starts sending a transfer (where `_icon_transfer` is set from
  `_icon_queue`, in `_next_icon`):
  1. `self.now_playing.artwork.yield_to_icons()`: if album art is in flight, this sends
     `artwork.abort` for it and keeps it to send again from offset 0 later (pre-#350 macOS
     behaviour).
  2. `if not self.binary_slot.try_acquire(BinaryTransferSlot.ICON): return` (leave it queued).
- Whenever the icon transfer ends (last ack, `_icon_abort`, `_icon_timeout`, send failure) and no
  further icon is started from the queue, call `self.binary_slot.release(BinaryTransferSlot.ICON)`.
  Releasing wakes the waiters in priority order, so deferred album art starts then.
- Register the icon queue as a waiter once, in `__init__`, so a queued icon starts when the art
  finishes: `self.binary_slot.add_waiter(0, self._next_icon)`.
- App-icon frames keep their `ICON` prefix. Artwork frames start with `ARTW`, then the big-endian
  32-bit generation, the big-endian 32-bit byte offset, then up to `artworkChunkBytes` (12288) of
  JPEG. That is the pre-#350 layout (`3c1595693^`) with the 4-byte tag in front.

`send_binary` for the service must return True or False and never raise:

```python
def _send_artwork_frame(self, frame: bytes) -> bool:
    if self.connection is None or self.state != "connected":
        return False
    try:
        self.connection.send_binary(frame)   # queues; returns None
        return True
    except WebSocketError as error:
        self._status(str(error))
        return False
```

## 5. Sending now_playing / artwork.* safely (`_send`)

`NowPlayingService` calls `send_message(type, fields)` and expects a bool. `_send` builds the
message with `self.protocol.message(...)`, which raises `ProtocolError` for a message type the
contract does not know (for example a contract without the artwork messages). Wrap it so a refusal
never escapes into a Qt slot:

```python
def _send_now_playing_message(self, message_type: str, fields: dict) -> bool:
    if self.state != "connected":
        return False
    try:
        return self._send(fields, message_type, "connected")
    except ProtocolError as error:
        self._status(f"Companion refused to send {message_type}: {error}")
        return False
```

The service checks the appended now_playing fields (`liked`, `upNext`, `upNextTotal`) itself
(`validate_extension_fields`) because this contract does not declare them; `_send` still validates
everything the contract does declare and the 16 KiB text frame limit. The service drops up-next
rows from the end until the frame fits.

## 6. Routing panel messages (`_on_text`)

In the `connected` branch, before the other message types:

```python
if self.now_playing.handle_panel_message(message):
    return
```

It consumes `artwork.ack`, `artwork.abort` and `artwork.request` (already contract-validated by
`_on_text`) and returns False for everything else. Acks are matched on generation and the exact
`nextOffset`; anything stale is ignored. `artwork.request` for the current generation republishes
now_playing with the art forced (and retries a failed download after 10 s).

## 7. spotify.* actions (`_handle_action`), allowed while locked

At the top of `_handle_action`, after `request_id`, `action_id`, `session` and `finish` are set up
and BEFORE the `if self.locked and action_id:` refusal, add:

```python
if action_id.startswith("spotify."):
    self.now_playing.invoke_action(action_id, lambda status, detail: finish((status, detail)))
    return
```

These are media controls (play/pause, next, previous, like/unlike, play a queued song), so they
must work while the PC is locked. `invoke_action` calls the callback exactly once with an
action.result status (`performed`, `not_found`, `not_allowed`, `failed`), possibly before it
returns, or up to 3 s later when the extension answers or times out. `finish` already drops the
result if the session changed. Accepted ids:

- `spotify.play_pause`, `spotify.next`, `spotify.previous`: through the extension, else
  `playerctl -p spotify play-pause|next|previous`.
- `spotify.like.<generation>`, `spotify.unlike.<generation>`: the song shown in that generation
  (the last 5 generations are kept), even if the song has just changed.
- `spotify.queue.<generation>.<index>`: only for the current generation; `index` is the row in the
  upNext list last sent for it.

Do not register `spotify.*` ids in the catalogue or action definitions; the firmware pop-up sends
them directly.

## 8. Logs and secrets

The token is never logged by these modules. Their log lines start with `Spotify link:` or
`Spotify pop-up:`. Pass the client's `log` function as `logger` so they land in the journal.

## 9. Installing the extension

`python3 linux/tools/install_spicetify_extension.py` fills `linux/spicetify/espdesktop-nowplaying.js`
(placeholders `__ESPDESKTOP_TOKEN__`, `__ESPDESKTOP_PORT__`) and writes
`~/.config/spicetify/Extensions/espdesktop-nowplaying.js` with mode 0600. It never runs spicetify;
it prints the `spicetify config extensions ...` and `spicetify apply` commands for the user to run
with Spotify closed. `--dry-run` writes nothing; `--dest` writes elsewhere (used by the tests).
