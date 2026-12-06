# EspDesktop Linux companion

A Linux/KDE companion for the 4-inch Guition 4848S040 EspDesktop display. It
speaks the same Companion protocol v4 as the macOS app, so the display treats it
as its paired desktop.

Tested on KDE Plasma 6 with Wayland using PyQt6 and Python 3.14.

## What works

- Pairing with the display's four-character code and a pinned TLS certificate
- Applications discovered from freedesktop `.desktop` files, with an approval list
- Launching approved applications
- Switching to an already-open application window through KWin scripting, with
  an option to always launch a new copy instead
- Opening approved folders and `http(s)` websites
- Locking the KDE session from the display's Lock card
- Application icons sent in the display's `rgb565a8` format
- Automatic reconnect and session-lock tracking
- Home Assistant actions as display cards: scripts, scenes, lights, switches,
  fans, covers, buttons, automations, media players and vacuums
- Enabling the display's native ESPHome button API so Home Assistant can press
  the display's own cards
- Hyprland: switching to open windows, locking (the shell's own lock screen
  when it registers `quickshell:lock`, otherwise `loginctl lock-session`; the
  Lock card reports success only once Hyprland holds the lock), reading the
  lock state, and highlighting the approved app that is in front
- Hyprland: closing an approved app's window from the display (action id
  `window.close.<app id>`, advertised as the `window_close` capability only
  when Hyprland runs). It asks the app's most recently focused window to close,
  as its close button would (`hl.dsp.window.close` with that window's address);
  it never closes the active window instead. No window: "not found"; locked or
  not Hyprland: "not allowed".
- Keyboard shortcut cards, sent with `ydotool` (needs the `ydotoold` service;
  off until **Allow keyboard shortcut cards** is ticked). Command and Control
  both send Ctrl and Option sends Alt, as on Windows. Shortcuts are refused
  while the screen is locked or its lock state cannot be read.
- App presets (and shortcuts on an app's own page) need Hyprland. They come
  from the Windows preset files and are offered for approved apps they match
  (for example Chrome, VSCodium, Spotify, Discord, Obsidian). A preset fires
  only while Hyprland confirms its app is the active window, checked before
  every key. On Hyprland, letters and punctuation are typed with the active
  keyboard layout (libxkbcommon); elsewhere they use US key positions.
- Sound cards: speaker and microphone volume and mute, per-microphone levels
  and per-app volume, through PipeWire or PulseAudio (`pactl`)
- PC stat cards: CPU, memory, disks, network throughput and IP address (`psutil`)
- Play / Pause, Next Track and Previous Track as application actions
  (`playerctl`). With the custom display firmware the song, cover and controls
  of any player go to the display's Music widget (see "Music" below).

## Music: what plays, for the display's Music widget and player

With the custom display firmware (it lists `now_playing_popup` in its
features) the companion sends the song that plays on this computer to the
display's Music widget, clock-bar note and full-screen player, from any
player, not only Spotify:

- **Every MPRIS player** (the standard way Linux players announce what they
  play): Spotify, VLC, Cider, Tidal apps (tidal-hifi), Elisa, Rhythmbox, mpv
  with its MPRIS script, and **browser tabs** in Firefox, Chromium, Chrome,
  Brave, Vivaldi and Opera playing SoundCloud, YouTube Music, Apple Music,
  YouTube and other sites. The companion reads the players once a second over
  the session D-Bus (`python3-dbus`, the `dbus` Python module); it never
  starts, pauses or skips a player on its own, only when the display asks.
- **Which player**: the one that plays; if several play, the one that started
  last; while it is paused the display keeps showing it.
- **The source's name** on the player: the app's name, or for a browser tab
  the site when the browser tells it (the page address or where the cover comes
  from, for example `soundcloud.com` -> "SoundCloud", `music.youtube.com` ->
  "YouTube Music"), otherwise the browser's name.
- **Controls**: play/pause, previous, next and seek through MPRIS, only those
  the player offers (the `controls` field of `now_playing`; the display hides or
  dims the rest). The heart and "Up next" exist only for Spotify with the
  Spotify extension below.
- **Cover**: the player's `mpris:artUrl` (`https://` from a public host,
  `file://` or `data:`; at most 2 MB), cropped and sent like Spotify's.
- **Lyrics**: Spotify's own through the extension; for every other player
  from [LRCLIB](https://lrclib.net) (free, no account or key; the request names
  this app as its User-Agent and nothing about you; time-synced lyrics when
  LRCLIB has them; 20 songs cached; nothing is shown when it fails).
- **Spotify extension** (Spicetify, `linux/spicetify/`): while it is connected
  it is the source for Spotify (Spotify's own MPRIS entry is then ignored) and
  adds liking, Up next, Spotify's lyrics and exact seeking. Without it Spotify is
  followed like any other MPRIS player.

Settings live in `~/.config/espdesktop-companion/media.json`, written with the
defaults the first time the companion starts; your edits are kept and read
again while the companion runs:

```json
{"version": 1, "music": {"enabled": true, "pinned_player": "",
 "ignored_players": [], "lrclib_lyrics": true, "poll_seconds": 1}}
```

- `pinned_player`: always follow this player while it exists, playing or not.
- `ignored_players`: never follow these.
  Both take a player's short name (`"firefox"`, `"chromium"`, `"vlc"`,
  `"spotify"`), its bus name (`"org.mpris.MediaPlayer2.vlc"`) or the name the
  display shows (`"SoundCloud"`).
- `"enabled": false`: Spotify through its extension only (no MPRIS players).
- `"lrclib_lyrics": false`: no lyrics for players other than Spotify.
- `poll_seconds`: how often the players are read (0.25 to 10).

## Info feeds: weather, PC performance, display, Claude usage, trading, calendar

When the display firmware asks for them (`info:<kind>` in its features), the
companion sends small info messages the display's widgets and pop-ups show.
Settings live in `~/.config/espdesktop-companion/feeds.json`, written with
defaults the first time the companion starts; your edits are kept. Restart the
companion after an edit.

Weather comes from [Open-Meteo](https://open-meteo.com) (free, no account or
key; the only network request the feeds make), every 15 minutes, for the place
in the `weather` section:

```json
"weather": {"enabled": true, "label": "London", "latitude": 51.5072,
            "longitude": -0.1276, "unit": "C", "interval_seconds": 900}
```

`label` is the name the display shows (up to 48 characters), `latitude` and
`longitude` the place (rounded to two decimals, about a kilometre, before they
are sent), `unit` `C` or `F`. `"enabled": false` stops the requests. Dry run,
prints what would be sent and sends nothing:
`python3 -m espdesktop_companion.feeds weather`.

Every feed has `"enabled"`; `false` turns it off even when the display asks for
it. Each dry run below prints the message it would send and sends nothing:
`python3 -m espdesktop_companion.feeds <kind>` (from the `linux` folder; add
`--config FILE` to try another feeds.json).

### Claude usage (`claude_usage`)

Shows how much of your Claude plan (Pro / Max) is used: the current 5-hour
session, the week, and, when available, a per-model weekly bar. The numbers come
from Claude Code itself: it passes them to a *status line* command after each
reply. `linux/tools/claude_usage_statusline.py` is such a command. It saves only
the `rate_limits` part of what Claude Code passes (to
`~/.cache/espdesktop-companion/claude-usage.json`, private to you) and shows
`5h 42% · week 68%` in Claude Code's status line. Add to `~/.claude/settings.json`
(use the real path of your checkout):

```json
"statusLine": {
  "type": "command",
  "command": "python3 -I /path/to/espdesktop/linux/tools/claude_usage_statusline.py"
}
```

```json
"claude_usage": {"enabled": true, "usage_file": "", "model_label": "Fable", "model_key": ""}
```

`usage_file`: where the script saves (empty = the default above).
`model_label`: name of the per-model bar. `model_key`: the `rate_limits` key of
that bar (empty = `seven_day_` + the label in lower case, e.g. `seven_day_fable`).

How it fails: the numbers exist only for claude.ai subscribers and only after the
first reply of a Claude Code session; a window whose reset time has passed is
dropped, and data older than eight days is ignored. Then the display shows "Not
available". The per-model bar is unofficial: Claude Code documents only
`five_hour` and `seven_day`, so the bar appears only if your Claude Code version
passes a window with that key. The feed reads only that file: no login, no
credentials, no request to any Anthropic service.

### Trading (`trading`)

A candle chart of one symbol from your watchlist, with the price and the change
since the previous close. Prices come from Yahoo Finance's chart endpoint
(`query1.finance.yahoo.com`): free, no key or account, but **unofficial** and
rate limited. When Yahoo refuses (for example HTTP 429) the display keeps the last
chart and the companion tries again later, less and less often.

**Fallback: Binance public market data.** When a Yahoo request fails, Yahoo is
left alone for 30 minutes after an HTTP 429 (5 minutes after any other failure),
and meanwhile a symbol that has a Binance pair is charted from Binance's public
market-data API (`data-api.binance.vision/api/v3/klines`, no key, no account,
only the pair, the interval and the number of candles are sent). The display
gets the same message either way; only the name under the title tells:

| Symbol | Binance pair | Name on the display |
| --- | --- | --- |
| `BTCUSD`, `ETHUSD`, ... (crypto, `USD` or `USDT`) | `BTCUSDT`, `ETHUSDT`, ... | `BTC/USDT`, ... |
| `XAUUSD` (`GOLD`) | `PAXGUSDT` | `Gold (PAXG token)` |
| `EURUSD` | `EURUSDT` | `Euro (EUR/USDT)` |

These are honest stand-ins, not the same instruments: PAXG is a token backed by
gold (it tracks spot gold closely but trades around the clock, with its own
spread), and EUR/USDT is the euro against a dollar stablecoin on one exchange,
not the interbank EUR/USD rate. **Not covered:** US stocks and ETFs (`SPY`,
`QQQ`, `DIA`, ...), other forex pairs, silver, oil and indices; every other
no-account source for them needs a key. While Yahoo refuses they fail as
before (the display keeps the last chart), with no made-up data. On Binance the
change is measured against the previous UTC day's last close for `15m`, `1H`
and `4H` (the `15m` request asks for 100 candles so that close is included), the
previous day for `1D` and the previous week for `1W`; days are UTC days and
`4H` candles start at 00:00, 04:00, ... UTC. For `1m` the previous UTC day's
close comes from one extra request for the last two daily candles, made once
per symbol and UTC day (a failure is retried after 5 minutes; meanwhile the
change stays empty).

Binance's data terms ("Binance Vision Dataset Terms", 2026-08-26,
<https://github.com/binance/binance-public-data/blob/master/TERMS_AND_CONDITIONS.md>)
license the data under CC BY-NC-SA 4.0 for non-commercial use only and list the
permitted uses narrowly (research, education, personal backtesting); commercial
use needs a separate licence. Treat the fallback as a personal, non-commercial
convenience: set `"fallback_source": "none"` for anything sold or shared.

```json
"trading": {"enabled": true,
            "symbols": ["XAUUSD", "SPY", "QQQ", "DIA", "BTCUSD", "EURUSD"],
            "watchlist_file": "", "yahoo_map": {},
            "selected_symbol": "XAUUSD", "timeframe": "1H",
            "active_interval_seconds": 60, "idle_interval_seconds": 900,
            "minute_interval_seconds": 20,
            "fallback_source": "binance", "binance_map": {}}
```

- `symbols`: up to 12 TradingView-style symbols (an `EXCHANGE:` prefix is fine).
  They are mapped to Yahoo symbols: `XAUUSD` → `GC=F` (gold futures, named so on
  the display), `XAGUSD` → `SI=F`, forex pairs such as `EURUSD` → `EURUSD=X`,
  crypto such as `BTCUSD` / `BTCUSDT` → `BTC-USD`, stocks and ETFs unchanged.
- `watchlist_file`: path of a TradingView watchlist export (the `.txt` file
  TradingView's watchlist menu exports: comma-separated `EXCHANGE:SYMBOL`,
  sections start with `###`). When set and readable it replaces `symbols` and is
  read again when it changes. Nothing logs in to TradingView.
- `yahoo_map`: your own mappings, e.g. `{"US500": "^GSPC"}`.
- `fallback_source`: `"binance"` (the default) or `"none"` (Yahoo only). A
  feeds.json written before this setting existed simply uses the default.
- `binance_map`: your own Binance pairs, as a pair (`{"SOLUSD": "SOLUSDT"}`),
  a pair and a name (`{"XAUUSD": {"pair": "PAXGUSDT", "name": "Gold token"}}`)
  or `""` to give a symbol no fallback (`{"EURUSD": ""}`).
- `selected_symbol`, `timeframe` (`1m`, `15m`, `1H`, `4H`, `1D`, `1W`): the
  display's last choice, saved here when you tap a chip. The chips are sent in
  that order; `1m` (1-minute candles: Yahoo `1m` over two days, Binance `1m`)
  is the newest, first in the list, so a display picks it as chip number 0 and the
  others moved up by one (the display always uses the list it was sent).
- The selected symbol is fetched every `active_interval_seconds` while the chart
  is open on the display (and ten minutes after), otherwise every
  `idle_interval_seconds`; never more than one request every five seconds to
  the same host.
- `minute_interval_seconds` (15..300, default 20): the pace of the **1m** chart
  while it is open (the display asks every 20 s; the fast pace ends a minute
  after its last request, then `active_interval_seconds` applies). It is never
  slower than `active_interval_seconds`. A feeds.json written before this
  setting existed simply uses the default.
  `4H` candles are built from hourly ones. The change is measured against the
  previous trading day's close (for `1W`, the previous week's).

