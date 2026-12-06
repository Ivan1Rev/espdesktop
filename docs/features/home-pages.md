---
title: Several Home Pages on the EspDesktop Touchscreen
description: Add up to five home pages, swipe between them on the panel, and add, remove, reorder and fill them in the EspDesktop web editor.
---

# Several home pages {#home-pages}

Your touchscreen can show up to five home pages. Page 1 is the home screen you already have; pages 2 to 5 are full
grids of their own, with the same card sizes and card types. On the panel you **tap a page dot** at the bottom of the screen to
jump straight to that page, or **swipe left** for the next page and **swipe right** for the previous one. The dots
show how many pages there are and which one you are on (the wide one).

Everything is done in the web editor: open your display's address in a browser and select **Layout**.

## Pages in the editor

Above the screen preview there is a row of page buttons: **Pages 1 2 3 +**.

- **Show a page.** Select its number. The preview shows that page and you edit its cards exactly as on page 1:
  select **+** in an empty spot to add a card, drag cards to move them, drag the corner handle to resize them,
  right-click a card for its menu.
- **Add a page.** Select **+**. A new, empty page is added after the last one and opens in the preview. The **+**
  disappears when there are five pages.
- **Move a page.** Open the page and select **Move left** or **Move right**. Page 1 always stays first; pages 2 to 5
  can be put in any order.
- **Delete a page.** Open the page and select **Delete page**. If the page has cards, the editor asks first: the
  cards and every folder on that page are deleted with it. The pages after it move up by one.

Every change is saved on the panel straight away, like other layout changes.

## Move cards between pages

Right-click a card (or select several cards and right-click one of them), open **Move to Page** and choose the page.
The cards keep their size and settings and go to the first free spot that fits on that page. A folder moves with
everything inside it. If the other page is full, nothing is moved and the editor says so.

**Cut** and **Paste** also work between pages: cut the card, show the other page, right-click an empty tile and
choose **Paste**.

## Folders on pages 2 to 5

Folders (subpages) work on every page. **Back** in a folder, or a swipe to the right from the left edge of the
screen, returns to the page the folder was opened from.

A folder on page 2 to 5 cannot hold another folder: the panel supports two levels below page 1, and an extra page
already uses one of them. The editor does not offer a folder inside such a folder, and moving a folder that contains
folders onto page 2 to 5 is refused with a message, so no cards are lost.

## On the panel

- **Tap a page dot** to show that page. The dots sit in a pill at the bottom of every home page; each dot has a touch
  area about a fingertip wide and the full height of the strip under the cards (44 pixels), so you do not have to hit
  the small dot itself, and a tap there never reaches a card.
- **Swipe left or right anywhere on a page**, also on a card. A short, quick flick is enough (about 25 pixels), and a
  slower drag also counts once your finger lifts at least 40 pixels to the side and mostly sideways. A swipe never
  opens the card it started on. There is no wrap-around: a left swipe on the last page and a right swipe on page 1 do
  nothing.
- **A drag that starts on a slider** (for example a volume slider) only moves the slider; it never changes page.
- **Taps.** While there is more than one page, a card acts when you lift your finger (so that a swipe can start on
  a card). With a single page, cards act the moment you touch them, as before. Cards that work while you hold them
  (mute-while-held buttons) always act on touch.
- **The clock bar** (time, Wi-Fi and the other status icons) is the same on every page.
- **Home** means the page you were on last: when the panel returns home (after the screensaver, after an app's
  shortcut page closes, or from a pop-up) it goes back to that page. After a restart the panel starts on page 1.
- **Page dots** are only shown on home pages, not in folders or pop-ups. With more than one page every home page
  keeps a 44-pixel strip at the bottom for them, so the cards are the same size on every page (a little shorter than
  with a single page). The editor's screen preview shows the same pill of dots.

## Backups

[Backups](/settings/backup) include every page, with its cards and folders. Restoring a backup restores all pages.

::: details How the pages are saved (for developers)
Pages 2 to 5 are folder pages owned by hidden root cards in slots 29 to 32 (type `subpage` with the option flag
`home_page`), outside every panel's visible grid. Their order uses the home page's format (no Back cell). A panel or
editor without this feature keeps them in the saved layout and backups but does not show them; page 1 is unaffected.
:::

## Save the whole arrangement

All pages together (with their cards and folders) can be saved as a named layout on the panel and switched back to
later: see [Saved layouts](/features/layouts).
