// Host tests for the sheet framework's pure logic
// (components/espdesktop/sheets/sheet_logic.h): the back stack and the rules
// that decide when a sheet is shown, steps aside, registers again or wakes
// the display. Also the row colours of the dithered background gradient
// (sheet_gradient.h).

#include <cstdint>
#include <iostream>

#include "sheet_gradient.h"
#include "sheet_logic.h"

using namespace espdesktop::sheets;

static int failures = 0;
static int checks = 0;

#define CHECK(condition)                                                        \
  do {                                                                          \
    ++checks;                                                                   \
    if (!(condition)) {                                                         \
      std::cerr << __FILE__ << ":" << __LINE__ << ": " #condition "\n";         \
      ++failures;                                                               \
    }                                                                           \
  } while (false)

constexpr SheetId TOOLS = 0;
constexpr SheetId CALCULATOR = 1;
constexpr SheetId TIMER = 2;
constexpr SheetId GAME = 3;

static Conditions ready(uint32_t now_ms = 0) {
  Conditions conditions;
  conditions.now_ms = now_ms;
  return conditions;
}

static Conditions with_display(DisplayState display, uint32_t now_ms = 0) {
  Conditions conditions = ready(now_ms);
  conditions.display = display;
  return conditions;
}

// What sheet_host.cpp does with an action.
static Action step(Navigator &navigator, const Conditions &conditions) {
  const Action action = navigator.next(conditions);
  switch (action) {
    case Action::SHOW:
      navigator.presented(navigator.current(), conditions.now_ms);
      break;
    case Action::SWITCH:
      navigator.hidden();
      navigator.presented(navigator.current(), conditions.now_ms);
      break;
    case Action::HIDE:
      navigator.hidden();
      break;
    case Action::REREGISTER:
      navigator.reregistered();
      break;
    case Action::WAKE:
    case Action::NONE:
      break;
  }
  return action;
}

static void test_stack() {
  SheetStack stack;
  CHECK(stack.depth() == 0);
  CHECK(stack.top() == NO_SHEET);
  CHECK(!stack.back());
  CHECK(!stack.clear());
  CHECK(!stack.open(NO_SHEET));

  CHECK(stack.open(TOOLS));
  CHECK(!stack.open(TOOLS));  // already on top
  CHECK(stack.open(CALCULATOR));
  CHECK(stack.depth() == 2);
  CHECK(stack.top() == CALCULATOR);
  CHECK(stack.at(0) == TOOLS && stack.at(1) == CALCULATOR && stack.at(2) == NO_SHEET);
  CHECK(stack.contains(TOOLS) && stack.contains(CALCULATOR) && !stack.contains(TIMER));

  // tools -> calculator -> back to tools -> back closes.
  CHECK(stack.back());
  CHECK(stack.top() == TOOLS);
  CHECK(stack.back());
  CHECK(stack.depth() == 0);

  // Depth three; a fourth sheet replaces the top one.
  stack.open(TOOLS);
  stack.open(CALCULATOR);
  CHECK(stack.open(TIMER));
  CHECK(stack.depth() == MAX_STACK_DEPTH);
  CHECK(stack.open(GAME));
  CHECK(stack.depth() == MAX_STACK_DEPTH);
  CHECK(stack.top() == GAME && stack.at(1) == CALCULATOR && !stack.contains(TIMER));

  // Opening a sheet that is already below returns to it: no duplicates.
  CHECK(stack.open(TOOLS));
  CHECK(stack.depth() == 1 && stack.top() == TOOLS);
  CHECK(stack.clear());
  CHECK(stack.depth() == 0);
}

