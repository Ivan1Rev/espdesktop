# ESP Desktop V2 (unofficial fork)

This is an **unofficial fork** of [jtenniswood/espdesktop](https://github.com/jtenniswood/espdesktop)
(EspDesktop), based on its release `v1.6.2`. It adds full-screen pop-ups ("sheets"), a music player
with lyrics, widget cards, several home pages, saved layouts and small games to the
**Guition ESP32-S3-4848S040** (4", 480 x 480) panel. Nothing here
is supported by the upstream project; please do not report problems with this fork upstream.

- Branch `v2` (this branch): the firmware and its web editor.
- Branch [`v2-linux-companion`](https://github.com/Ivan1Rev/espdesktop/tree/v2-linux-companion): despite its
  name, it holds the **Linux, Windows and Mac companions** with this fork's music and info additions (see
  "The computer side" below).
- Releases: [github.com/Ivan1Rev/espdesktop/releases](https://github.com/Ivan1Rev/espdesktop/releases)

## What V2 adds

**Pop-ups and tools**
- **Sheets:** full-screen glass-style pop-ups with one shared look (title row, close / back button,
  dithered gradient background). Swipe right from the left edge to go back.
- **Games & tools launcher:** Merge (the 2048 game), Snake, Tic-tac-toe, Pairs, the calculator, the timer and
  the calendar; best scores are kept and can be reset.
- **Calculator:** percent, sign, backspace, repeated "=", up to 9 digits.
- **Timer and stopwatch:** presets, +/- one minute, pause / resume; keeps counting while closed and opens a
  "Time's up" pop-up when it ends.
- **Calendar:** the month with today marked and dots on days with events, previous / next month, and the
  next three events (from iCal links set in the Linux companion).
- **Settings pop-up:** brightness, "Match my computer screen", warm light (or "Follow computer night light"),
  the clock-bar switches and saved layouts. With "Pull down for settings" a swipe down from the clock bar
  opens it.
- **App pop-ups:** an app card can also open a pop-up on the panel when tapped: an app pop-up (the app's
  shortcuts and whether it is in front), the music player, a Claude usage view, or a TradingView-style candle
  chart with a price scale, timeframes and symbols.

**Music**
- **Player:** the album cover fills the screen with a frosted panel showing title, artist, album and where it
  plays, a seek bar, previous / play-pause / next; tap the cover to hide the panel. Only the buttons the player
  offers are shown.
- **Up next and like:** with Spotify on Linux and the companion's Spicetify extension.
- **Lyrics:** time-synced when available (Spotify's own lyrics with the extension, otherwise LRCLIB).
- **Music from any player:** on Linux every MPRIS player (Spotify, browser tabs such as SoundCloud or
  YouTube Music, VLC, ...); Windows and Mac support is written but not yet tested (see below).

**Widget cards** (web editor, "Widgets on the panel"; a tap opens the matching pop-up)
- *Music*: a music icon with small bars while something plays, or the album cover and song.
- *Clock*, *Analog clock* and *Date*: the biggest size that fits, optional seconds, AM / PM and date; the
  date card can list the next events.
- *Weather*: today's temperature with the place by default; "Show details" adds the conditions, high / low
  and tomorrow on bigger cards. A tap opens the forecast (now, feels-like, yesterday / today / tomorrow and
  the next hours).
- *Performance*: CPU, GPU and RAM with bars; a tap opens "This PC" with 60-second graphs.
- *Timer*, *Games & tools*, *Settings* and *Layouts*.

**Pages, layouts and the clock bar**
- **Several home pages:** up to five; swipe between them, with page dots. The web editor adds, reorders and
  deletes pages and moves cards between them.
- **Saved layouts:** up to eight named layouts (cards and pages, never the settings) stored on the panel;
  save, switch and delete them on the panel or in the web editor.
- **Clock bar options:** seconds, AM / PM, a centred time, the weather and a now-playing note.
- **Warm light:** a whole-screen warm filter (this board only), set by hand or following the computer's
  night light.
- **Other:** card content centring, auto-open of the player on a new song (off by default), and fewer
  screen redraws while idle.

All new settings default to off or to the stock behaviour. Planned but **not built yet**: using the
board's SD card for layouts.

No screenshots yet: pictures of a panel in daily use would show someone's own music and apps.

## Supported board

Only the **Guition ESP32-S3-4848S040** (16 MB flash, PSRAM). The other boards in `builds/` are the
upstream configurations and do not get the V2 additions.

## Install

**From a release (no build tools needed).** Download from the
[releases page](https://github.com/Ivan1Rev/espdesktop/releases):

- `guition-esp32-s3-4848s040.factory.bin`: a new panel or a full reinstall over USB. This erases the saved
  Wi-Fi and the companion pairing; the panel then opens its setup hotspot again.

  ~~~sh
  esptool --chip esp32s3 --port <serial-port> --baud 460800 write-flash 0x0 guition-esp32-s3-4848s040.factory.bin
  ~~~

- `guition-esp32-s3-4848s040.ota.bin`: a panel that already runs EspDesktop, over Wi-Fi (keeps Wi-Fi,
  pairing and layout). First export a layout backup in the web editor and turn Firmware, Auto updates off.

  ~~~sh
  esphome upload --file guition-esp32-s3-4848s040.ota.bin --device <panel-ip> --ota-port 3232
  ~~~

  Never send the factory image over Wi-Fi.

**From source.** Use the pinned ESPHome version in `.github/esphome.env` (2026.11.1):

~~~sh
npm ci
python3 scripts/build.py www
cd builds && esphome -s firmware_version v1.6.2-v2.3 \
  -s espdesktop_component_url file://$(cd .. && pwd) \
  -s mdi_font_file $(cd .. && pwd)/common/assets/fonts/espdesktop-icons-1.ttf \
  compile guition-esp32-s3-4848s040.factory.yaml
~~~

The images are written to `builds/.esphome/build/espdesktop-4848s040/build/`. More detail (checks,
recovery): [SPOTIFY-POPUP.md](SPOTIFY-POPUP.md).

**Updates.** This firmware never installs an official build over itself: its update check points at a
manifest that does not exist, so "Check for update" finds nothing. Watch the fork's releases page and
install new versions by hand. To go back to stock, install the official `v1.6.2` image the same way.

**Debug tools (developers only).** The fork has HTTP endpoints for screenshots, simulated touches and
state (`/api/v1/debug/*`). They have no authentication, so they are **not** in any published build or
release. To use them on a development panel on a network you trust, uncomment the `debug_remote` line in
`builds/spotify-popup.yaml` and build that file. Never share an image built that way.

## The computer side

The panel shows what a desktop companion sends. The stock macOS and Windows apps from upstream do not send
the fork's music or info data; the companions on the
[`v2-linux-companion`](https://github.com/Ivan1Rev/espdesktop/tree/v2-linux-companion) branch do.

**Linux (used and tested with this fork).** Run it from that branch (`python3 linux/run.py`, see
`linux/README.md`) and pair it with the panel as usual. It also adds Hyprland support (window switching,
lock, keyboard shortcuts via `ydotool`), sound and PC-stat cards.

- Music: every MPRIS player is followed. For the heart, Up next and Spotify's own lyrics, install
  [Spicetify](https://spicetify.app/) and the companion's extension (`linux/spicetify/README.md`):

  ~~~sh
  python3 linux/tools/install_spicetify_extension.py
  spicetify config extensions espdesktop-nowplaying.js
  spicetify apply      # with Spotify closed
  ~~~

  `~/.config/espdesktop-companion/media.json` can pin or ignore players.
- Info feeds, only in the Linux companion, set in `~/.config/espdesktop-companion/feeds.json` (written with
  defaults on the first start; see `linux/README.md`):
  - weather from [Open-Meteo](https://open-meteo.com) (free, no account). The place is `weather.label`,
    `latitude` and `longitude`; the default is London;
  - calendar from your own iCal links (`calendar.ics_urls`, empty by default);
  - the TradingView-style chart from Yahoo / Binance public data (a generic starter list of symbols; set your
    own in `trading.symbols`);
  - Claude usage, read from a file written by `linux/tools/claude_usage_statusline.py` (a Claude Code status
    line);
  - performance extras (GPU, download) and the computer screen's brightness and night light.

**Windows and Mac: written, not yet tested on real hardware.** Both apps on that branch have music (now
playing) support: Windows reads its own media controls, the Mac app reads Now Playing through the bundled
[mediaremote-adapter](https://github.com/ungive/mediaremote-adapter) (AppleScript fallback). Lyrics come
from LRCLIB; there is no heart or Up next. Neither has been run on a real Windows PC or Mac yet, and no
Windows or Mac builds are published here. To build and test them yourself:

- Windows (see `windows/README.md`; .NET 10 SDK, Node.js, Python 3):

  ~~~powershell
  npm ci
  dotnet run -c Release --project windows/EspDesktop.Tests
  dotnet run -c Release --project windows/EspDesktop
  ~~~

- Mac (see `macos/EspDesktop/README.md`; macOS 13+, `brew install cmake` for the adapter):

  ~~~bash
  cd macos/EspDesktop
  ./Run\ EspDesktop.command                      # quick local run
  ALLOW_ADHOC=1 ./Packaging/build_standalone.sh   # app bundle in .build/standalone
  ~~~

## Credits and license

- [jtenniswood/espdesktop](https://github.com/jtenniswood/espdesktop) (EspDesktop) by James Tenniswood and
  contributors: everything this fork is built on.
- [jdnla](https://github.com/jdnla): the Linux companion, from the `companion-platform` branch of
  [jdnla/espdesktop](https://github.com/jdnla/espdesktop) (upstream pull request #646, not merged at the time
  of writing). The `v2-linux-companion` branch is that work plus this fork's additions.
- [mediaremote-adapter](https://github.com/ungive/mediaremote-adapter) by Jonas van den Berg and contributors
  (BSD 3-Clause), used by the Mac companion on the `v2-linux-companion` branch.
- License unchanged: see [LICENSE](LICENSE) and [NOTICE](NOTICE).

The upstream README follows.

---

# EspDesktop

**Turn a small touchscreen into a dedicated controller for your Mac or Windows PC.**

![EspDesktop touchscreen showing Mac app tiles beside a keyboard](docs/public/images/espdesktop-desk.jpg)

EspDesktop pairs an affordable ESP32 touchscreen with a companion app on your computer. Use the display to launch approved apps, open folders and websites, run keyboard shortcuts, and lock your computer.

Set up the display from a normal web browser.

The [Windows app](https://espdesktop.com/windows) supports Intel, AMD, and Arm PCs.

**Documentation and setup guides:** [espdesktop.com](https://espdesktop.com/)

## What You Can Control

- **Applications** — launch only the apps you approve in EspDesktop.
- **App keyboard shortcuts** — open an app-specific page of controls for common actions, or create your own keyboard shortcuts.
- **Apple Shortcuts** — run a workflow from the Mac’s Shortcuts app with a tap, or group several workflows on a dedicated page. Your Mac must be unlocked. [Set up Apple Shortcuts](https://espdesktop.com/mac-controls/apple-shortcuts).
- **OBS Studio** — switch scenes, mix audio, and control recording and streaming on Mac and Windows with a compatible release. [Set up OBS Studio controls](https://espdesktop.com/obs-studio).
- **Lock Machine** — lock your computer with a tap on the display.
- **File folders** — open an approved folder with a tap.
- **Websites** — open `http://` and `https://` links in your default browser.

You can organise controls into subpages, resize and rearrange cards, change icons and colours, and back up or restore the layout from the display’s built-in editor. Apple Shortcuts and OBS Studio controls are available in [EspDesktop v1.4.1](https://github.com/jtenniswood/espdesktop/releases/tag/v1.4.1).

<img src="docs/public/images/espdesktop-slack-subpage.jpg" alt="EspDesktop touchscreen showing a Slack subpage with keyboard shortcuts for messages, search, and unread chats" width="600">

## How It Works

1. **Install EspDesktop firmware** on a supported touchscreen from Chrome or Edge.
2. **Connect the display to 2.4 GHz WiFi.**
3. **Install EspDesktop** for [macOS](https://espdesktop.com/macos) or [Windows](https://espdesktop.com/windows).
4. **Pair the computer and display.** Select the display in EspDesktop and enter its pairing code.
5. **Approve access.** Choose the applications and folders the display may use. Follow the [permissions guide](https://espdesktop.com/mac-controls/security) to enable keyboard shortcuts and Lock Machine.
6. **Build your control surface.** Add Companion cards and arrange them from the display's web page.

Start with the [firmware installation steps](https://espdesktop.com/screens/4848s040#install), then follow the setup steps for your computer. On macOS, install the firmware and companion app from the same EspDesktop release.

## Designed to Stay Narrow

EspDesktop connects to the paired display on your local network and limits it to a small set of defined actions.

- Pairing uses a temporary code, a credential stored on your computer, and a check of the display’s certificate.
- Applications and folders must be approved on your computer before the display can use them.
- Folder paths stay on your computer. The display receives only a friendly name and an anonymous identifier.
- Web cards accept only `http://` and `https://` links.
- The connector does not run shell commands or accept incoming network connections on your computer.

Pair on a trusted local network and remove a display from EspDesktop before replacing or re-pairing it.

## What You Need

- A 4-inch Guition ESP32-S3 4848S040 touchscreen
- A USB-C data cable for the first firmware install
- Chrome or Edge for browser-based flashing
- A 2.4 GHz WiFi network shared by the display and computer
- An Apple silicon Mac running macOS 13 or newer, or an Intel, AMD, or Arm PC running Windows build 22000 or later

The 4848S040 panel is available from AliExpress ([US](https://s.click.aliexpress.com/e/_c3qyIYL7) or [Global](https://s.click.aliexpress.com/e/_c4m73SzH)). A compatible [3D-printable stand is available on MakerWorld](https://makerworld.com/en/models/3592833-espdesktop-4inch-screen-stand#profileId-4115394).

## Project Links

- [Install EspDesktop firmware](https://espdesktop.com/screens/4848s040#install)
- [Download EspDesktop for your computer](https://espdesktop.com/download)
- [Supported display](https://espdesktop.com/screens/4848s040)
- [Touchscreen controls](https://espdesktop.com/#what-you-can-control)
- [Code signing policy](https://espdesktop.com/reference/code-signing)
- [Companion compatibility](https://espdesktop.com/reference/companion-compatibility)
- [Report a bug or request a feature](https://github.com/jtenniswood/espdesktop/issues)

## Development

The repository contains the display firmware and the macOS and Windows apps. See [DEVELOPERS.md](DEVELOPERS.md) for the development workflow and [macos/EspDesktop/README.md](macos/EspDesktop/README.md) and [windows/README.md](windows/README.md) for platform build and packaging details.

After changing card configuration, the web setup page, or generated device files, run:

- `npm run check:product`
- `npm run check:fast`
- `npm run check:web-browser-smoke`
- `npm run docs:build`

## License

EspDesktop is licensed under the [Apache License 2.0](LICENSE). You may use, modify, and distribute it, including for commercial purposes, subject to the license terms. The EspDesktop name and logos are not granted under this software license.

Required notice: see [NOTICE](NOTICE).

## Support This Project

If EspDesktop is useful to you, you can support ongoing development by buying me a coffee.

<a href="https://www.buymeacoffee.com/jtenniswood">
  <img src="https://cdn.buymeacoffee.com/buttons/v2/default-yellow.png" alt="Buy Me A Coffee" height="60" style="border-radius:999px;" />
</a>
