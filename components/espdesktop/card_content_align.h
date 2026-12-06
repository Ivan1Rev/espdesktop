#pragma once

// Panel setting "screen_card_content_centered" (web editor: Appearance,
// "Centre card content").
//
// OFF (default) is the stock look: icon top-left, label bottom-left.
// ON centres the label text on its bottom line(s) and centres the icon, the
// app-icon artwork or the number/unit value in the space above the label
// (the whole card when there is no label).
//
// This file is the one place that decides the alignment. It is pure C++ so
// the host tests can include it without LVGL.

namespace espdesktop::card_content {

struct State {
  bool centered = false;
  // Set the first time the setting is ON. While it is false no centring code
  // touches a card, so every stock code path runs exactly as before.
  bool used = false;
};

inline State &state() {
  static State value;
  return value;
}

inline bool centered() { return state().centered; }

// True once centring has been ON since boot: cards may then carry centring
// styles that must be cleared again when the setting is OFF.
inline bool used() { return state().used; }

inline void set_centered(bool on) {
  state().centered = on;
  if (on) state().used = true;
}

// Half of the unused space. Content that does not fit keeps its stock origin.
inline int centered_offset(int available, int used_size) {
  return available > used_size ? (available - used_size) / 2 : 0;
}

// LVGL scale: 256 is 1:1. A zoomed icon grows from its top-left corner.
inline int scaled_size(int size, int scale) {
  if (size <= 0) return 0;
  return scale > 0 ? size * scale / 256 : size;
}

struct Offset {
  int x = 0;
  int y = 0;
};

// Distance from the stock top-left origin that centres content of the given
// drawn size: horizontally in the card's content width, vertically in the
// height left above the label. The result never depends on where the content
// currently is, so repeated layout passes cannot add offsets up.
inline Offset content_offset(int content_width, int free_height,
                             int drawn_width, int drawn_height) {
  return {centered_offset(content_width, drawn_width),
          centered_offset(free_height, drawn_height)};
}

}  // namespace espdesktop::card_content

inline bool card_content_centered() { return espdesktop::card_content::centered(); }

inline void set_card_content_centered(bool on) {
  espdesktop::card_content::set_centered(on);
}
