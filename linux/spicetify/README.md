# EspDesktop Now Playing (Spicetify extension)

`espdesktop-nowplaying.js` is a small Spicetify extension that runs inside the
Spotify desktop app. It tells the EspDesktop Linux companion what is playing,
and it carries out the taps made on the display's Spotify pop-up.

## What it does

- Sends the playing song to the companion: title, artist, album, length,
  position, playing or paused, whether the song is in Liked Songs, and a cover
  picture link (`https://i.scdn.co/image/<id>`, the 480-640 px size when Spotify
  has one: the display shows the cover up to 480 px wide).
- Sends the next songs in the queue (at most 10 rows, plus the total count, so
  the display can show "+N more").
- Runs the display's buttons: play/pause, next, previous, like, unlike, and
  "play this row" from the up-next list.
- When the display's lyrics view asks (extension 1.2.0), fetches the song's
  lyrics: Spotify's own time-synced lyrics, else LRCLIB's (synced or plain).

It updates the companion when the song changes, on play/pause, on seek, when the
liked state changes (also likes made on the phone), when the queue changes, and
every 15 s while playing.

Special cases:

| Playing | What the companion gets |
| --- | --- |
| Advert | `mediaType: "ad"`, no like button (`liked: null`), ads are left out of the queue |
| Podcast episode, audiobook chapter | `mediaType: "episode"`, show (or author) as the artist, `liked: null` |
| Local file | `isLocal: true`, no cover (`imageUrl: null`), `liked: null` |
| Another device (Spotify Connect) | the same state, read from Spotify's Connect view; buttons control that device |
| Nothing | a state with an empty `uri` |

## Privacy and safety

- It connects to `ws://127.0.0.1:<port>/spotify` on this computer. Only for a
  `lyrics` command does it contact anything else, once per song (answers are
  kept for the last 20 songs): Spotify's own lyrics endpoint
  `https://spclient.wg.spotify.com/color-lyrics/v2/track/<id>` through
  `Spicetify.CosmosAsync` (used for that URL only: it routes non-Spotify URLs
  through a public proxy), and when Spotify has none
  `https://lrclib.net/api/get` with the page's `fetch` (title, artist, album,
  length; header `x-user-agent: espdesktop-nowplaying/<version>`, no cookies;
  a 429 pauses LRCLIB for its `Retry-After`). Each source has a 6 s timeout and
  is never retried in a loop. It never uses `Spicetify.Queue` and loads no
  code.
- The first message is a `hello` with a shared secret token. The token is never
  written to the console. The installed copy is mode 0600.
- Every Spotify call is wrapped so a Spotify change or error can never break the
  Spotify app; at worst the extension writes one warning and keeps going.

## How it is installed

The file in this folder is a **template** with two placeholders,
`__ESPDESKTOP_PORT__` and `__ESPDESKTOP_TOKEN__`. Do not copy it into Spicetify
by hand; an unfilled copy stays idle and logs one warning.

1. Run the companion's installer. It creates the token
   (`~/.config/espdesktop-companion/spotify-token`, 32 random bytes as hex,
   mode 0600) if it does not exist yet, fills both placeholders, and writes
   `~/.config/spicetify/Extensions/espdesktop-nowplaying.js` (mode 0600):

   ```sh
   python3 linux/tools/install_spicetify_extension.py --dry-run   # look first
   python3 linux/tools/install_spicetify_extension.py
   ```

2. With Spotify **closed**, enable the extension and re-apply Spicetify:

   ```sh
   spicetify config extensions espdesktop-nowplaying.js
   spicetify apply
   ```

   If `apply` refuses because the backup was made with an older Spicetify
   version, use `spicetify -n restore backup apply` instead.

3. Start Spotify. The companion log should show
   `Spotify link: extension connected (Spotify <version>)`.

Spicetify copies the extension into Spotify at apply time, so re-run
`spicetify apply` after reinstalling the extension, and after every Spotify or
Spicetify update (updates remove the patch).

## The local link (version 1)

Extension to companion:

```json
{"type":"hello","token":"<hex>","version":1,"spotifyVersion":"1.3.4.258..."}
{"type":"state","uri":"spotify:track:...","title":"","artist":"","album":"","durationMs":0,"positionMs":0,"isPlaying":false,"liked":true,"imageUrl":"https://i.scdn.co/image/...","mediaType":"track","isLocal":false,"ts":0}
{"type":"queue","uri":"<current song uri>","items":[{"uri":"","uid":"","title":"","artist":"","durationMs":0}],"total":0}
{"type":"lyrics","id":5,"uri":"spotify:track:...","source":"spotify","synced":true,"lines":[{"t":1000,"text":"..."}]}
{"type":"result","id":1,"ok":true,"error":""}
```

