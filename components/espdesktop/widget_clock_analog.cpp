// Widget kind `clock_analog` (phase P1b, mock-up 02): a round clock face.
//
// Twelve ticks (the four quarter ticks longer and brighter), white hour and
// minute hands, a red second hand and a red centre dot when widget_seconds is
// on (otherwise the dot is white and the hands move once a minute). The face
// fills the card's shorter side; on a wide card the face sits on the left and
// the date ("WED" / "2 December") on the right, unless widget_no_date.
//
// Drawing: each hand is a plain object exactly as big as the line it draws
// (a draw-event callback; lv_line is not compiled into this firmware), so a
// move redraws only the old and the new box of that hand. The ticks are drawn
// by the face's own draw callback and never change.
//
// Updates follow widget_clock.cpp: the second hand once a second (hidden while
// the screensaver dims the display), the other hands once a minute, nothing
// while the display is off or the card is covered. A tap opens the calendar
// sheet when the firmware has one.

#include "widget_card_internal.h"

#include <algorithm>
#include <string>

namespace espdesktop::widgets {
namespace {

constexpr uint32_t RED = 0xFF5E57;  // spec section 1, accent red
constexpr int32_t PAD = 14;

struct Hand {
  lv_obj_t *obj{nullptr};
  HandGeometry geometry{};
  int32_t angle{-1};
  int32_t length{0};
  int32_t tail{0};
  int32_t width{2};
  uint32_t colour{0xFFFFFF};
};

struct State {
  bool seconds{false};
  bool date{true};
  lv_obj_t *face{nullptr};
  lv_obj_t *dot{nullptr};
  lv_obj_t *weekday{nullptr};
  lv_obj_t *day{nullptr};
  Hand hour, minute, second;
  int32_t cx{0}, cy{0}, radius{0};
  uint32_t tick_major{0xFFFFFF};
  uint32_t tick_minor{0x8E8E93};
  bool show_date{false};
  int day_shown{-1};
};

void draw_hand(lv_event_t *event) {
  auto *hand = static_cast<Hand *>(lv_event_get_user_data(event));
  lv_obj_t *obj = static_cast<lv_obj_t *>(lv_event_get_current_target(event));
  if (!hand || !obj || hand->angle < 0) return;
  lv_layer_t *layer = lv_event_get_layer(event);
  lv_area_t area;
  lv_obj_get_coords(obj, &area);
  // The object's top-left is the box's top-left.
  const int32_t ox = area.x1 - hand->geometry.left, oy = area.y1 - hand->geometry.top;
  lv_draw_line_dsc_t dsc;
  lv_draw_line_dsc_init(&dsc);
  dsc.color = lv_color_hex(hand->colour);
  dsc.width = hand->width;
  dsc.opa = LV_OPA_COVER;
  dsc.round_start = 1;
  dsc.round_end = 1;
  dsc.p1.x = hand->geometry.x1 + ox;
  dsc.p1.y = hand->geometry.y1 + oy;
  dsc.p2.x = hand->geometry.x2 + ox;
  dsc.p2.y = hand->geometry.y2 + oy;
  lv_draw_line(layer, &dsc);
}

void draw_ticks(lv_event_t *event) {
  auto *s = static_cast<State *>(lv_event_get_user_data(event));
  lv_obj_t *face = static_cast<lv_obj_t *>(lv_event_get_current_target(event));
  if (!s || !face || s->radius <= 0) return;
  lv_layer_t *layer = lv_event_get_layer(event);
  lv_area_t area;
  lv_obj_get_coords(face, &area);
  const int32_t cx = (area.x1 + area.x2 + 1) / 2, cy = (area.y1 + area.y2 + 1) / 2;
  const int32_t outer = s->radius - std::max<int32_t>(5, s->radius / 8);
  const int32_t major = std::max<int32_t>(6, s->radius / 6), minor = std::max<int32_t>(4, s->radius / 10);
  lv_draw_line_dsc_t dsc;
  lv_draw_line_dsc_init(&dsc);
  dsc.opa = LV_OPA_COVER;
  dsc.round_start = 1;
  dsc.round_end = 1;
  for (int i = 0; i < 12; ++i) {
    const bool quarter = i % 3 == 0;
    // A tick is a hand from `outer - length` to `outer`.
    const int32_t length = quarter ? major : minor;
    const HandGeometry g = hand_geometry(cx, cy, i * 300, outer, -(outer - length), 2);
    dsc.color = lv_color_hex(quarter ? s->tick_major : s->tick_minor);
    dsc.width = quarter ? std::max<int32_t>(2, s->radius / 22) : 2;
    dsc.p1.x = g.x1;
    dsc.p1.y = g.y1;
    dsc.p2.x = g.x2;
    dsc.p2.y = g.y2;
    lv_draw_line(layer, &dsc);
  }
}

void make_hand(lv_obj_t *root, Hand &hand) {
  hand.obj = make_plain(root);
  if (hand.obj) lv_obj_add_event_cb(hand.obj, draw_hand, LV_EVENT_DRAW_MAIN, &hand);
}

void build(Instance &instance) {
  auto *s = new State();
  instance.state = s;
  s->seconds = option_flag(instance.options, "widget_seconds");
  s->date = !option_flag(instance.options, "widget_no_date");
  s->face = make_plain(instance.root);
  if (s->face) {
    lv_obj_set_style_radius(s->face, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s->face, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_opa(s->face, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_add_event_cb(s->face, draw_ticks, LV_EVENT_DRAW_MAIN, s);
  }
  make_hand(instance.root, s->hour);
  make_hand(instance.root, s->minute);
  if (s->seconds) make_hand(instance.root, s->second);
  s->dot = make_plain(instance.root);
  if (s->dot) {
    lv_obj_set_style_radius(s->dot, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s->dot, LV_OPA_COVER, LV_PART_MAIN);
  }
  if (s->date) {
    s->weekday = make_label(instance.root);
    s->day = make_label(instance.root);
  }
}

// Moves a hand to `angle`: the old and the new box are redrawn, nothing else.
void set_hand(State &s, Hand &hand, int32_t angle) {
  if (!hand.obj || angle == hand.angle) return;
  hand.angle = angle;
  hand.geometry = hand_geometry(s.cx, s.cy, angle, hand.length, hand.tail, hand.width);
  lv_obj_invalidate(hand.obj);
  lv_obj_set_pos(hand.obj, hand.geometry.left, hand.geometry.top);
  lv_obj_set_size(hand.obj, hand.geometry.right - hand.geometry.left + 1, hand.geometry.bottom - hand.geometry.top + 1);
  lv_obj_invalidate(hand.obj);
}

void layout(Instance &instance) {
  auto *s = static_cast<State *>(instance.state);
  if (!s) return;
  const int32_t width = instance.width, height = instance.height;
  const ClockBindings &b = clock_bindings();
  const lv_font_t *small = b.small ? b.small : instance.fonts.small;
  const lv_font_t *body = b.body ? b.body : instance.fonts.title;
  // A wide card has room for the date next to the face.
  int32_t side = std::min(width, height) - 2 * PAD;
  const int32_t text_w = width - side - 3 * PAD - 4;
  s->show_date = s->date && s->weekday && s->day && body && small && width >= height * 3 / 2 &&
                 text_w >= text_px(body, "30 September");
  side = std::max<int32_t>(side, 24);
  const int32_t face_x = s->show_date ? PAD + 4 : (width - side) / 2;
  const int32_t face_y = (height - side) / 2;
  s->radius = side / 2;
  s->cx = face_x + s->radius;
  s->cy = face_y + s->radius;
  // Colours from the card: a darker face with a light rim (mock-up 02).
  const uint32_t background = card_background(instance), text = card_text(instance);
  const uint32_t face_colour = mix(background, 0x000000, 90);
  if (s->face) {
    lv_obj_set_pos(s->face, face_x, face_y);
    lv_obj_set_size(s->face, side, side);
    lv_obj_set_style_bg_color(s->face, lv_color_hex(face_colour), LV_PART_MAIN);
    lv_obj_set_style_border_color(s->face, lv_color_hex(mix(background, text, 40)), LV_PART_MAIN);
    lv_obj_set_style_border_width(s->face, std::max<int32_t>(1, s->radius / 26), LV_PART_MAIN);
  }
  s->tick_major = text;
  s->tick_minor = mix(face_colour, text, 120);
  // Mock-up 02 (radius 52): hour hand 0.53 R x 4 px, minute 0.74 R x 3 px,
  // second 0.8 R x 2 px with a short tail.
  s->hour.length = s->radius * 53 / 100;
  s->hour.width = std::max<int32_t>(3, s->radius * 8 / 100);
  s->hour.colour = text;
  s->minute.length = s->radius * 76 / 100;
  s->minute.width = std::max<int32_t>(2, s->radius * 6 / 100);
  s->minute.colour = text;
  s->second.length = s->radius * 82 / 100;
  s->second.tail = s->radius * 14 / 100;
  s->second.width = std::max<int32_t>(2, s->radius * 3 / 100);
  s->second.colour = RED;
  for (Hand *hand : {&s->hour, &s->minute, &s->second}) hand->angle = -1;
  if (s->dot) {
    const int32_t dot = std::max<int32_t>(6, s->radius * 15 / 100) | 1;
    lv_obj_set_size(s->dot, dot, dot);
    lv_obj_set_pos(s->dot, s->cx - dot / 2, s->cy - dot / 2);
    lv_obj_set_style_bg_color(s->dot, lv_color_hex(s->seconds ? RED : text), LV_PART_MAIN);
  }
  if (s->weekday && s->day) {
    set_obj_hidden(s->weekday, !s->show_date);
    set_obj_hidden(s->day, !s->show_date);
    if (s->show_date) {
      const int32_t x = face_x + side + PAD + 4;
      const int32_t cap_small = glyph_top(small, 'D'), cap_body = glyph_top(body, 'D');
      const int32_t gap = 10;
      const int32_t top = (height - (cap_small + gap + cap_body)) / 2;
      set_label_colour(s->weekday, RED);
      lv_obj_set_style_text_letter_space(s->weekday, 1, LV_PART_MAIN);
      set_label_colour(s->day, text);
      place_on_baseline(s->weekday, small, x, top + cap_small, width - x - PAD);
      place_on_baseline(s->day, body, x, top + cap_small + gap + cap_body, width - x - PAD);
    }
  }
  s->day_shown = -1;
}

void update(Instance &instance, uint32_t, bool force) {
  auto *s = static_cast<State *>(instance.state);
  if (!s) return;
  struct tm now {};
  if (!local_now(now)) {
    // No time yet: 10:10 like a watch in a shop window, no second hand.
    now = {};
    now.tm_hour = 10;
    now.tm_min = 10;
    set_obj_hidden(s->second.obj, true);
    if (s->show_date) {
      write_label(s->weekday, "");
      write_label(s->day, "");
    }
  } else if (s->second.obj) {
    const bool live = seconds_live();
    set_obj_hidden(s->second.obj, !live);
    if (live) set_hand(*s, s->second, second_hand_angle(now.tm_sec));
  }
  set_hand(*s, s->hour, hour_hand_angle(now.tm_hour, now.tm_min));
  set_hand(*s, s->minute, minute_hand_angle(now.tm_min));
  const int day = now.tm_yday * 10000 + now.tm_year;
  if (s->show_date && now.tm_year > 0 && (force || day != s->day_shown)) {
    s->day_shown = day;
    write_label(s->weekday, weekday_caps(now.tm_wday));
    const std::string text = std::to_string(now.tm_mday) + " " + month_name(now.tm_mon);
    write_label(s->day, text.c_str());
  }
}

void destroy(Instance &instance) {
  delete static_cast<State *>(instance.state);
  instance.state = nullptr;
}

}  // namespace

const KindOps &clock_analog_ops() {
  static const KindOps ops{Kind::CLOCK_ANALOG, true, build, layout, update, destroy};
  return ops;
}

}  // namespace espdesktop::widgets