static void test_open_back_close() {
  Navigator navigator;
  CHECK(step(navigator, ready()) == Action::NONE);
  CHECK(!navigator.back());
  CHECK(!navigator.close_all());
  CHECK(!navigator.dirty());

  CHECK(navigator.open(TOOLS));
  CHECK(navigator.dirty());
  CHECK(!navigator.visible());
  CHECK(navigator.open_reason() == OpenReason::OPENED);
  CHECK(step(navigator, ready(1000)) == Action::SHOW);
  CHECK(!navigator.dirty());
  CHECK(navigator.visible() && navigator.registered() && navigator.shown() == TOOLS);
  CHECK(step(navigator, ready(1010)) == Action::NONE);

  // A tile opens the calculator on top.
  CHECK(navigator.open(CALCULATOR));
  CHECK(navigator.close_reason() == CloseReason::COVERED);
  CHECK(navigator.open_reason() == OpenReason::OPENED);
  CHECK(step(navigator, ready(2000)) == Action::SWITCH);
  CHECK(navigator.shown() == CALCULATOR && navigator.stack().depth() == 2);

  // Back returns to the tools sheet.
  CHECK(navigator.back());
  CHECK(navigator.close_reason() == CloseReason::CLOSED);
  CHECK(navigator.open_reason() == OpenReason::RETURNED);
  CHECK(step(navigator, ready(3000)) == Action::SWITCH);
  CHECK(navigator.shown() == TOOLS);

  // Back on the first sheet closes everything.
  CHECK(navigator.back());
  CHECK(navigator.close_reason() == CloseReason::CLOSED);
  CHECK(step(navigator, ready(4000)) == Action::HIDE);
  CHECK(!navigator.visible() && navigator.shown() == NO_SHEET && !navigator.wanted());
  CHECK(step(navigator, ready(4010)) == Action::NONE);

  // close_all from two levels deep.
  navigator.open(TOOLS);
  step(navigator, ready(5000));
  navigator.open(TIMER);
  step(navigator, ready(5100));
  CHECK(navigator.close_all());
  CHECK(navigator.close_reason() == CloseReason::CLOSED);
  CHECK(step(navigator, ready(5200)) == Action::HIDE);
  CHECK(navigator.stack().depth() == 0);

  // Opening the sheet that is already shown changes nothing.
  navigator.open(TOOLS);
  step(navigator, ready(6000));
  CHECK(!navigator.open(TOOLS));
  CHECK(!navigator.dirty());
  CHECK(step(navigator, ready(6010)) == Action::NONE);

  // Opening a sheet that is below the top returns to it.
  navigator.open(CALCULATOR);
  step(navigator, ready(6100));
  CHECK(navigator.open(TOOLS));
  CHECK(navigator.open_reason() == OpenReason::RETURNED);
  CHECK(step(navigator, ready(6200)) == Action::SWITCH);
  CHECK(navigator.shown() == TOOLS && navigator.stack().depth() == 1);

  // Two requests before the host looks: only the result counts.
  navigator.open(CALCULATOR);
  navigator.back();
  CHECK(step(navigator, ready(6300)) == Action::NONE);
  CHECK(navigator.shown() == TOOLS);
}

static void test_tap_guard() {
  Navigator navigator;
  CHECK(!navigator.accepts_press(0));  // nothing shown
  navigator.open(TOOLS);
  step(navigator, ready(1000));
  CHECK(!navigator.accepts_press(1000));
  CHECK(!navigator.accepts_press(1000 + PRESS_ARM_MS - 1));
  CHECK(navigator.accepts_press(1000 + PRESS_ARM_MS));
  CHECK(navigator.accepts_press(900000));
  // A sheet that is about to be replaced takes no more presses.
  navigator.open(CALCULATOR);
  CHECK(!navigator.accepts_press(900000));
  step(navigator, ready(900010));
  CHECK(!navigator.accepts_press(900010 + PRESS_ARM_MS - 1));
  CHECK(navigator.accepts_press(900010 + PRESS_ARM_MS));
  navigator.back();
  CHECK(!navigator.accepts_press(999999));
  // The guard works across the wrap of the millisecond counter.
  Navigator wrapping;
  wrapping.open(TOOLS);
  step(wrapping, ready(UINT32_MAX - 100));
  CHECK(!wrapping.accepts_press(UINT32_MAX));
  CHECK(!wrapping.accepts_press(200));
  CHECK(wrapping.accepts_press(PRESS_ARM_MS - 101));
}