`lyrics` answers a `lyrics` command (same `id`) just before its `result`:
`source` is `spotify`, `lrclib` or `none` (also for local files, podcasts and
ads), `t` is the line's start in ms and only present when `synced`. At most 600
lines of at most 300 characters, and the message stays under 60,000 characters.

`positionMs` is the position at `ts` (epoch ms). `liked` is `true`, `false`, or
`null` when the item cannot be liked or the value is unknown.

Companion to extension:

```json
{"type":"welcome","version":1}
{"type":"command","id":1,"action":"play_pause"}
{"type":"command","id":2,"action":"like","uri":"spotify:track:..."}
{"type":"command","id":3,"action":"play_queue_item","itemUri":"spotify:track:...","uid":"...","index":0}
{"type":"command","id":4,"action":"seek","positionMs":150000}
{"type":"command","id":5,"action":"lyrics","uri":"spotify:track:...","title":"","artist":"","album":"","durationMs":0}
{"type":"request_state"}
```

Actions: `play_pause`, `next`, `previous`, `like`, `unlike`, `play_queue_item`,
`seek` (since extension 1.1.0: whole milliseconds from the start of the current
song; a fresh `state` follows at once), `lyrics` (since 1.2.0, see above).
`like`/`unlike` act on the `uri` they name (the song the display showed, even
if a new one has started). `play_queue_item` plays the queued song with that
`uid` and `itemUri`, and fails with `not_in_queue` instead of skipping to some
other song when it is gone. Other error codes: `bad_request`, `not_likeable`,
`player_unavailable`, `library_unavailable`, `unknown_action`, `timeout`, or
Spotify's own message. `request_state` is answered with a state and a queue.

The extension waits for the `welcome` before it sends anything else. On a
closed or failed connection it retries after 1 s, 2 s, 4 s ... up to 30 s. A
close with code 4001 (wrong token) makes it retry only every 5 minutes.

Spotify APIs used (checked against Spotify 1.3.4.258 and Spicetify 2.46.4):
`Spicetify.Platform.PlayerAPI` (`getState`, `getQueue`, `getEvents` with
`update` and `queue_update`, `pause`, `resume`, `skipToNext`,
`skipToNext({uri, uid})`, `skipToPrevious`) and `Spicetify.Platform.LibraryAPI`
(`contains`, `add({uris})`, `remove({uris})`, `getEvents` with `update_item`
subscribed per song through the `{uri}` option, and `update`).

## Troubleshooting

Open Spotify's developer tools (`spicetify enable-devtools`, then Ctrl+Shift+I)
and look at the console. Run `window.__espdesktopNowPlaying.status()` there for
the connection state (`authed`, `lastClose`, `nextRetryMs`, current song).

| Symptom | Cause and fix |
| --- | --- |
| Console: "this copy has no port or token" | The template was copied without the installer. Run the installer and `spicetify apply`. |
| Console: "rejected this copy's token (close 4001)" | The token file changed. Re-run the installer, then `spicetify apply`, then restart Spotify. |
| Console: "PlayerAPI is still missing; is expose_apis enabled" | Set `expose_apis = 1` under `[AdditionalOptions]` in Spicetify's config and apply again. |
| `status()` shows `authed: false` and `lastClose.code` 1006 | The companion is not running or not listening. Check `systemctl --user status espdesktop-companion` and its log. |
| No `window.__espdesktopNowPlaying` at all | The extension is not applied. Check `spicetify config extensions`, then apply. Spotify may have updated and removed the patch. |
| Song shows but the heart never changes | The item cannot be liked (ad, episode, local file), or Spotify did not answer; the extension then falls back to Spotify's cached value. |
| Up-next tap does nothing | The song left the queue before the tap; the result says `not_in_queue`. |

## Tests

```sh
node --test linux/spicetify/test/
```

The tests load a filled copy of the template into a page-like sandbox with a
fake Spicetify (`test/fake-spicetify.mjs`, modelled on the installed Spotify's
PlayerAPI and LibraryAPI) and a stand-in companion server
(`test/companion-stub.mjs`). They cover hello and welcome, state on song change
and play/pause, liked changes (including from other devices), the queue, every
command, the 15 s resync, reconnect after a server restart, backoff, bad-token
handling, ads, podcasts, audiobooks, local files and Spotify Connect, and that
nothing is ever thrown into Spotify. Needs Node 22 or newer (built-in WebSocket).
