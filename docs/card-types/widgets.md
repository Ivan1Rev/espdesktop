---
title: EspDesktop Widget Cards
description: Add a Music, Timer, Games & tools, Clock, Analog clock, Date, Weather, Performance, Settings or Layouts widget to the touchscreen.
---

# Widget cards

Widget cards are drawn by the panel itself. A tap opens a full-screen pop-up on the touchscreen instead of
running something on the computer. They need the panel firmware of this fork (the stock firmware shows them as
unavailable cards and keeps them in the saved layout).

| Widget | On the card | A tap opens |
| --- | --- | --- |
| **Music** | A music-note icon (three small bars on it while a song plays). No text. Optionally the album cover and the song instead. | The player: cover, title, artist, where it plays (Spotify, SoundCloud, YouTube Music...), seek bar, previous, play or pause, next, lyrics, and with Spotify the heart and "Up next". |
| **Timer** | A timer icon and "Timer". While the countdown runs it shows the time left (for example **4:59**), and **Done** when it has finished. | The timer and stopwatch. |
| **Games & tools** | A gamepad icon and "Games & tools". | The launcher with four games, the calculator, the timer and the calendar. |
| **Clock** | The time, large, with seconds, AM / PM and the date if you want them. | The calendar. |
| **Analog clock** | A clock face with hands; a red second hand if you want it. On a wide card, also the date. | The calendar. |
| **Date** | Today as a calendar leaf: the weekday in red, the day of the month large, and your next event (or the month). On a wide card, the next two events. | The calendar: the month, previous and next month, and the next three events. |
| **Performance** | CPU, GPU and memory load as bars with percentages and the CPU temperature (wide card); the CPU load with a one-minute graph (small card); four small graphs (2 x 2). | **This PC**: one-minute graphs of CPU, GPU, memory and network, plus disk, download, upload and fan. |
| **Weather** | Today's temperature, large, with a small weather icon and the place under it. **Show details** adds the wording, today's high and low, tomorrow (wide card) and three days (2 x 2). | The forecast: the temperature now, yesterday, today and tomorrow (high, low, chance of rain) and the next hours. |

## Add a widget

1. In the display editor, open **Layout** and select an empty tile on Home or in a subpage.
2. In **Choose Card**, **Widgets on the panel** is the first group: choose **Music**, **Timer**, **Games & tools**,
   **Clock**, **Analog clock**, **Date**, **Weather**, **Performance** or **Settings**.
3. Change the settings if you want (see below), then select **Save**.

To make a widget wide, drag the corner of the card over the tile next to it, like any other card.

When you select a widget that opens a pop-up (Music, Timer, Settings, Clock, Analog clock, Date, Weather and
Performance), the screen preview shows a picture of that pop-up with sample values. Select **Back to the layout** (or
the round button at the top left) to return to the cards.

## Music widget

The Music widget (called Spotify before) shows what plays on the computer, from any player the desktop companion
follows, and a tap opens the player on the panel.

On the card: by default only a music-note icon (our own rounded red-pink square with a white note). While a song
plays, three small bars appear on the icon; there is no title, no cover and no text, playing or not. Under
**Card shows** you can choose **Album cover and song** instead: the rounded cover with the title under it (and on a
wide card the source, "SOUNDCLOUD · PLAYING", the artist and a progress line) on a dark green card.