static void test_steps_aside_for_the_display() {
  for (const DisplayState away : {DisplayState::WAKEABLE, DisplayState::ASLEEP}) {
    Navigator navigator;
    navigator.open(TOOLS);
    step(navigator, ready(0));
    navigator.open(CALCULATOR);
    step(navigator, ready(100));

    // Screensaver / night / display off: the widgets go, the stack stays.
    CHECK(navigator.next(with_display(away, 5000)) == Action::HIDE);
    CHECK(navigator.close_reason() == CloseReason::SUSPENDED);
    navigator.hidden();
    CHECK(navigator.wanted() && navigator.stack().depth() == 2);
    CHECK(step(navigator, with_display(away, 6000)) == Action::NONE);  // an ordinary sheet never wakes
    CHECK(step(navigator, with_display(DisplayState::BUSY, 7000)) == Action::NONE);

    // The display is back: the same sheet returns.
    CHECK(navigator.next(ready(8000)) == Action::SHOW);
    CHECK(navigator.open_reason() == OpenReason::RESUMED);
    navigator.presented(navigator.current(), 8000);
    CHECK(navigator.shown() == CALCULATOR);
    CHECK(!navigator.accepts_press(8000 + PRESS_ARM_MS - 1));

    // Its back stack is intact.
    navigator.back();
    CHECK(navigator.open_reason() == OpenReason::RETURNED);
    CHECK(step(navigator, ready(9000)) == Action::SWITCH);
    CHECK(navigator.shown() == TOOLS);
  }

  // Becoming active (wake in progress) is not a reason to hide or to show.
  Navigator navigator;
  navigator.open(TOOLS);
  CHECK(step(navigator, with_display(DisplayState::BUSY)) == Action::NONE);
  CHECK(!navigator.visible());
  CHECK(step(navigator, ready()) == Action::SHOW);
  CHECK(step(navigator, with_display(DisplayState::BUSY)) == Action::NONE);
  CHECK(navigator.visible());

  // Opened while the display sleeps: shown at the next wake, without waking.
  Navigator asleep;
  asleep.open(TOOLS);
  CHECK(step(asleep, with_display(DisplayState::ASLEEP)) == Action::NONE);
  CHECK(step(asleep, with_display(DisplayState::WAKEABLE)) == Action::NONE);
  CHECK(step(asleep, ready()) == Action::SHOW);
  CHECK(asleep.open_reason() == OpenReason::RESUMED);  // consumed by presented()

  // Closed while it had stepped aside: nothing comes back.
  Navigator closed;
  closed.open(TOOLS);
  step(closed, ready());
  step(closed, with_display(DisplayState::WAKEABLE));
  CHECK(!closed.visible());
  closed.close_all();
  CHECK(step(closed, ready()) == Action::NONE);
  CHECK(!closed.wanted());
}

static void test_force_close_and_other_modals() {
  Navigator navigator;
  navigator.open(TOOLS);
  step(navigator, ready());

  // Navigation force-closed the modal slot: stay on screen, register again.
  navigator.system_closed();
  CHECK(navigator.dirty());
  CHECK(navigator.visible() && !navigator.registered());
  CHECK(step(navigator, ready(10)) == Action::REREGISTER);
  CHECK(navigator.registered());
  CHECK(step(navigator, ready(20)) == Action::NONE);

  // A stock modal took the slot: step aside until it is gone.
  navigator.system_closed();
  Conditions modal = ready(30);
  modal.other_modal = true;
  CHECK(navigator.next(modal) == Action::HIDE);
  CHECK(navigator.close_reason() == CloseReason::SUSPENDED);
  navigator.hidden();
  CHECK(step(navigator, modal) == Action::NONE);
  CHECK(step(navigator, ready(40)) == Action::SHOW);

  // A set-up screen replaced the grid.
  navigator.system_closed();
  Conditions setup = ready(50);
  setup.grid_screen = false;
  CHECK(step(navigator, setup) == Action::HIDE);
  CHECK(step(navigator, setup) == Action::NONE);
  CHECK(step(navigator, ready(60)) == Action::SHOW);

  // While it holds the slot, a blocked screen does not hide it.
  CHECK(step(navigator, setup) == Action::NONE);
  CHECK(navigator.visible());

  // Nothing is presented over a stock modal.
  Navigator waiting;
  waiting.open(CALCULATOR);
  CHECK(step(waiting, modal) == Action::NONE);
  CHECK(!waiting.visible());
  CHECK(step(waiting, ready()) == Action::SHOW);

  // Force-closed and navigated in the same pass: the new sheet is shown and
  // registered in one go.
  Navigator both;
  both.open(TOOLS);
  step(both, ready());
  both.system_closed();
  both.open(CALCULATOR);
  CHECK(step(both, ready(10)) == Action::SWITCH);
  CHECK(both.registered() && both.shown() == CALCULATOR);

  // Force-closed after everything was closed: just hide.
  Navigator closing;
  closing.open(TOOLS);
  step(closing, ready());
  closing.back();
  closing.system_closed();
  CHECK(step(closing, ready(10)) == Action::HIDE);
  CHECK(step(closing, ready(20)) == Action::NONE);
}

