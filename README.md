# ESP Desktop V2 (unofficial fork)

This is an **unofficial fork** of [jtenniswood/espdesktop](https://github.com/jtenniswood/espdesktop)
(EspDesktop), based on its release `v1.6.2`. It adds full-screen pop-ups ("sheets"), a Spotify player
with lyrics, and widget cards to the **Guition ESP32-S3-4848S040** (4", 480 x 480) panel. Nothing here
is supported by the upstream project; please do not report problems with this fork upstream.

- Branch `v2` (this branch): the firmware and its web editor.
- Branch [`v2-linux-companion`](https://github.com/Ivan1Rev/espdesktop/tree/v2-linux-companion): the Linux
  companion with the Spotify bridge (see "Spotify on the panel" below).
- Releases: [github.com/Ivan1Rev/espdesktop/releases](https://github.com/Ivan1Rev/espdesktop/releases)

## What V2 adds

- **Sheets:** full-screen glass-style pop-ups with one shared look (title row, close / back button,
  dithered gradient background). Swipe right from the left edge to go back.
- **Tools launcher:** a grid of the built-in tools (today the calculator and the timer).
- **Calculator:** a full-screen calculator (percent, sign, backspace, repeated "=", up to 9 digits).
- **Timer and stopwatch:** presets, +/- one minute, pause / resume; it keeps counting while closed and
  opens a "Time's up" sheet when it ends.
- **Spotify player:** the album cover fills the screen with a frosted panel showing title, artist and
  album, a seek bar you can drag, previous / play-pause / next and like. Tap the cover to hide the panel
  and see the whole cover.
- **Up next:** the next songs in the Spotify queue; tap a row to play it.
- **Lyrics:** time-synced lyrics that follow the song (Spotify's own lyrics, else LRCLIB), with a small
  player strip; plain lyrics when no timing is available.
- **Widget cards:** in the web editor's card picker, under "Widgets on the panel":
  - *Spotify*: the cover and song on the card; a tap opens the player (and starts Spotify on the computer
    when it is not running).
  - *Timer*: the time left shows on the card; a tap opens the timer.
  - *Games & tools*: opens the tools launcher.
  - *Clock*: a large digital clock, with optional seconds, AM / PM and date; it picks the biggest size
    that fits the card.
  - *Analog clock*: a clock face with hands (optional second hand); wide cards show the day and date
    beside it.
  - *Date*: weekday, day number and month.
  - *Weather*: current conditions, today's high / low and, on bigger cards, a few hours or days ahead; a
    tap opens the forecast. It shows "No weather data" until the Linux companion sends some, and dims
    old data.
- **Weather forecast pop-up:** now, feels-like, the next hours and the next days, with a refresh button.
- **Several home pages:** up to five home pages; swipe left / right between them, with page dots at the
  bottom. In the web editor: a "Pages 1 2 3 +" row to add, reorder and delete pages, and "Move to Page"
  on a card's menu.
- **App card pop-up:** an app card can also open the Spotify player when tapped ("Pop-up on the panel");
  when Spotify is already running the tap only opens the player.
- **Clock bar options:** seconds, AM / PM, a centred time, the weather (icon, temperature and place),
  and a small green note while a song plays.
- **Card content centring** option for icon + label cards.
- **Auto-open player** on a new song (panel setting, off by default).

All new settings default to off or to the stock behaviour. Planned but **not built yet**: games, the
calendar pop-up (clock and date cards are not tappable until it exists), performance and settings widgets,
Claude usage and TradingView pop-ups (some of these names already appear in the card contract).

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
cd builds && esphome -s firmware_version v1.6.2-v2.2 \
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

## Spotify on the panel

The panel side works with any companion that sends the now-playing data. Today only the **Linux companion**
on the [`v2-linux-companion`](https://github.com/Ivan1Rev/espdesktop/tree/v2-linux-companion) branch does
(the stock macOS and Windows apps do not send it).

1. Run the Linux companion from that branch (`python3 linux/run.py`, see `linux/README.md`) and pair it
   with the panel as usual. It also adds Hyprland support (window switching, lock, keyboard shortcuts via
   `ydotool`), sound and PC-stat cards.
2. Install [Spicetify](https://spicetify.app/) and the companion's extension
   (`linux/spicetify/README.md`):

   ~~~sh
   python3 linux/tools/install_spicetify_extension.py
   spicetify config extensions espdesktop-nowplaying.js
   spicetify apply      # with Spotify closed
   ~~~

3. Add a Spotify widget card (or set "Pop-up on the panel" on a Spotify app card) in the panel's web editor.

**Weather on the panel** also comes from the Linux companion (its "info feeds", using
[Open-Meteo](https://open-meteo.com): free, no account). It starts on its own once the panel asks for
weather (a weather card, or "Show weather" in the clock bar settings). The companion also has PC
performance and display (brightness / night light) feeds for widgets that are not built on the panel yet.
The weather feed's place is set in the companion's config,
`~/.config/espdesktop-companion/feeds.json` (`weather.label`, `latitude`, `longitude`); the default is
London.

## Credits and license

- [jtenniswood/espdesktop](https://github.com/jtenniswood/espdesktop) (EspDesktop) by James Tenniswood and
  contributors: everything this fork is built on.
- [jdnla](https://github.com/jdnla): the Linux companion, from the `companion-platform` branch of
  [jdnla/espdesktop](https://github.com/jdnla/espdesktop) (upstream pull request #646, not merged at the time
  of writing). The `v2-linux-companion` branch is that work plus this fork's additions.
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
