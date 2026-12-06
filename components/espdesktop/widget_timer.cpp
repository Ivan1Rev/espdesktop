// Widget kind `timer` (phase P4E-finish): an icon + label card for the timer
// sheet. The label shows "Timer" (or the card's own label) while the countdown
// is idle, the time left ("4:59") while it runs or is paused, and "Done" once
// it reached zero until the sheet acknowledges it. A tap opens the timer sheet
// (button_grid_basic_action_driver.h).
//
// The countdown itself stays in sheets/timer_sheet.cpp (it keeps counting
// while the sheet is closed); this card only reads it through
// espdesktop::sheets::timer_status(). Redraws: the card's label only, and only
// when its text changes (at most once a second while counting).

#include "widget_card_internal.h"

#include "display_text.h"
#include "sheets_api.h"

namespace espdesktop::widgets {
namespace {

struct State {
  std::string idle_label;  // the card's own label, or "" for "Timer"
};

TimerPhase phase_of(espdesktop::sheets::TimerStatus::Phase phase) {
  using Phase = espdesktop::sheets::TimerStatus::Phase;
  switch (phase) {
    case Phase::RUNNING: return TimerPhase::RUNNING;
    case Phase::PAUSED: return TimerPhase::PAUSED;
    case Phase::FINISHED: return TimerPhase::FINISHED;
    case Phase::IDLE: break;
  }
  return TimerPhase::IDLE;
}

void build(Instance &instance) {
  auto *s = new State();
  instance.state = s;
  // The grid wrote the card's label (or "Timer") into it: that is the idle text.
  const char *text = instance.label ? lv_label_get_text(instance.label) : nullptr;
  s->idle_label = text ? text : "";
}

void layout(Instance &) {}

void update(Instance &instance, uint32_t, bool) {
  auto *s = static_cast<State *>(instance.state);
  if (!s || !instance.label) return;
  const espdesktop::sheets::TimerStatus status = espdesktop::sheets::timer_status();
  const std::string text = timer_card_text(phase_of(status.phase), status.seconds_left, s->idle_label);
  const char *current = lv_label_get_text(instance.label);
  if (current && text == current) return;
  lv_label_set_display_text(instance.label, text.c_str());
}

void destroy(Instance &instance) {
  delete static_cast<State *>(instance.state);
  instance.state = nullptr;
}

}  // namespace

const KindOps &timer_ops() {
  static const KindOps ops{Kind::TIMER, false, build, layout, update, destroy};
  return ops;
}

}  // namespace espdesktop::widgets
