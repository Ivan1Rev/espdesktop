---
title: EspDesktop Widget Cards
description: Add a Spotify, Timer, Games & tools, Clock, Analog clock, Date or Weather widget to the touchscreen.
---

# Widget cards

Widget cards are drawn by the panel itself. A tap opens a full-screen pop-up on the touchscreen instead of
running something on the computer (the clocks and the date show information only, for now). They need the panel firmware of this fork (the stock firmware shows them as
unavailable cards and keeps them in the saved layout).

| Widget | On the card | A tap opens |
| --- | --- | --- |
| **Spotify** | Album cover, song title and artist; on a wide card also "SPOTIFY · PLAYING" and a progress line. "Nothing playing" when Spotify is closed. | The Spotify player: cover, title, artist, seek bar, previous, play or pause, next, lyrics and "Up next". |
| **Timer** | A timer icon and "Timer". While the countdown runs it shows the time left (for example **4:59**), and **Done** when it has finished. | The timer and stopwatch. |
| **Games & tools** | A gamepad icon and "Games & tools". | The launcher with the calculator and the timer. |
| **Clock** | The time, large, with seconds, AM / PM and the date if you want them. | Nothing yet (the calendar, once the panel has one). |
| **Analog clock** | A clock face with hands; a red second hand if you want it. On a wide card, also the date. | Nothing yet (the calendar, once the panel has one). |
| **Date** | Today as a calendar leaf: the weekday in red, the day of the month large, the month under it. | Nothing yet (the calendar, once the panel has one). |
| **Weather** | The weather icon and temperature for the place set in the Linux companion; on a wide card also "Sunny · 26° / 18°" and tomorrow's weather, on a 2 x 2 card yesterday, today and tomorrow. | The forecast: the temperature now, yesterday, today and tomorrow (high, low, chance of rain) and the next hours. |

## Add a widget

1. In the display editor, open **Layout** and select an empty tile on Home or in a subpage.
2. In **Choose Card**, scroll to **Widgets on the panel** and choose **Spotify**, **Timer**, **Games & tools**,
   **Clock**, **Analog clock**, **Date** or **Weather**.
3. Change the settings if you want (see below), then select **Save**.

To make the Spotify widget wide, drag the corner of the card over the tile next to it, like any other card.

When you select a Spotify or Timer widget in the editor, the screen preview shows a picture of the pop-up it opens on
the panel. Select **Back to the layout** (or the round button at the top left) to return to the cards.

## Spotify widget

The song, the cover and the controls come from the computer:

- **Linux** with the EspDesktop Linux companion and its Spotify extension (installed with Spicetify into the Spotify
  desktop app). This is the only companion that sends the song today.
- The panel side does not depend on the computer: a companion for another system that sends the same messages
  would work without any change to the panel.

Settings:

- **Also open this app on the computer**: choose your Spotify app card. A tap then also opens Spotify on the
  computer, but only when Spotify is not running yet; when it is running, a tap only opens the player on the panel.
- **Custom Colours** replaces the dark green of the card.

The progress line moves every few seconds, not continuously: the panel redraws as little as it can.

### Spotify on an app card

An **Applications** card for Spotify can open the same player. Open its settings and set **Pop-up on the panel** to
**Spotify player**. A tap then opens the player instead of the app's shortcut page. The shortcut page stays saved:
select the card in the editor and choose **Edit the shortcut page** in the preview.

## Timer widget

The timer itself is the panel's timer pop-up (presets of 1, 5, 10 and 25 minutes, plus or minus one minute, pause,
reset, and a stopwatch). It keeps counting when the pop-up is closed. When the time is up, the pop-up opens by
itself with "Time's up"; closing it clears **Done** from the card.

The card's label is shown while the timer is idle. Leave it empty for "Timer".

## Games & tools widget

Opens the launcher. The calculator and the timer are there today; games are planned.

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

Today's date as a calendar leaf: "WED" in red, the day of the month in large numbers and the month underneath
("December 2026" on a wide card). It has no settings. A tall or 2 x 2 card shows a very large number.

## Weather widget

The weather comes from the **Linux companion** on your computer. It asks [Open-Meteo](https://open-meteo.com) for
the forecast every 15 minutes (free, no account or key) and sends it to the panel; the panel itself never goes on
the internet for it. Without the companion (or before its first forecast) the card shows a crossed-out cloud and
**No weather data**.

On the card:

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

**Screen**, **Clock Bar**, **Show weather** puts the weather icon, the temperature and the place at the left of the
clock bar on the home pages. **Centre the time** moves the time to the middle of the bar. Both are off by default;
on folder and app pages the bar keeps showing their title instead.

## How often the clocks redraw

The panel redraws only what changed: the seconds once a second, the time once a minute, the date once a day. It
stops while the screen is off, while the clock screensaver shows, while a pop-up covers the cards and while the
card's page is not shown, and catches up as soon as the card is visible again. While the screensaver dims the
screen the seconds are hidden.

The clocks and the date are drawn in English (weekday and month names), whatever the panel's language.

## A page of widgets

Widgets fit well on a page of their own: add a page with **+** in the **Pages** row above the preview (see
[Several home pages](/features/home-pages)), then add a wide clock, an analog clock, the date, **Timer** and
**Games & tools** to it. Widgets you already placed elsewhere can be moved there with **Move to Page** in the card's
right-click menu.
