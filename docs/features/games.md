---
title: Games and Tools on the EspDesktop Touchscreen
description: Four small games (Merge, Snake, Tic-tac-toe, Pairs), a calculator, a timer and a calendar in the Games & tools launcher of the panel. No computer needed.
---

# Games and tools {#games}

The **Games & tools** launcher holds eight tiles: **Merge**, **Snake**, **Tic-tac-toe**, **Pairs**, **Best scores**,
**Calculator**, **Timer** and **Calendar**. Everything runs on the touchscreen itself: no computer or companion is needed.

To reach the launcher, add a **Games & tools** widget to a page (**Choose Card**, **Widgets on the panel**, see
[Widgets](/card-types/widgets#games-tools-widget)) and tap it. Each game opens full screen; the round button at the top
left (or a swipe to the right from the left edge, outside the board) goes back to the launcher, and the round button at
the top right starts a new game.

Games never animate: a move redraws only the tiles or cells that changed, which keeps the picture steady on this
panel. A game you leave stays as it was until the panel restarts. Best results are kept across restarts (a reset of the
panel clears them).

**Best scores** lists the best result of Merge, Snake and Pairs. **Reset best scores** forgets them: tap it, then tap
**Tap again to reset** within four seconds.

## Merge

A 4 x 4 board of numbered tiles. **Swipe** up, down, left or right anywhere on the board: every tile slides as far as it
can, and two equal tiles that meet merge into one with twice the value (each tile merges once per move). After every
move that changed the board a new 2 (or sometimes a 4) appears.

- The subtitle shows **Score** (the sum of every merge) and **Best**.
- Make a **2048** tile to win: **Keep going** carries on with the same board, **New game** starts over.
- When no tile can move, **Game over** shows with **New game**.

## Snake

Steer a snake around a 20 x 20 field: **swipe** on the field to turn (it cannot turn back into itself; two quick
swipes make two turns). Eat the amber food to grow and score a point; every fifth food makes the snake a little faster.
Running into a wall or into itself ends the game.

- The first swipe starts the game.
- The game pauses whenever it is not on screen (you closed it, another pop-up opened, or the screensaver started).
  **Tap to continue** resumes it.
- The subtitle shows **Score** and **Best**.

## Tic-tac-toe

Three in a row on a 3 x 3 board. Choose a mode with the chips under the title:

- **vs panel** (the default): you play against the panel. It plays well, but now and then it makes a mistake, so it can
  be beaten. Whoever starts plays X, and the starting side changes every game.
- **2 players**: two people take turns on the same screen, X first.

**Tap** a square to play. The winning line lights up and the line under the board says **You win**, **Panel wins**,
**X wins**, **O wins** or **Draw**. The subtitle keeps a running score (for example "You 2 · Panel 1 · Draws 3") until
the panel restarts. The new-game button (top right) or a change of mode starts the next game.

## Pairs

Sixteen face-down tiles hide eight pairs of pictures. **Tap** a tile to turn it over, then a second one: a matching pair
stays open (tinted green), otherwise both turn back after a moment. Every second tile counts as one move.

The subtitle shows **Moves** and **Best** (the fewest moves you needed so far). Finding all pairs shows **Solved in N
moves** with **Play again**. The tiles are shuffled by the panel's hardware random source.

## Calculator, Timer and Calendar

- **Calculator**: a simple calculator with percent, sign change and backspace.
- **Timer**: a countdown with presets (1, 5, 10, 25 minutes) and a stopwatch. A countdown keeps running when the pop-up
  is closed and shows **Time's up** when it ends. A [Timer widget](/card-types/widgets#timer-widget) shows it on a card.
- **Calendar**: the month with your events, when a calendar link is set in the Linux companion (see
  [The calendar](/card-types/widgets#the-calendar)).
