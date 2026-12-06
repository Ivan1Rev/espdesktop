---
title: EspDesktop Widget Cards
description: Add a Spotify, Timer or Games & tools widget that opens a pop-up on the touchscreen.
---

# Widget cards

Widget cards are drawn by the panel itself. A tap opens a full-screen pop-up on the touchscreen instead of
running something on the computer. They need the panel firmware of this fork (the stock firmware shows them as
unavailable cards and keeps them in the saved layout).

| Widget | On the card | A tap opens |
| --- | --- | --- |
| **Spotify** | Album cover, song title and artist; on a wide card also "SPOTIFY · PLAYING" and a progress line. "Nothing playing" when Spotify is closed. | The Spotify player: cover, title, artist, seek bar, previous, play or pause, next, lyrics and "Up next". |
| **Timer** | A timer icon and "Timer". While the countdown runs it shows the time left (for example **4:59**), and **Done** when it has finished. | The timer and stopwatch. |
| **Games & tools** | A gamepad icon and "Games & tools". | The launcher with the calculator and the timer. |

## Add a widget

1. In the display editor, open **Layout** and select an empty tile on Home or in a subpage.
2. In **Choose Card**, scroll to **Widgets on the panel** and choose **Spotify**, **Timer** or **Games & tools**.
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
