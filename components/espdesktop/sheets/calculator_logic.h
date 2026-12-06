#pragma once

// Pocket-calculator logic for the calculator sheet. No LVGL here, so the host
// tests can drive it (tests/firmware/calculator_logic_test.cpp).
//
// Behaviour: immediate execution, like the iOS calculator.
// - "2 + 3 × 4 =" is ((2 + 3) × 4): each operator first finishes the one
//   before it.
// - "=" again repeats the last operation ("2 + 3 = =" is 8); a number typed
//   after "=" and followed by "=" uses the same operation ("7 =" is 10).
// - "%" turns the entry into a percentage: of the left operand after + or -
//   ("200 + 10 %" enters 20), otherwise a plain hundredth ("50 %" is 0.5).
// - "+/-" changes the sign of the entry, or of the result that is shown.
// - Backspace edits the number being typed and nothing else.
// - At most 9 digits can be typed. Results show up to 9 significant digits
//   with thousands separators and without trailing zeros; from 1e9 up and
//   below 1e-8 they switch to the form "1.5e12".
// - "Error" for a division by zero and for a result of 1e100 or more. Only a
//   new number or AC leaves the error.
//
// Numbers are binary doubles. Every result is settled on 15 decimal digits
// (relative to the larger operand for + and -), so decimal sums behave the way
// a pocket calculator shows them: 0.1 + 0.2 is 0.3 and 0.3 - 0.3 is 0.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace espdesktop::sheets::calculator {

inline constexpr int MAX_ENTRY_DIGITS = 9;
inline constexpr int DISPLAY_DIGITS = 9;
inline constexpr int ARITHMETIC_DIGITS = 15;
inline constexpr int PLAIN_EXPONENT_MAX = 8;    // up to 999,999,999
inline constexpr int PLAIN_EXPONENT_MIN = -8;   // down to 0.00000001
inline constexpr double OVERFLOW_LIMIT = 1e100;
inline constexpr double UNDERFLOW_LIMIT = 1e-99;

inline constexpr const char *ERROR_TEXT = "Error";
inline constexpr const char *SYMBOL_ADD = "+";
inline constexpr const char *SYMBOL_SUBTRACT = "\xE2\x80\x93";  // U+2013 en dash
inline constexpr const char *SYMBOL_MULTIPLY = "\xC3\x97";      // U+00D7
inline constexpr const char *SYMBOL_DIVIDE = "\xC3\xB7";        // U+00F7

// floor(log10(|value|)) for a finite value that is not zero. Read from the
// correctly rounded 17-digit form, so powers of ten never land one too low.
inline int decimal_exponent(double value) {
  char buffer[40];
  std::snprintf(buffer, sizeof(buffer), "%.16e", std::fabs(value));
  const char *exponent = std::strchr(buffer, 'e');
  return exponent ? std::atoi(exponent + 1) : 0;
}

// Rounds to `digits` significant decimal digits (through a decimal round
// trip, so the result is the double nearest to that decimal number).
inline double round_significant(double value, int digits) {
  if (value == 0.0 || !std::isfinite(value) || digits > 17) return value;
  if (digits < 1) return 0.0;
  char buffer[40];
  std::snprintf(buffer, sizeof(buffer), "%.*e", digits - 1, value);
  return std::strtod(buffer, nullptr);
}

// A sum or difference is only as precise as its larger operand: the digits
// below that operand's 15th are binary rounding noise ("12345678.9 -
// 12345678.8" must be 0.1, not 0.0999999996).
inline double settle_sum(double result, double a, double b) {
  if (result == 0.0 || !std::isfinite(result)) return result;
  const double magnitude = std::max(std::fabs(a), std::fabs(b));
  if (magnitude == 0.0) return result;
  return round_significant(result,
                           decimal_exponent(result) - decimal_exponent(magnitude) + ARITHMETIC_DIGITS);
}

// Thousands separators for a run of digits: "1250" -> "1,250".
inline std::string group_digits(const std::string &digits) {
  std::string out;
  out.reserve(digits.size() + digits.size() / 3);
  for (size_t i = 0; i < digits.size(); ++i) {
    if (i != 0 && (digits.size() - i) % 3 == 0) out.push_back(',');
    out.push_back(digits[i]);
  }
  return out;
}

