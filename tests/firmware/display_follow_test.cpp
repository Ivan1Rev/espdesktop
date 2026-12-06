// Warm light and following the computer (phase P8): display_follow_logic.h.
#include <cassert>
#include <cstdio>
#include <string>

#include "display_follow_logic.h"

using namespace espdesktop::display_follow;

namespace {

FeedView feed(uint32_t brightness, int8_t night, uint32_t warmth) {
  FeedView view;
  view.have = true;
  view.brightness = brightness;
  view.night_light_active = night;
  view.warmth = warmth;
  return view;
}

}  // namespace

int main() {
  // ---- mapping and targets
  assert(map_brightness(0) == 10 && map_brightness(9) == 10 && map_brightness(55) == 55 &&
         map_brightness(100) == 100 && map_brightness(250) == 100);
  Settings manual;
  manual.manual_warmth = 40;
  assert(warmth_target(manual, FeedView{}) == 40);
  manual.manual_warmth = 300;
  assert(warmth_target(manual, FeedView{}) == 100);
  Settings follow;
  follow.follow_warmth = true;
  follow.manual_warmth = 70;  // ignored while following
  assert(warmth_target(follow, feed(100, 1, 12)) == 12);
  assert(warmth_target(follow, feed(100, 0, 12)) == 0);   // night light off
  assert(warmth_target(follow, feed(100, -1, 12)) == 0);  // unknown
  assert(warmth_target(follow, FeedView{}) == 0);         // no feed
  assert(warmth_target(follow, feed(100, 1, NO_VALUE)) == 0);
  assert(step_toward(0, 12, 5) == 5 && step_toward(10, 12, 5) == 12 && step_toward(40, 0, 5) == 35 &&
         step_toward(3, 0, 5) == 0 && step_toward(7, 7, 5) == 7);

  // ---- manual warmth: at once, and only one change per new value
  {
    Follower f;
    Settings s;
    s.manual_warmth = 40;
    Change c = f.update(0, s, FeedView{});
    assert(c.warmth && f.warmth() == 40 && !c.brightness);
    c = f.update(250, s, FeedView{});
    assert(!c.warmth);
    s.manual_warmth = 0;
    c = f.update(500, s, FeedView{});
    assert(c.warmth && f.warmth() == 0);
    // A slider preview shows at once and wins over the setting.
    c = f.update(750, s, FeedView{}, 80);
    assert(c.warmth && f.warmth() == 80);
    c = f.update(1000, s, FeedView{}, NO_VALUE);
    assert(c.warmth && f.warmth() == 0);
  }

  // ---- following the night light: at most 5 points a second
  {
    Follower f;
    Settings s;
    s.follow_warmth = true;
    // The first pass after boot takes the target at once.
    Change c = f.update(0, s, feed(100, 1, 12));
    assert(c.warmth && f.warmth() == 12);
    c = f.update(250, s, feed(100, 1, 40));
    assert(!c.warmth && f.warmth() == 12);  // less than a second since the last step
    c = f.update(1000, s, feed(100, 1, 40));
    assert(c.warmth && f.warmth() == 17);
    c = f.update(1500, s, feed(100, 1, 40));
    assert(!c.warmth);
    c = f.update(2000, s, feed(100, 1, 40));
    assert(f.warmth() == 22);
    // Night light off: down to 0, 5 a second.
    c = f.update(3000, s, feed(100, 0, 0));
    assert(f.warmth() == 17);
    uint32_t now = 3000;
    while (f.warmth() > 0) {
      now += 1000;
      f.update(now, s, feed(100, 0, 0));
    }
    assert(now == 7000);
    // The feed going away also means 0.
    f.update(8000, s, feed(100, 1, 10));
    assert(f.warmth() == 5);
    f.update(9000, s, FeedView{});
    assert(f.warmth() == 0);
    // Turning following off: the manual value at once.
    s.follow_warmth = false;
    s.manual_warmth = 30;
    c = f.update(9100, s, FeedView{});
    assert(c.warmth && f.warmth() == 30);
    // ... and on again: smoothly from there.
    s.follow_warmth = true;
    c = f.update(9200, s, feed(100, 1, 60));
    assert(!c.warmth && f.warmth() == 30);
    c = f.update(10100, s, feed(100, 1, 60));
    assert(c.warmth && f.warmth() == 35);
  }

  // ---- brightness matching
  {
    Follower f;
    Settings s;
    // Off: never active, never asks for the backlight.
    Change c = f.update(0, s, feed(60, 0, 0));
    assert(!c.brightness && !f.brightness_active());
    s.follow_brightness = true;
    // On with a reading: active at once at the mapped level.
    c = f.update(100, s, feed(60, 0, 0));
    assert(c.brightness && f.brightness_active() && f.brightness() == 60);
    c = f.update(200, s, feed(60, 0, 0));
    assert(!c.brightness);
    // A big change moves 10 points every half second.
    c = f.update(300, s, feed(5, 0, 0));
    assert(!c.brightness && f.brightness_target() == 10);
    c = f.update(600, s, feed(5, 0, 0));
    assert(c.brightness && f.brightness() == 50);
    uint32_t now = 600;
    while (f.brightness() != 10) {
      now += 500;
      f.update(now, s, feed(5, 0, 0));
    }
    assert(now == 2600 && f.brightness() == 10);
    // A feed without a brightness counts as absent: the level holds 30 s.
    c = f.update(3000, s, feed(NO_VALUE, 0, 0));
    assert(!c.brightness && f.brightness_active() && f.feed_lost());
    c = f.update(32999, s, FeedView{});
    assert(!c.brightness && f.brightness_active());
    c = f.update(33000, s, FeedView{});
    assert(c.brightness && !f.brightness_active());
    // Back again: active again.
    c = f.update(34000, s, feed(100, 0, 0));
    assert(c.brightness && f.brightness_active() && f.brightness() == 100);
    // A short gap does not end it.
    f.update(35000, s, FeedView{});
    c = f.update(40000, s, feed(100, 0, 0));
    assert(!c.brightness && f.brightness_active() && !f.feed_lost());
    // Switching it off hands back to the panel's own level at once.
    s.follow_brightness = false;
    c = f.update(41000, s, feed(100, 0, 0));
    assert(c.brightness && !f.brightness_active());
    // Never active before any reading.
    Follower fresh;
    s.follow_brightness = true;
    c = fresh.update(0, s, FeedView{});
    assert(!c.brightness && !fresh.brightness_active());
  }

  // ---- top bar summary
  {
    TopBarFlags flags;
    flags.weather = true;
    flags.seconds = true;
    assert(top_bar_summary(flags) == "Weather \xC2\xB7 Time + seconds \xC2\xB7 Icons");
    flags = TopBarFlags{};
    flags.network = false;
    assert(top_bar_summary(flags) == "Time");
    flags.time = false;
    assert(top_bar_summary(flags) == "Nothing");
    flags.now_playing = true;
    assert(top_bar_summary(flags) == "Icons");
  }

  // ---- debug override text
  {
    FeedView view;
    assert(parse_override("100,1,40", view) && view.have && view.brightness == 100 && view.night_light_active == 1 &&
           view.warmth == 40);
    assert(parse_override("-,0,-", view) && view.brightness == NO_VALUE && view.night_light_active == 0 &&
           view.warmth == NO_VALUE);
    assert(parse_override("55,-,-", view) && view.night_light_active == -1);
    for (const char *bad : {"", "1,2", "1,1,1,1", "101,1,1", "1,2,1", "1,1,101", "a,1,1", "1,,1", "1,1,1,"})
      assert(!parse_override(bad, view));
  }

  std::puts("display_follow_test OK");
  return 0;
}