### Calendar (`calendar`)

A month grid with dots on days that have events, and the next events. Events
come from iCalendar links, for example Google Calendar's **Secret address in iCal
format** (Google Calendar → Settings → your calendar → Integrate calendar).

```json
"calendar": {"enabled": true, "ics_urls": [], "interval_seconds": 900}
```

- `ics_urls`: the links (`https://` or `webcal://`) or local `.ics` files
  (absolute path, `~/...` or `file://`); up to eight, each with its own colour.
  Empty: the display shows the month with no events.
- A secret link lets anyone who has it read your calendar. The companion keeps it
  only in feeds.json (readable only by you), never writes it to the log (a link is
  named by a short hash there), fetches it only over https, at most every
  `interval_seconds` (15 minutes at the least), and keeps the last good copy when
  a fetch fails.
- Understood: dates and times (UTC, time zones, floating), all-day and multi-day
  events, cancelled events (left out), repeating events (RRULE, RDATE, EXDATE,
  moved or cancelled occurrences). Repeating events need `python-dateutil`
  (usually installed already; without it they show only their first time). Times
  are shown in this computer's time zone.

## Not in this first version

- Active-application highlighting, automatic app subpages and app presets on
  KDE. KWin exposes window information but not a supported active-window D-Bus
  property. Hyprland has them.