static void test_alert() {
  // Nothing open, display active, nobody touching: the alert sheet appears.
  {
    Navigator navigator;
    navigator.alert(TIMER);
    CHECK(navigator.dirty() && navigator.wanted());
    CHECK(navigator.stack().depth() == 0);  // not on the stack until it can be shown
    CHECK(step(navigator, ready(100)) == Action::SHOW);
    CHECK(navigator.shown() == TIMER && navigator.pending_alert() == NO_SHEET);
    CHECK(navigator.stack().depth() == 1);
  }
  // It never lands under a finger: it waits for the touch screen to be idle.
  {
    Navigator navigator;
    navigator.alert(TIMER);
    Conditions touching = ready(100);
    touching.touch_idle_ms = ALERT_TOUCH_IDLE_MS - 1;
    CHECK(step(navigator, touching) == Action::NONE);
    CHECK(navigator.pending_alert() == TIMER);
    touching.touch_idle_ms = ALERT_TOUCH_IDLE_MS;
    CHECK(step(navigator, touching) == Action::SHOW);
  }
  // Over another sheet: on top of it, and back returns to that sheet.
  {
    Navigator navigator;
    navigator.open(TOOLS);
    step(navigator, ready(0));
    navigator.open(CALCULATOR);
    step(navigator, ready(100));
    navigator.alert(TIMER);
    Conditions typing = ready(200);
    typing.touch_idle_ms = 300;
    CHECK(step(navigator, typing) == Action::NONE);
    // While it waits, back still leaves the sheet the user is looking at.
    CHECK(navigator.current() == CALCULATOR);
    CHECK(navigator.accepts_press(100 + PRESS_ARM_MS));
    CHECK(navigator.next(ready(2000)) == Action::SWITCH);
    CHECK(navigator.close_reason() == CloseReason::COVERED);
    CHECK(navigator.open_reason() == OpenReason::OPENED);
    navigator.hidden();
    navigator.presented(navigator.current(), 2000);
    CHECK(navigator.shown() == TIMER && navigator.stack().depth() == 3);
    navigator.back();
    CHECK(step(navigator, ready(3000)) == Action::SWITCH);
    CHECK(navigator.shown() == CALCULATOR);
  }
  // The alert sheet is already in front of the user: nothing to do.
  {
    Navigator navigator;
    navigator.open(TIMER);
    step(navigator, ready(0));
    navigator.alert(TIMER);
    CHECK(navigator.pending_alert() == NO_SHEET);
    CHECK(!navigator.dirty());
    CHECK(step(navigator, ready(10)) == Action::NONE);
  }
  // The alert sheet is below the top: the alert returns to it.
  {
    Navigator navigator;
    navigator.open(TIMER);
    step(navigator, ready(0));
    navigator.open(GAME);
    step(navigator, ready(10));
    navigator.alert(TIMER);
    CHECK(navigator.next(ready(20)) == Action::SWITCH);
    CHECK(navigator.open_reason() == OpenReason::RETURNED);
    CHECK(navigator.current() == TIMER && navigator.stack().depth() == 1);
  }
  // Idle screensaver: one wake, then the sheet when the display is ready.
  {
    Navigator navigator;
    navigator.alert(TIMER);
    CHECK(step(navigator, with_display(DisplayState::WAKEABLE, 0)) == Action::WAKE);
    CHECK(step(navigator, with_display(DisplayState::WAKEABLE, 50)) == Action::NONE);  // not twice
    CHECK(step(navigator, with_display(DisplayState::BUSY, 100)) == Action::NONE);
    CHECK(step(navigator, ready(600)) == Action::SHOW);
    CHECK(navigator.shown() == TIMER);
  }
  // A wake that did not work is not repeated; the alert shows when the user
  // wakes the display.
  {
    Navigator navigator;
    navigator.alert(TIMER);
    CHECK(step(navigator, with_display(DisplayState::WAKEABLE, 0)) == Action::WAKE);
    for (uint32_t now = 1000; now < 60000; now += 1000)
      CHECK(step(navigator, with_display(DisplayState::WAKEABLE, now)) == Action::NONE);
    CHECK(step(navigator, ready(61000)) == Action::SHOW);
  }
  // Night schedule / display off: never wake; show when the display is back.
  {
    Navigator navigator;
    navigator.alert(TIMER);
    CHECK(step(navigator, with_display(DisplayState::ASLEEP, 0)) == Action::NONE);
    // The night ended into the idle screensaver: still no wake for this alert.
    CHECK(step(navigator, with_display(DisplayState::WAKEABLE, 1000)) == Action::NONE);
    CHECK(navigator.pending_alert() == TIMER);
    CHECK(step(navigator, ready(2000)) == Action::SHOW);
  }
  // A sheet that had stepped aside for the screensaver: the alert wakes the
  // display and lands on top of it.
  {
    Navigator navigator;
    navigator.open(CALCULATOR);
    step(navigator, ready(0));
    CHECK(step(navigator, with_display(DisplayState::WAKEABLE, 1000)) == Action::HIDE);
    navigator.alert(TIMER);
    CHECK(step(navigator, with_display(DisplayState::WAKEABLE, 2000)) == Action::WAKE);
    CHECK(step(navigator, ready(3000)) == Action::SHOW);
    CHECK(navigator.shown() == TIMER && navigator.stack().depth() == 2);
  }
  // Blocked by a stock modal: wait, then show.
  {
    Navigator navigator;
    navigator.alert(TIMER);
    Conditions modal = ready(0);
    modal.other_modal = true;
    CHECK(step(navigator, modal) == Action::NONE);
    CHECK(navigator.pending_alert() == TIMER);
    CHECK(step(navigator, ready(10)) == Action::SHOW);
  }
  // close_all drops a waiting alert too.
  {
    Navigator navigator;
    navigator.alert(TIMER);
    navigator.close_all();
    CHECK(!navigator.wanted());
    CHECK(step(navigator, ready(10)) == Action::NONE);
  }
  // Full stack: the alert replaces the top sheet, like any fourth sheet.
  {
    Navigator navigator;
    navigator.open(TOOLS);
    navigator.open(CALCULATOR);
    navigator.open(GAME);
    step(navigator, ready(0));
    navigator.alert(TIMER);
    CHECK(step(navigator, ready(10)) == Action::SWITCH);
    CHECK(navigator.stack().depth() == MAX_STACK_DEPTH && navigator.shown() == TIMER);
    CHECK(navigator.stack().at(1) == CALCULATOR);
  }
}