// What the display shows for a value: "4,587.5", "-0.3", "1.5e12", "Error".
inline std::string format_number(double value) {
  if (!std::isfinite(value)) return ERROR_TEXT;
  if (value == 0.0) return "0";
  char buffer[40];
  std::snprintf(buffer, sizeof(buffer), "%.*e", DISPLAY_DIGITS - 1, std::fabs(value));
  // buffer is "d.dddddddde+XX".
  const char *exponent_text = std::strchr(buffer, 'e');
  if (!exponent_text) return ERROR_TEXT;
  const int exponent = std::atoi(exponent_text + 1);
  std::string digits;
  for (const char *p = buffer; p != exponent_text; ++p)
    if (*p >= '0' && *p <= '9') digits.push_back(*p);
  while (digits.size() > 1 && digits.back() == '0') digits.pop_back();

  std::string out = value < 0.0 ? "-" : "";
  if (exponent > PLAIN_EXPONENT_MAX || exponent < PLAIN_EXPONENT_MIN) {
    out.push_back(digits[0]);
    if (digits.size() > 1) {
      out.push_back('.');
      out.append(digits, 1, std::string::npos);
    }
    out.push_back('e');
    out += std::to_string(exponent);
    return out;
  }
  if (exponent >= 0) {
    const size_t whole = static_cast<size_t>(exponent) + 1;
    std::string integer = digits.substr(0, std::min(whole, digits.size()));
    integer.append(whole - integer.size(), '0');
    out += group_digits(integer);
    if (digits.size() > whole) {
      out.push_back('.');
      out.append(digits, whole, std::string::npos);
    }
    return out;
  }
  out += "0.";
  out.append(static_cast<size_t>(-exponent - 1), '0');
  out += digits;
  return out;
}

// The number being typed, exactly as typed: "1,250", "0.", "3.60", "-0".
inline std::string format_entry(const std::string &entry, bool negative) {
  const size_t point = entry.find('.');
  const std::string integer = entry.substr(0, point);
  std::string out = negative ? "-" : "";
  out += integer.empty() ? "0" : group_digits(integer);
  if (point != std::string::npos) out.append(entry, point, std::string::npos);
  return out;
}

enum class Key : uint8_t {
  DIGIT_0,
  DIGIT_1,
  DIGIT_2,
  DIGIT_3,
  DIGIT_4,
  DIGIT_5,
  DIGIT_6,
  DIGIT_7,
  DIGIT_8,
  DIGIT_9,
  POINT,
  ADD,
  SUBTRACT,
  MULTIPLY,
  DIVIDE,
  EQUALS,
  PERCENT,
  SIGN,
  BACKSPACE,
  CLEAR,
};

class Calculator {
 public:
  void press(Key key) {
    if (key == Key::CLEAR) {
      *this = Calculator{};
      return;
    }
    const bool starts_number = key <= Key::POINT;
    if (error_) {
      if (!starts_number) return;
      *this = Calculator{};
    }
    switch (key) {
      case Key::POINT:
        point_();
        break;
      case Key::ADD:
        operation_(Op::ADD);
        break;
      case Key::SUBTRACT:
        operation_(Op::SUBTRACT);
        break;
      case Key::MULTIPLY:
        operation_(Op::MULTIPLY);
        break;
      case Key::DIVIDE:
        operation_(Op::DIVIDE);
        break;
      case Key::EQUALS:
        equals_();
        break;
      case Key::PERCENT:
        percent_();
        break;
      case Key::SIGN:
        sign_();
        break;
      case Key::BACKSPACE:
        backspace_();
        break;
      case Key::CLEAR:
        break;
      default:
        digit_(static_cast<char>('0' + (static_cast<int>(key) - static_cast<int>(Key::DIGIT_0))));
        break;
    }
  }

  // The large line.
  std::string display() const {
    if (error_) return ERROR_TEXT;
    if (!entering_) return format_number(accumulator_);
    return entry_computed_ ? format_number(entry_value_) : format_entry(entry_, entry_negative_);
  }

  // The small line above it: "1,250 ×" while the right operand is typed,
  // "1,250 × 3.67" once "=" has shown the result. Empty when there is nothing
  // to say.
  const std::string &expression() const { return expression_; }

  bool error() const { return error_; }

 private:
  enum class Op : uint8_t { NONE, ADD, SUBTRACT, MULTIPLY, DIVIDE };

  static const char *symbol_(Op op) {
    switch (op) {
      case Op::ADD:
        return SYMBOL_ADD;
      case Op::SUBTRACT:
        return SYMBOL_SUBTRACT;
      case Op::MULTIPLY:
        return SYMBOL_MULTIPLY;
      case Op::DIVIDE:
        return SYMBOL_DIVIDE;
      case Op::NONE:
        break;
    }
    return "";
  }

  // False for a division by zero or a result too large to show.
  static bool apply_(Op op, double a, double b, double &result) {
    double value = 0.0;
    switch (op) {
      case Op::ADD:
        value = settle_sum(a + b, a, b);
        break;
      case Op::SUBTRACT:
        value = settle_sum(a - b, a, b);
        break;
      case Op::MULTIPLY:
        value = round_significant(a * b, ARITHMETIC_DIGITS);
        break;
      case Op::DIVIDE:
        if (b == 0.0) return false;
        value = round_significant(a / b, ARITHMETIC_DIGITS);
        break;
      case Op::NONE:
        value = b;
        break;
    }
    return settle_(value, result);
  }

  static bool settle_(double value, double &result) {
    if (!std::isfinite(value) || std::fabs(value) >= OVERFLOW_LIMIT) return false;
    result = std::fabs(value) < UNDERFLOW_LIMIT ? 0.0 : value;
    return true;
  }

  static size_t digit_count_(const std::string &entry) {
    return static_cast<size_t>(std::count_if(entry.begin(), entry.end(), [](char c) { return c >= '0' && c <= '9'; }));
  }

