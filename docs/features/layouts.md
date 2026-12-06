---
title: Saved Layouts on the EspDesktop Touchscreen
description: Save up to eight named layouts (cards, pages and folders) on the panel itself and switch between them on the touchscreen or in the web editor. Settings never change when you switch.
---

# Saved layouts {#layouts}

A **layout** is everything you arranged on the screen: the cards, their options and order, every home page and every
folder. Your touchscreen can keep up to **eight** named layouts in its own storage (a Work screen, a Gaming screen, a
quiet one for the evening) and switch between them in a second.

A layout never contains the panel's **settings**. Wi-Fi, the time zone, brightness and warm light, the top bar, the
theme, the screensaver and the companion options stay exactly as they are when you switch. The full
[backup](/settings/backup) in the web editor still saves settings and layout together.

## On the panel

Open the layouts in one of these ways:

- the **Settings** pop-up (the settings widget, or a swipe down from the top bar when **Pull down for settings** is
  on), row **Layouts**. The row shows the name of the layout you are using;
- a **Layouts** widget card (add it in the web editor: **Choose Card**, **Layouts**).

The **Layouts** screen shows one tile per saved layout with a small picture of its first page: blue for apps, violet
for shortcuts, green for widgets, amber for folders, grey for empty cells. The layout you are using has a white
border and says **Active**. With five or more layouts the tiles get smaller so all eight fit without scrolling.

- **Switch:** tap a tile. The panel shows every page of that layout and asks **Switch to Work?**. Select
  **Switch**: the pop-up closes and page 1 of the new layout appears.
- **Keep what you have:** if the layout on the screen is not saved yet (or you changed it since you saved it), the
  question says so. The panel then saves it as **Main** first (or **Main 2**, **Main 3** when that name is taken), so
  switching never loses anything. When all eight places are in use it asks you to save over a layout or delete one
  first.
- **Save the screen as a layout:** **Save current layout as...** (or the round **+**). Pick a name: Work, Trading,
  Gaming, Chill, Study, Music, Travel, Minimal or **Layout N**. A lighter name is saved already; choosing it asks
  **Replace Work?** first. Other names: rename the layout in the web editor afterwards.
- **Delete:** hold a tile for about a second, then select **Delete**. What is on the screen does not change.

## In the web editor

Open your display's address in a browser, select **System** and open **Layouts**. The card appears only on firmware
that has saved layouts.

- **Save current layout as...** stores what the panel shows now under the name in the box. Save your edits in the
  editor first: unsaved edits are not part of it.
- **Switch to** switches the panel (the editor reloads afterwards to show the new cards).
- **Save here** replaces that layout with what the panel shows now.
- **Rename**, **Delete**.
- **Download** saves the layout as a `.espdesktop-layout` file; **Upload a layout file...** puts such a file (from
  this panel or another panel of the same model) in a free place under a name you choose. A full backup file of the
  same model works too: only its layout part is kept.

## Good to know

- **Storage.** Layouts live in a 52 KB area of the panel's own flash memory that nothing else uses. A typical layout
  takes 1 to 4 KB, so eight fit easily; a very large layout (many pages full of folders) can take more, and the panel
  then says there is not enough room until you delete one.
- **Safe against power cuts.** A layout is written completely before it is listed, and the configuration the panel
  is showing is stored elsewhere: pulling the plug while saving a layout can at worst lose that one save.
- **Switching** writes the panel's configuration the same way the web editor does, so the same checks apply: a layout
  that does not fit this panel is refused and the current one stays.
- **App pictures** of apps in your saved layouts stay in the panel's picture cache, so switching back and forth does
  not download them again.
- **SD card.** The panel's SD card slot is not used: two of its pins are shared with the display. Layouts are kept in
  the panel itself.
- A **factory or customization reset** removes the saved layouts too.

## For developers

The panel offers the layouts at `/api/v1/layouts` (advertised as `layouts` in `/api/v1/capabilities`):
`GET /api/v1/layouts` lists them (names, sizes, the 3 x 3 card kinds of each home page, which one is active),
`GET /api/v1/layouts/<slot>` downloads one, `PUT /api/v1/layouts/<slot>?name=<name>` saves the current layout there
(`&rename=1` renames, `&import=1` with a body uploads a file), `POST /api/v1/layouts/<slot>/apply` switches and
`POST /api/v1/layouts/<slot>/delete` deletes. Changes need the editor's `X-EspDesktop-Epoch` header like every other
configuration write. Names are 1 to 24 letters, digits, spaces or `- _ . , ( ) ' ! & : #`.