// The background gradient: every pixel shows one of the two 5-6-5 levels next
// to the exact colour, and every 8 x 8 block averages out to the exact
// gradient (that is what makes the bands disappear).
static void test_gradient() {
  constexpr uint32_t LAST_ROW = 479;
  constexpr size_t WIDTH = GRADIENT_TILE_WIDTH;
  // The matrix holds every threshold once.
  bool seen[64] = {};
  for (const auto &matrix_row : BAYER_8X8)
    for (const uint8_t value : matrix_row) {
      CHECK(value < 64 && !seen[value]);
      if (value < 64) seen[value] = true;
    }

  for (const Background background :
       {Background::COOL, Background::CLAY, Background::WARM, Background::SKY, Background::GREEN}) {
    const Gradient colours = gradient(background);
    const int shifts[3] = {16, 8, 0};
    const int level_shift[3] = {11, 5, 0};
    const uint32_t max_level[3] = {31, 63, 31};
    double block_error[3] = {};
    double worst_block[3] = {};
    double total_error[3] = {};
    int distinct_rows = 0;
    uint16_t previous_row[WIDTH] = {};
    for (uint32_t row = 0; row <= LAST_ROW; ++row) {
      uint16_t pixels[WIDTH];
      gradient_row(colours, row, LAST_ROW, pixels, WIDTH);
      bool same_as_previous = row != 0;
      for (size_t x = 0; x < WIDTH; ++x) {
        // The pattern repeats every 8 pixels: the strip can be tiled.
        CHECK(pixels[x] == pixels[x % 8]);
        if (pixels[x] != previous_row[x]) same_as_previous = false;
        previous_row[x] = pixels[x];
      }
      if (!same_as_previous) ++distinct_rows;
      for (int channel = 0; channel < 3; ++channel) {
        const double top = (colours.top >> shifts[channel]) & 0xFF;
        const double bottom = (colours.bottom >> shifts[channel]) & 0xFF;
        const double exact = (top + (bottom - top) * row / LAST_ROW) * max_level[channel] / 255.0;
        for (size_t x = 0; x < 8; ++x) {
          const uint32_t level = (pixels[x] >> level_shift[channel]) & max_level[channel];
          CHECK(level + 1e-9 >= static_cast<uint32_t>(exact));
          CHECK(level <= static_cast<uint32_t>(exact) + 1);
          block_error[channel] += level - exact;
          total_error[channel] += level - exact;
        }
        if (row % 8 == 7) {
          const double error = block_error[channel] < 0 ? -block_error[channel] : block_error[channel];
          if (error > worst_block[channel]) worst_block[channel] = error;
          block_error[channel] = 0;
        }
      }
    }
    for (int channel = 0; channel < 3; ++channel) {
      // Summed over the 64 pixels of a block: within three pixel-levels of
      // exact (an average error below 0.05 of a level).
      CHECK(worst_block[channel] <= 3.0);
      const double mean = total_error[channel] / ((LAST_ROW + 1) * 8.0);
      CHECK(mean < 0.01 && mean > -0.01);
    }
    // Dithered, not stepped once per level.
    CHECK(distinct_rows > 240);
  }

  // The same pixel always gets the same colour, rows past the end repeat the
  // last one, and nothing is written without a buffer.
  const Gradient cool = gradient(Background::COOL);
  uint16_t first[WIDTH], second[WIDTH];
  gradient_row(cool, 100, LAST_ROW, first, WIDTH);
  gradient_row(cool, 100, LAST_ROW, second, WIDTH);
  for (size_t x = 0; x < WIDTH; ++x) CHECK(first[x] == second[x]);
  gradient_row(cool, 9999, LAST_ROW, first, WIDTH);
  gradient_row(cool, LAST_ROW, LAST_ROW, second, WIDTH);
  for (size_t x = 0; x < WIDTH; ++x) CHECK(first[x] == second[x]);
  gradient_row(cool, 0, LAST_ROW, nullptr, WIDTH);
  gradient_row(cool, 0, 0, first, WIDTH);  // a one-row gradient does not divide by zero
  // A colour the panel can show exactly is not dithered at all.
  const Gradient black{0x000000, 0x000000};
  const Gradient white{0xFFFFFF, 0xFFFFFF};
  for (uint32_t row = 0; row <= LAST_ROW; row += 37) {
    gradient_row(black, row, LAST_ROW, first, WIDTH);
    gradient_row(white, row, LAST_ROW, second, WIDTH);
    for (size_t x = 0; x < WIDTH; ++x) CHECK(first[x] == 0x0000 && second[x] == 0xFFFF);
  }
  // The first and last rows are the two colours themselves, to within a level.
  gradient_row(cool, 0, LAST_ROW, first, WIDTH);
  for (size_t x = 0; x < WIDTH; ++x) {
    CHECK(((first[x] >> 11) & 31) >= (0x16 >> 3) && ((first[x] >> 11) & 31) <= (0x16 >> 3) + 1);
    CHECK((first[x] & 31) >= (0x4A >> 3) && (first[x] & 31) <= (0x4A >> 3) + 1);
  }
}

int main() {
  test_gradient();
  test_stack();
  test_open_back_close();
  test_tap_guard();
  test_steps_aside_for_the_display();
  test_force_close_and_other_modals();
  test_alert();
  if (failures != 0) {
    std::cerr << failures << " of " << checks << " sheet logic checks failed\n";
    return 1;
  }
  std::cout << checks << " sheet logic checks passed\n";
  return 0;
}
