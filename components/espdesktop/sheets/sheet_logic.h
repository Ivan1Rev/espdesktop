#pragma once

// Navigation and presentation rules of the full-screen sheets, kept free of
// LVGL so the host tests can drive them (tests/firmware/sheet_logic_test.cpp).
// sheet_host.cpp feeds this the navigation requests and the current display
// situation and applies the returned action to the widgets.
//
// Rules:
// - One sheet is on screen at a time. open() puts a sheet on top of a back
//   stack of at most three; back() returns to the one below, or to whatever
//   screen was showing when the last one closes.
// - A sheet steps aside (its widgets are deleted, the stack is kept) while the
//   display is not active (idle clock or dim screensaver, night schedule,
//   display off) and while a stock modal or a set-up screen owns the screen.
//   It comes back by itself afterwards.
// - Other code that force-closes modals (for example the computer's focused
//   app opening a folder page) does not dismiss a sheet: it registers again.
// - An alert (the timer reaching zero) opens its sheet without a touch. It
//   wakes the idle screensaver once, never the night schedule or a display
//   that is off, and it appears only when the touch screen has been idle for
//   a moment, so it never lands under a finger.
// - Taps are ignored for 400 ms after a sheet appears.

#include <array>
#include <cstddef>
#include <cstdint>

namespace espdesktop::sheets {

using SheetId = uint8_t;
inline constexpr SheetId NO_SHEET = 0xFF;

inline constexpr size_t MAX_STACK_DEPTH = 3;
inline constexpr uint32_t PRESS_ARM_MS = 400;
inline constexpr uint32_t ALERT_TOUCH_IDLE_MS = 1500;

// Why a sheet's widgets are being built.
enum class OpenReason : uint8_t {
  OPENED,    // navigated to it (card tap, tile tap, alert)
  RETURNED,  // the sheet above it was left with back
  RESUMED,   // it had stepped aside and the screen is free again
};

// Why a sheet's widgets are being deleted.
enum class CloseReason : uint8_t {
  CLOSED,     // it left the stack
  COVERED,    // another sheet opened on top of it
  SUSPENDED,  // it steps aside; it is still on the stack
};

enum class DisplayState : uint8_t {
  READY,     // active, ordinary interaction allowed
  BUSY,      // becoming active (wake in progress, wake touch guard)
  WAKEABLE,  // idle clock or dim screensaver: an alert may wake it
  ASLEEP,    // night schedule, display off, manual sleep: never wake
};

struct Conditions {
  uint32_t now_ms{0};
  DisplayState display{DisplayState::READY};
  uint32_t touch_idle_ms{UINT32_MAX};
  bool grid_screen{true};   // an ordinary grid page (not set-up / loading) is active
  bool other_modal{false};  // a stock modal or a nested menu owns the screen
};

enum class Action : uint8_t {
  NONE,
  WAKE,        // run the screensaver wake (touch-equivalent)
  SHOW,        // build and present the top sheet
  HIDE,        // delete the shown sheet's widgets
  SWITCH,      // delete the shown sheet's widgets, then build the top sheet
  REREGISTER,  // still shown; register with the modal service again
};

inline bool elapsed_at_least(uint32_t now_ms, uint32_t since_ms, uint32_t duration_ms) {
  return static_cast<uint32_t>(now_ms - since_ms) >= duration_ms;
}

// The back stack. Slot 0 is the sheet that was opened first.
class SheetStack {
 public:
  // Puts `id` on top. A sheet that is already on the stack is returned to (the
  // ones above it are dropped); a full stack replaces its top entry. Returns
  // false when nothing changed.
  bool open(SheetId id) {
    if (id == NO_SHEET) return false;
    for (size_t i = 0; i < depth_; ++i) {
      if (ids_[i] != id) continue;
      if (i + 1 == depth_) return false;
      depth_ = i + 1;
      return true;
    }
    if (depth_ == MAX_STACK_DEPTH) ids_[depth_ - 1] = id;
    else ids_[depth_++] = id;
    return true;
  }

  bool back() {
    if (depth_ == 0) return false;
    --depth_;
    return true;
  }

  bool clear() {
    if (depth_ == 0) return false;
    depth_ = 0;
    return true;
  }

  SheetId top() const { return depth_ ? ids_[depth_ - 1] : NO_SHEET; }
  SheetId at(size_t index) const { return index < depth_ ? ids_[index] : NO_SHEET; }
  size_t depth() const { return depth_; }
  bool contains(SheetId id) const {
    for (size_t i = 0; i < depth_; ++i)
      if (ids_[i] == id) return true;
    return false;
  }

 private:
  std::array<SheetId, MAX_STACK_DEPTH> ids_{};
  size_t depth_{0};
};

class Navigator {
 public:
  // --- navigation requests (take effect on the next next()) ---------------

  bool open(SheetId id) {
    const bool below_top = stack_.contains(id);
    if (!stack_.open(id)) return false;
    navigated_(below_top ? OpenReason::RETURNED : OpenReason::OPENED);
    return true;
  }

  bool back() {
    if (!stack_.back()) return false;
    navigated_(OpenReason::RETURNED);
    return true;
  }