- Full Home Assistant dashboards. EspDesktop firmware retires HA entity cards;
  use EspControl firmware for a native HA dashboard.
- OBS Studio and Apple Shortcuts. Apple Shortcuts do not exist on Linux.

## Requirements

- KDE Plasma 6 (Plasma 5 may work; it is not tested)
- PyQt6 with QtNetwork (`python3-pyqt6` on Ubuntu/Debian)
- KWin scripting, built into KDE Plasma 6, for switching to an existing window
- `loginctl` for session lock state and locking (on Hyprland, `hyprctl`)
- `systemd-run`, when available, so launched apps keep running if the
  companion's systemd service stops or restarts
- `timedatectl` for the timezone sent to the display
- `python3-dbus` (the `dbus` Python module) for the Music widget's MPRIS
  players; without it only Spotify (through its extension) is followed

QtWebSockets is not required; the companion includes a small RFC 6455 client.

## Run from a checkout

```sh
python3 linux/run.py
```

The first window lets you:

1. Enter the display's address, for example `192.168.0.50` or
   `espdesktop-panel.local`.
2. Select **Get code from display**. This opens the display's Companion pairing
   window and fills in the code. You can also use **Open pairing page** and read
   the code from the touchscreen.
3. Select **Pair**.
4. Tick the applications the display may launch. Folders are added separately.
   **Switch to an open app instead of launching a new copy** is enabled by
   default; disable it if every app card should start another instance. The
   switch uses KWin scripting to focus the matching existing window, and falls
   back to launching the app when no window is found.