The player shows the cover full screen with the title, "Artist · Album", the seek bar and, between the two times,
where the song plays ("Spotify", "SoundCloud", "YouTube Music", "Apple Music", or the browser's name). Only the buttons
the player offers are shown: the heart and **Up next** need Spotify on Linux with its extension; previous, next and
seek are dimmed when a player does not allow them. Lyrics open from the button at the left: Spotify's own lyrics, or
for other players [LRCLIB](https://lrclib.net) (free, no account; time-synced when available).

Where the song comes from:

**Linux.** The Linux companion follows every player that announces itself to the desktop (MPRIS): Spotify,
SoundCloud, YouTube Music, Apple Music and other sites in Firefox, Chromium, Chrome, Brave and other browsers, Tidal
apps, Cider, VLC, Elisa, mpv and more. If several play, it follows the one that started last, and keeps it while
paused. For a browser tab the source is the site when the browser tells it (the page address or where the cover
comes from), otherwise the browser's name. Spotify with the companion's Spotify extension (installed with Spicetify)
adds the heart, Up next, Spotify's lyrics and exact seeking. To always follow one player, or never follow one, edit
`~/.config/espdesktop-companion/media.json` (see the Linux companion's README): `"pinned_player": "firefox"`,
`"ignored_players": ["vlc"]`.

**Windows.** The Windows companion (EspDesktop for Windows) sends the Music widget whatever Windows shows in its own media controls: Spotify, Apple Music, iTunes, Media Player, VLC, Tidal, Deezer and other apps, and browser tabs (Edge, Chrome, Firefox, Brave, Opera, Vivaldi) playing SoundCloud, YouTube Music, YouTube and other sites. If several play, it follows the one Windows treats as current, else the one that started last, and keeps it while paused. The source shown is the app's name, or for a browser tab the site when the song's title names it (otherwise the browser's name). Play/pause, previous, next and seek work when the app offers them (also while Windows is locked); the heart and Up next are not available from Windows. Lyrics come from LRCLIB when the lyrics view opens (time-synced when available). Turn it off in the Windows app under **Display → Windows integration → Show what's playing on the display**.

**macOS.** The Mac companion (EspDesktop for Mac) sends the Music widget whatever macOS shows under Now Playing in Control Centre: Apple Music, Spotify, TIDAL, Deezer, Amazon Music, VLC, Podcasts and other apps, and browser tabs (Safari, Chrome, Edge, Firefox, Arc, Brave) playing SoundCloud, YouTube Music, YouTube and other sites. It reads Now Playing through a small bundled helper (the MediaRemote adapter), which works on macOS 13 through 26; if macOS ever blocks it, the app falls back to AppleScript and then follows only Apple Music and Spotify (macOS asks once for permission to control them). It follows the player macOS treats as current. The source shown is the app's name, or an installed web app's name (for example YouTube Music added to the Dock); for a browser tab it is the browser's name, because macOS does not say which site is playing. Play/pause, previous, next and seek work when the player offers them; the heart and Up next are not available from a Mac. Lyrics come from LRCLIB when the lyrics view opens (time-synced when available). Turn it off in the Mac app under **Settings → Displays → Show What's Playing**.

The panel side is the same for every computer: it shows what the companion sends.

Settings:

- **Card shows**: **Music icon only** (default) or **Album cover and song**.
- **Also open this app on the computer**: choose your music app's card (for example Spotify). A tap then also opens
  the app on the computer, but only when no player is running yet; when one is, a tap only opens the player on the
  panel.
- **Custom Colours** changes the card's colour.

### The player on an app card

An **Applications** card for Spotify can open the same player. Open its settings and set **Pop-up on the panel** to
**Music player**. A tap then opens the player instead of the app's shortcut page. The shortcut page stays saved:
select the card in the editor and choose **Edit the shortcut page** in the preview. The other pop-ups an app card can
open are described in [App pop-ups](/mac-controls/app-pop-ups).

## Timer widget

The timer itself is the panel's timer pop-up (presets of 1, 5, 10 and 25 minutes, plus or minus one minute, pause,
reset, and a stopwatch). It keeps counting when the pop-up is closed. When the time is up, the pop-up opens by
itself with "Time's up"; closing it clears **Done** from the card.

The card's label is shown while the timer is idle. Leave it empty for "Timer".

## Games & tools widget

Opens the launcher: four games (Merge, Snake, Tic-tac-toe and Pairs), the calculator, the timer and the calendar. See
[Games and tools](/features/games).

## Clock widget

The time in the panel's timezone (**Screen**, **Time** in the display editor). Settings:

- **Show seconds**: the seconds tick next to the time (on a wide card) or under it (on a one-tile card).
- **Show AM / PM (12-hour time)**: the 12-hour time with AM or PM, whatever the panel's clock format is. Without it
  the clock follows **Screen**, **Time**, **Clock Format** (12-hour or 24-hour).
- **Hide the date**: no date line. The date reads "Wednesday 2 December" on a wide card and "Wed 2 Dec" on a
  one-tile card.

Every card size works: the clock picks the largest text that fits, so a wide card looks like the clock in the picture
of the home page, and a 2 x 2 card shows a very large time.

## Analog clock widget

A round face with twelve marks, an hour and a minute hand. Settings:

- **Show seconds**: a red second hand and a red centre. Without it the hands move once a minute.
- **Hide the date (wide card)**: a wide card shows the weekday and the date next to the face; this setting hides it.

## Date widget

Today's date as a calendar leaf: "WED" in red and the day of the month in large numbers. Under it the next event of
today or tomorrow ("Dentist 16:30", "Tomorrow: Gym"), or the month when there is none. A wide card puts the leaf on
the left (with the month) and the next two events on the right, each with "Today · 16:30" under its title. A tall
or 2 x 2 card shows a very large number. It has no settings.

Events come from the calendar link set in the Linux companion (see [The calendar](#the-calendar) below). Without
one the widget shows the month, and a wide card says "Calendar not set up".

## The calendar

A tap on a **Date**, **Clock** or **Analog clock** widget, or **Calendar** in **Games & tools**, opens the calendar
pop-up:

- the month (for example "December 2026") with round buttons to go to the previous and next month;
- the month grid with the weekday initials, today in a red circle (in the current month only) and a small dot under
  the days that have events;
- under it, up to three rows with the next events: a coloured bar (one colour per calendar), the title, and
  "Today · 16:30 – 17:15", "Tomorrow · 17:30" or "Fri 4 Dec · all day".

Going to another month works on the panel alone; it also asks the companion for that month's events (the dots and
the first events of that month). Every new opening starts at today's month.

**First day of the week**: **Settings**, **Calendar** on the web page (Monday or Sunday; Monday by default).

### Add your calendar

The events come from the **Linux companion** on your computer, which reads iCal links (the "secret address in iCal
format" of a Google calendar, a webcal or https link of other services, or a local `.ics` file) every 15 minutes and
sends the panel only what it shows. Put up to eight links in `~/.config/espdesktop-companion/feeds.json`:

```json
"calendar": { "enabled": true, "ics_urls": ["https://calendar.google.com/calendar/ical/.../basic.ics"] }
```

and restart the companion. Without a link the calendar shows the month and says **Not set up**; without the
companion it says **No calendar connected**. The panel never goes on the internet for it.

## Performance widget

The computer's load, from the desktop companion:

- **Wide**: rows **CPU**, **GPU** and **RAM**, each with a thin bar in its colour (blue, violet, mint) and the
  percentage, and the CPU temperature large at the right. Rows without data are left out (two rows when the
  computer reports no graphics card); without a temperature the right side shows the network rate instead.
- **One tile**: the CPU load large, a small graph of the last minute under it, and "Processor".
- **2 x 2**: four small tiles (CPU, GPU, memory, network), each with its value and a graph.

The values update every two seconds. GPU load, temperatures, memory in GB, the download and upload rates and the
fan come from the **Linux companion** (its `perf` feed in feeds.json, on by default); the macOS and Windows companions
send CPU, memory, disk and the network total, which the widget shows on its own.

A tap opens **This PC**: four tiles with the last 60 seconds as graphs (CPU with its name and temperature, GPU with
its temperature and memory, memory "11.2 of 31.2 GB", network download rate), and a strip with disk use, download,
upload and fan speed. A tile the computer has no data for says "Not available from this computer". The graphs keep
the last minute even while the pop-up is closed, so they are full when you open it.

The stock **Stats** cards (for example a "Processor" card showing "% used") keep working next to it.

## Weather widget

The weather comes from the **Linux companion** on your computer. It asks [Open-Meteo](https://open-meteo.com) for
the forecast every 15 minutes (free, no account or key) and sends it to the panel; the panel itself never goes on
the internet for it. Without the companion (or before its first forecast) the card shows a crossed-out cloud and
**No weather data**.

On the card (every size): today's temperature, large, and one small line under it with a small weather icon and the
place (today's high and low when the companion sends no place). That is all by default.

Turn on **Show details** in the widget's settings for more:

- **One tile**: the weather icon, the temperature and one word ("Sunny").
- **Wide**: the icon, the temperature with its unit, "Sunny · 26° / 18°" (today's high and low) and, at the right,
  tomorrow's icon and high.
- **2 x 2**: the same, and a row with yesterday, today and tomorrow under it.

A tap opens the forecast: the place, "Sunny · feels like 25°", the temperature now, three boxes for yesterday,
today and tomorrow (icon, high and low, wording and chance of rain) and a strip with the next hours ("Now", then
every two hours). The round button at the top right asks the companion for a fresh forecast; the line under the
place says "Updating..." until it arrives.

If the panel has not heard from the companion for more than two hours, the values stay on the card but are dimmed
and marked "old" (for example "3 h old"), so an old temperature never looks current.

### Choose the place

The place is a setting of the Linux companion, not of the panel. The companion keeps it in
`~/.config/espdesktop-companion/feeds.json` (created the first time it starts). Edit the `weather` part, then
restart the companion:

```json
"weather": {
  "enabled": true,
  "label": "London",
  "latitude": 51.5072,
  "longitude": -0.1276,
  "unit": "C",
  "interval_seconds": 900
}
```

- `label` is the name shown on the panel (any text up to 48 characters).
- `latitude` and `longitude` say where the forecast is for (look your town up on a map; north and east are positive).
- `unit` is `C` or `F`.
- `"enabled": false` stops the weather requests altogether.

### Weather in the clock bar

**Screen**, **Clock Bar**, **Weather and music**, **Show weather** puts the weather icon, the temperature and the
place at the left of the clock bar on the home pages. **Show a music note while music plays** (same group) puts a
small pink note left of the Wi-Fi icon while any player plays. The editor's preview bar shows both as samples. **Centre the time** moves the time to the middle of the bar. Both are off by default;
on folder and app pages the bar keeps showing their title instead.

## Settings widget

A gear card labelled **Settings** (or the card's own label). A tap opens the panel's settings pop-up:

- **Brightness**: drag the slider to set the brightness. This is the same setting as **Manual** in
  **Screen**, **Backlight** on the web page: dragging it switches the backlight to Manual mode. The level shows
  while you drag and is saved once when you lift your finger. **Match my computer screen** makes the panel follow the
  brightness of the computer's screen instead (see [Backlight](/features/backlight#follow-the-computer)); while it is
  on, the slider shows the computer's level and cannot be dragged.
- **Warm light**: tints the whole screen warmer, like a night light (0 is off, 100 a warm lamp). **Follow computer
  night light** uses the computer's night light instead. The Guition 4848S040 only.
- **Top bar**: opens a list of switches for what the clock bar shows: the time, seconds, AM / PM, the time in the
  middle, the weather, the now-playing icon and the network icon. The bar changes as soon as the pop-up closes.

- **Layouts**: shows the layout you are using and opens your saved layouts (see below).

Every switch here is the same setting as on the web page, so both always agree. With **Pull down for settings**
(**Screen**, **Clock Bar**) a swipe down from the clock bar of a home page opens the same pop-up.

## Layouts widget

A grid card labelled **Layouts**. A tap opens your saved layouts on the panel: tap one to switch to it, hold one to
delete it, or save what is on the screen under a new name. A layout is the cards and pages only, never the settings.
See [Saved layouts](/features/layouts).

## How often the clocks redraw

The panel redraws only what changed: the seconds once a second, the time once a minute, the date once a day. It
stops while the screen is off, while the clock screensaver shows, while a pop-up covers the cards and while the
card's page is not shown, and catches up as soon as the card is visible again. While the screensaver dims the
screen the seconds are hidden.

The clocks and the date are drawn in English (weekday and month names), whatever the panel's language.

## A page of widgets

Widgets fit well on a page of their own: add a page with **+** in the **Pages** row above the preview (see
[Several home pages](/features/home-pages)), then add a wide clock, an analog clock, the date, the weather, a wide
**Performance** widget and **Games & tools** to it. Widgets you already placed elsewhere can be moved there with **Move to Page** in the card's
right-click menu.
