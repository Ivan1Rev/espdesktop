---
title: App Pop-ups on the Touchscreen
description: Make an Applications card open a pop-up on the panel as well as the app on your computer.
---

# App pop-ups

An **Applications** card opens its app on your computer. It can also open a full-screen pop-up on the touchscreen
at the same time. You choose the pop-up per card. Every card starts with **Off**, so nothing changes until you pick one.

## Choose a pop-up

1. In the display's web editor, select the app card.
2. In its settings, open **Pop-up on the panel** and pick one:

| Choice | What the panel shows after a tap |
| --- | --- |
| **Off (only open the app)** | Nothing new. The card works as before. |
| **App pop-up** | The app's icon and name, whether it is in front on your computer, and tiles for its shortcuts. |
| **Spotify player** | The Spotify player (see [Widget cards](/card-types/widgets#spotify-on-an-app-card)). |
| **Claude usage** | How much of your Claude limits you have used. |
| **TradingView chart** | A candle chart of a symbol with a price scale; tap the chart for the timeframe and symbol buttons. |

3. Save. While the card is selected, the screen preview shows a picture of its pop-up. Choose **Back to the layout**
   or the round button at the top left to go back to the cards.

The app still opens or comes to the front on the computer, on macOS, Windows and Linux. When the computer is locked or
the companion is not connected, the tap does what an ordinary app card does and no pop-up opens. Close a pop-up with the
round button at the top left, or swipe right from the left edge.

A card that owns a shortcut page no longer opens that page with a tap once it has a pop-up. The page stays saved: select
the card and choose **Edit the shortcut page** in the preview.

## App pop-up

- **Top:** the app's own icon (when the card shows it) and the card's name. Under the name, **In front on your
  computer** while the companion reports the app in front, or **Opened on your computer** right after your tap.
- **Shortcut tiles:** the first four cards of the app's shortcut page, in the order they have there. A tile does exactly
  what its card does. To change them, edit the shortcut page. Without a shortcut page there are no shortcut tiles.
- **Bring to front:** sends the app's action again.
- **Close window:** closes the app's most recent window. It appears only when the companion offers it. Today that is the
  Linux companion on Hyprland. The macOS and Windows companions do not offer it, so the tile is hidden there.

The background takes its colour from the app's icon.

## Claude usage

Three rows: **Current session** (the 5-hour window), **This week · all models**, and **This week** for one model
family. Each row shows the percentage used, a bar and when the limit resets. The bar turns amber from 80 % and red from
95 %. The refresh button at the top right asks the companion for new numbers.

The numbers come from Claude Code's status line on your computer, through the Linux companion. See
`linux/README.md` in the companion repository, section "Info feeds". A part that Claude Code does not report shows
**Not available**. With no data at all, the pop-up says **Open Claude Code on the computer to update**.

## TradingView chart

A small header at the top: the symbol and its last price, then the change (green up, red down), the name and the
timeframe. The chart fills the rest of the pop-up: up to 40 candles, with a price scale on the right like
TradingView: round price levels with faint lines across the chart, and a green or red tag with the last price on the
dashed last-price line (green when the last candle went up). The levels use the symbol's precision: gold with two
decimals, EURUSD with four, bitcoin in whole dollars (its tag keeps the cents).

The timeframe and symbol buttons are hidden when the pop-up opens. Tap the chart to show them on a see-through panel
at the bottom; tap the chart again to hide them. After you choose a timeframe (1m, 15m, 1H, 4H, 1D, 1W) or a symbol
they hide by themselves. The symbol row scrolls sideways when it is longer than the screen. The last choice is
remembered by the companion.

The pop-up asks for new prices when it opens and every minute while it is open; on the **1m** chart every 20
seconds. **Loading...** shows until the new prices arrive. Only the newest candle, the last-price line and the scale
are redrawn when nothing else moved.

The prices and the list of symbols come from the Linux companion's trading feed (`linux/README.md`, "Info feeds"),
not from your TradingView account. When the data is older than 15 minutes, its time appears next to the name.

## Requirements

- This firmware (the fork with pop-ups). A stock firmware keeps the setting but ignores it.
- **App pop-up** and **Spotify player** work with every companion. **Claude usage** and **TradingView chart** need the
  Linux companion's info feeds; without them the pop-up says that it is waiting for data.