The tray icon keeps the companion running when the settings window is closed.
Enable **Start EspDesktop Companion when I sign in** to add a KDE autostart
entry. The entry points at the checkout that enabled it, so move or reinstall
the checkout before relying on it.

Running `python3 linux/run.py` again shows the existing settings window instead
of starting a second process. After updating the checkout, restart the running
build with:

```sh
python3 linux/run.py --background --replace
```

The new process asks the old one to quit and waits for its single-instance lock
before connecting to the display.

## Build release artifacts

Build a Debian package and a portable executable under `dist/linux`:

```sh
python3 -I linux/Packaging/build_linux_release.py --version 1.6.0
```

The `.deb` is architecture-independent and installs a launcher, desktop entry,
icon and the Python package. It depends on the distribution's `python3-pyqt6`;
install it with:

```sh
sudo apt install ./dist/linux/espdesktop-companion_1.6.0_all.deb
espdesktop-companion
```

The standalone `EspDesktop-Companion-<version>-linux-x86_64` executable bundles
Python and PyQt6 so it can run without the system packages. It is built in a
pinned Debian bookworm container and therefore needs Docker on the build
machine. Pass `--skip-deb` or `--skip-standalone` to build only one artifact.
Both artifacts can be attached to a release.


## Home Assistant

### Run HA actions from the display