  bool close_all() {
    alert_ = NO_SHEET;
    wake_pending_ = false;
    if (!stack_.clear()) return false;
    navigated_(OpenReason::OPENED);
    return true;
  }

  // Opens `id` without a touch (see the rules above). The sheet joins the
  // stack only when it can really be shown, so until then back() still means
  // "leave the sheet I am looking at".
  void alert(SheetId id) {
    if (id == NO_SHEET) return;
    if (visible_ && shown_ == id && stack_.top() == id) return;  // already in front of the user
    alert_ = id;
    wake_pending_ = true;
    dirty_ = true;
  }

  // --- what the host did ----------------------------------------------------

  void presented(SheetId id, uint32_t now_ms) {
    visible_ = true;
    registered_ = true;
    shown_ = id;
    shown_at_ms_ = now_ms;
    reason_pending_ = false;
  }

  void hidden() {
    visible_ = false;
    registered_ = false;
    shown_ = NO_SHEET;
  }

  // The shared modal service closed the active modal for someone else
  // (navigation, display takeover, another modal). The sheet stays as it is
  // until next() decides whether to register again or step aside.
  void system_closed() {
    registered_ = false;
    dirty_ = true;
  }

  void reregistered() { registered_ = true; }

  // --- decisions ------------------------------------------------------------

  Action next(const Conditions &conditions) {
    dirty_ = false;
    const bool wanted = stack_.depth() > 0 || alert_ != NO_SHEET;
    if (!wanted) return visible_ ? Action::HIDE : Action::NONE;
    switch (conditions.display) {
      case DisplayState::ASLEEP:
        // Never wake for this alert; it shows when the user brings the
        // display back.
        wake_pending_ = false;
        return visible_ ? Action::HIDE : Action::NONE;
      case DisplayState::WAKEABLE:
        // The idle screensaver covers the sheet: step aside while it runs.
        if (visible_) return Action::HIDE;
        if (alert_ != NO_SHEET && wake_pending_) {
          wake_pending_ = false;
          return Action::WAKE;
        }
        return Action::NONE;
      case DisplayState::BUSY:
        return Action::NONE;
      case DisplayState::READY:
        break;
    }
    // The display is active.
    wake_pending_ = false;
    const bool blocked = conditions.other_modal || !conditions.grid_screen;
    if (alert_ != NO_SHEET && !blocked && conditions.touch_idle_ms >= ALERT_TOUCH_IDLE_MS) {
      const SheetId id = alert_;
      alert_ = NO_SHEET;
      const bool below_top = stack_.contains(id);
      if (stack_.open(id)) navigated_(below_top ? OpenReason::RETURNED : OpenReason::OPENED);
      dirty_ = false;
    }
    const SheetId top = stack_.top();
    if (visible_) {
      if (top == NO_SHEET) return Action::HIDE;
      // Another screen or modal took over: step aside and come back later.
      if (!registered_ && blocked) return Action::HIDE;
      if (shown_ != top) return Action::SWITCH;
      // Requests that cancelled each other out leave nothing to explain.
      reason_pending_ = false;
      return registered_ ? Action::NONE : Action::REREGISTER;
    }
    if (top == NO_SHEET || blocked) return Action::NONE;
    return Action::SHOW;
  }

  // Why the top sheet is about to be built.
  OpenReason open_reason() const { return reason_pending_ ? reason_ : OpenReason::RESUMED; }

  // Why the shown sheet is about to be deleted.
  CloseReason close_reason() const {
    if (!stack_.contains(shown_)) return CloseReason::CLOSED;
    return stack_.top() == shown_ ? CloseReason::SUSPENDED : CloseReason::COVERED;
  }

  // A press counts only on a sheet that has been on screen for PRESS_ARM_MS
  // and is not about to be replaced.
  bool accepts_press(uint32_t now_ms) const {
    return visible_ && shown_ == stack_.top() && elapsed_at_least(now_ms, shown_at_ms_, PRESS_ARM_MS);
  }

  // True after a request that next() has not looked at yet.
  bool dirty() const { return dirty_; }
  bool wanted() const { return stack_.depth() > 0 || alert_ != NO_SHEET; }
  bool visible() const { return visible_; }
  bool registered() const { return registered_; }
  SheetId shown() const { return shown_; }
  SheetId current() const { return stack_.top(); }
  SheetId pending_alert() const { return alert_; }
  const SheetStack &stack() const { return stack_; }
  uint32_t shown_at_ms() const { return shown_at_ms_; }

 private:
  void navigated_(OpenReason reason) {
    reason_ = reason;
    reason_pending_ = true;
    dirty_ = true;
  }

  SheetStack stack_;
  SheetId shown_{NO_SHEET};
  SheetId alert_{NO_SHEET};
  bool visible_{false};
  bool registered_{false};
  bool wake_pending_{false};
  bool dirty_{false};
  bool reason_pending_{false};
  OpenReason reason_{OpenReason::OPENED};
  uint32_t shown_at_ms_{0};
};

}  // namespace espdesktop::sheets