  double entry_value_now_() const {
    if (entry_computed_) return entry_value_;
    const double value = std::strtod(entry_.c_str(), nullptr);
    return entry_negative_ ? -value : value;
  }

  // The value the display shows.
  double shown_value_() const { return entering_ ? entry_value_now_() : accumulator_; }

  void fail_() {
    error_ = true;
    entering_ = false;
    entry_computed_ = false;
    pending_ = Op::NONE;
    repeat_op_ = Op::NONE;
  }

  // A digit or the point starts a typed number unless one is being typed.
  void begin_typing_() {
    if (entering_ && !entry_computed_) return;
    if (pending_ == Op::NONE) expression_.clear();  // a new calculation
    entry_.clear();
    entry_negative_ = false;
    entry_computed_ = false;
    entering_ = true;
    result_shown_ = false;
  }

  void digit_(char digit) {
    begin_typing_();
    if (entry_ == "0") {
      entry_[0] = digit;
      return;
    }
    if (digit_count_(entry_) >= static_cast<size_t>(MAX_ENTRY_DIGITS)) return;
    entry_.push_back(digit);
  }

  void point_() {
    begin_typing_();
    if (entry_.find('.') != std::string::npos) return;
    if (entry_.empty()) entry_ = "0";
    if (digit_count_(entry_) >= static_cast<size_t>(MAX_ENTRY_DIGITS)) return;
    entry_.push_back('.');
  }

  void operation_(Op op) {
    if (entering_) {
      const double operand = entry_value_now_();
      if (pending_ != Op::NONE) {
        if (!apply_(pending_, accumulator_, operand, accumulator_)) {
          expression_ = format_number(accumulator_) + " " + symbol_(pending_) + " " + format_number(operand);
          fail_();
          return;
        }
      } else {
        accumulator_ = operand;
      }
    }
    // Not typing: the shown value stays the left operand, and a second
    // operator in a row replaces the first.
    pending_ = op;
    entering_ = false;
    entry_computed_ = false;
    result_shown_ = false;
    expression_ = format_number(accumulator_) + " " + symbol_(op);
  }

  void equals_() {
    if (pending_ != Op::NONE) {
      const double left = accumulator_;
      const double right = shown_value_();
      const Op op = pending_;
      expression_ = format_number(left) + " " + symbol_(op) + " " + format_number(right);
      if (!apply_(op, left, right, accumulator_)) {
        fail_();
        return;
      }
      repeat_op_ = op;
      repeat_operand_ = right;
      pending_ = Op::NONE;
    } else if (repeat_op_ != Op::NONE) {
      const double left = shown_value_();
      expression_ = format_number(left) + " " + symbol_(repeat_op_) + " " + format_number(repeat_operand_);
      const Op op = repeat_op_;
      const double right = repeat_operand_;
      if (!apply_(op, left, right, accumulator_)) {
        fail_();
        return;
      }
    } else {
      if (entering_ && !settle_(entry_value_now_(), accumulator_)) {
        fail_();
        return;
      }
      expression_.clear();
    }
    entering_ = false;
    entry_computed_ = false;
    result_shown_ = true;
  }

  void percent_() {
    double value = shown_value_();
    if (pending_ == Op::ADD || pending_ == Op::SUBTRACT) {
      value = round_significant(accumulator_ * value / 100.0, ARITHMETIC_DIGITS);
    } else {
      value = round_significant(value / 100.0, ARITHMETIC_DIGITS);
    }
    if (!settle_(value, value)) {
      fail_();
      return;
    }
    if (pending_ == Op::NONE) expression_.clear();
    entry_value_ = value;
    entry_computed_ = true;
    entering_ = true;
    result_shown_ = false;
  }

  void sign_() {
    if (entering_) {
      if (entry_computed_) entry_value_ = -entry_value_;
      else entry_negative_ = !entry_negative_;
      return;
    }
    if (pending_ != Op::NONE || accumulator_ == 0.0) {
      // Nothing typed yet: start a negative number ("-0", then the digits).
      begin_typing_();
      entry_ = "0";
      entry_negative_ = true;
      return;
    }
    accumulator_ = -accumulator_;
    expression_.clear();
  }

  void backspace_() {
    if (!entering_ || entry_computed_) return;
    if (!entry_.empty()) entry_.pop_back();
    if (entry_.empty()) {
      entry_ = "0";
      entry_negative_ = false;
    }
  }

  double accumulator_{0.0};      // left operand, or the last result
  Op pending_{Op::NONE};         // operator waiting for its right operand
  Op repeat_op_{Op::NONE};       // what "=" did last, for the next "="
  double repeat_operand_{0.0};
  std::string entry_;            // digits being typed: "1250", "3.6", "0." (no sign)
  bool entry_negative_{false};
  bool entering_{false};         // the display shows the entry
  bool entry_computed_{false};   // the entry is entry_value_ (from "%"), not typed digits
  double entry_value_{0.0};
  bool result_shown_{false};     // "=" was the last key
  bool error_{false};
  std::string expression_;
};

}  // namespace espdesktop::sheets::calculator