1. In Home Assistant, open **Profile → Security → Long-lived access tokens** and
   create a token for the companion.
2. In the companion's **Home Assistant actions** section, enter the HA address
   (for example `http://192.168.0.10:8123`) and the token, then choose
   **Save and load entities**. The token is stored in the companion config with
   mode `0600`.
3. Tick the scripts, scenes, lights, switches and other actions the display may
   run. They appear in the display editor as `HA · <name>` cards.

The display sends an action ID; the companion calls the matching HA service
locally. Card labels are created from the entity name when the card is added, so
they do not update with live entity state. This uses the display's normal
Applications card, not a Home Assistant dashboard card.

### Press display cards from Home Assistant

This firmware uses Home Assistant's native ESPHome button entities:

1. Choose **Set up Home Assistant** in the companion. It enables the display's
   ESPHome API; the display restarts and the companion reconnects. You can do the
   same from the display editor under **System → Connectors → Home Assistant**.
2. In Home Assistant, open **Settings → Devices & services → Add integration**
   and choose **ESPHome**. Pick the discovered display or enter its address.
3. The display's saved cards appear as button entities on the ESPHome device
   page. Use **Button: Press** in an automation, or add the button to a
   dashboard. Cards with information only have no button.

The repository's older `custom_components/espdesktop` integration targets
firmware that exposes the legacy `/home-assistant/v1` pairing API. Current
native-button firmware exposes ESPHome entities instead, so use the built-in
ESPHome integration.

## Test

Unit tests cover the protocol fixture, endpoint handling, desktop-file parsing,
configuration and pairing storage:

```sh
PYTHONPATH=linux python3 -m unittest discover -s linux/tests -v
```

The live test pairs with a real display, authenticates, sends the catalogue and
can launch an approved application:

```sh
python3 linux/tests/live_test.py --address 192.168.0.50 --launch-app Dolphin
python3 linux/tests/live_test.py --address 192.168.0.50 --use-saved
```

The live test stores the pairing in `~/.config/espdesktop-companion/config.json`
with mode `0600`. Only run it on a trusted local network.

The KWin activation probe switches to an open application and verifies the
KWin callback:

```sh
PYTHONPATH=linux python3 linux/tests/test_kwin_activation.py --target org.kde.dolphin --target dolphin
```

## Security model

- Pairing uses the display's web-authorized pairing window and a temporary code.
- The TLS certificate fingerprint is trusted on first pairing and pinned for
  later connections.
- The saved credential is an HMAC key; it is stored only in the user's config
  file with mode `0600`.
- Only approved applications and folders are sent to the display.
- Display addresses must resolve to a private, loopback or link-local address.
- Website cards accept only `http://` and `https://` URLs without credentials or
  control characters.

## Layout

```text
linux/
  run.py                         Checkout launcher
  espdesktop_companion/
    app.py                       QApplication, single-instance lock, flags
    client.py                    Pairing, authentication, session, icons
    protocol.py                  Protocol 4 contract and validation
    websocket.py                 Minimal TLS WebSocket client
    catalogue.py                 .desktop discovery and launching
    actions.py                   URL, folder, app and lock actions
    kwin.py                      KWin scripting window activation
    icons.py                     rgb565a8 icon rendering
    config.py                    Pairing and approval storage
    session.py                   KDE lock and timezone helpers
    ui.py                        Settings window and tray icon
  tests/
    test_protocol.py             Contract fixture and endpoint tests
    test_catalogue.py            Desktop-file and catalogue tests
    test_config.py               Pairing and storage tests
    test_actions.py              Switch-to-open vs launch behavior
    test_ha.py                   Mock Home Assistant tests
    test_kwin_activation.py      Live KWin activation probe
    live_test.py                 Real-display end-to-end test
```
