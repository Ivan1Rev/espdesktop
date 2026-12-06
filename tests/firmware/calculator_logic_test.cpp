// Host tests for the calculator sheet's pure logic
// (components/espdesktop/sheets/calculator_logic.h).

#include <cmath>
#include <iostream>
#include <limits>
#include <string>

#include "calculator_logic.h"

using namespace espdesktop::sheets::calculator;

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

#define CHECK_TEXT(actual, expected)                                            \
  do {                                                                          \
    ++checks;                                                                   \
    const std::string actual_text = (actual);                                   \
    const std::string expected_text = (expected);                               \
    if (actual_text != expected_text) {                                         \
      std::cerr << __FILE__ << ":" << __LINE__ << ": got \"" << actual_text     \
                << "\", expected \"" << expected_text << "\"\n";                \
      ++failures;                                                               \
    }                                                                           \
  } while (false)

static const char *const TIMES = "\xC3\x97";
static const char *const DIVIDED = "\xC3\xB7";
static const char *const MINUS = "\xE2\x80\x93";

// Key strokes as text: digits and "." as they are, "+ - * /" operators,
// "=" equals, "%" percent, "n" sign change, "<" backspace, "C" all clear.
static void type(Calculator &calculator, const char *keys) {
  for (const char *p = keys; *p; ++p) {
    switch (*p) {
      case ' ':
        break;
      case '.':
        calculator.press(Key::POINT);
        break;
      case '+':
        calculator.press(Key::ADD);
        break;
      case '-':
        calculator.press(Key::SUBTRACT);
        break;
      case '*':
        calculator.press(Key::MULTIPLY);
        break;
      case '/':
        calculator.press(Key::DIVIDE);
        break;
      case '=':
        calculator.press(Key::EQUALS);
        break;
      case '%':
        calculator.press(Key::PERCENT);
        break;
      case 'n':
        calculator.press(Key::SIGN);
        break;
      case '<':
        calculator.press(Key::BACKSPACE);
        break;
      case 'C':
        calculator.press(Key::CLEAR);
        break;
      default:
        if (*p >= '0' && *p <= '9') {
          calculator.press(static_cast<Key>(static_cast<int>(Key::DIGIT_0) + (*p - '0')));
        } else {
          std::cerr << "bad key in test: " << *p << "\n";
          ++failures;
        }
    }
  }
}

static std::string shows(const char *keys) {
  Calculator calculator;
  type(calculator, keys);
  return calculator.display();
}

static std::string expression(const char *keys) {
  Calculator calculator;
  type(calculator, keys);
  return calculator.expression();
}

static void test_required_cases() {
  // The four cases the phase brief names.
  CHECK_TEXT(shows("1250*3.67="), "4,587.5");
  CHECK_TEXT(expression("1250*3.67="), std::string("1,250 ") + TIMES + " 3.67");
  CHECK_TEXT(shows("0.1+0.2="), "0.3");
  CHECK_TEXT(shows("5/0="), "Error");
  CHECK_TEXT(expression("5/0="), std::string("5 ") + DIVIDED + " 0");
  CHECK_TEXT(shows("200+10%"), "20");
  CHECK_TEXT(shows("200+10%="), "220");
  CHECK_TEXT(shows("2+3="), "5");
  CHECK_TEXT(shows("2+3=="), "8");
  CHECK_TEXT(shows("2+3==="), "11");
}

static void test_entry() {
  CHECK_TEXT(shows(""), "0");
  CHECK_TEXT(shows("7"), "7");
  CHECK_TEXT(shows("007"), "7");
  CHECK_TEXT(shows("0000"), "0");
  CHECK_TEXT(shows("1250"), "1,250");
  CHECK_TEXT(shows("1234567"), "1,234,567");
  CHECK_TEXT(shows("123456789"), "123,456,789");
  // At most nine digits can be typed.
  CHECK_TEXT(shows("1234567890"), "123,456,789");
  CHECK_TEXT(shows("."), "0.");
  CHECK_TEXT(shows(".5"), "0.5");
  CHECK_TEXT(shows("..5"), "0.5");
  CHECK_TEXT(shows("1.2.3"), "1.23");
  // The entry is shown as typed, trailing zeros included.
  CHECK_TEXT(shows("3.60"), "3.60");
  CHECK_TEXT(shows("0.0"), "0.0");
  CHECK_TEXT(shows("0.00000001"), "0.00000001");
  CHECK_TEXT(shows("0.000000019"), "0.00000001");
  CHECK_TEXT(shows("123456789."), "123,456,789");
  CHECK_TEXT(shows("12345.6789"), "12,345.6789");
  // A result has no trailing zeros.
  CHECK_TEXT(shows("3.60="), "3.6");
  CHECK_TEXT(shows("3.00="), "3");
}

static void test_backspace() {
  CHECK_TEXT(shows("123<"), "12");
  CHECK_TEXT(shows("1<"), "0");
  CHECK_TEXT(shows("1<<<"), "0");
  CHECK_TEXT(shows("12.5<"), "12.");
  CHECK_TEXT(shows("12.<"), "12");
  CHECK_TEXT(shows("1<5"), "5");
  CHECK_TEXT(shows("5n<"), "0");
  // Backspace edits the number being typed and nothing else.
  CHECK_TEXT(shows("2+3=<"), "5");
  CHECK_TEXT(shows("12+<"), "12");
  CHECK_TEXT(shows("200+10%<"), "20");
  CHECK_TEXT(shows("12+34<="), "15");
}

static void test_operations() {
  CHECK_TEXT(shows("6/4="), "1.5");
  CHECK_TEXT(shows("100-250="), "-150");
  CHECK_TEXT(shows("12+3"), "3");
  CHECK_TEXT(shows("12+"), "12");
  CHECK_TEXT(shows("9*9="), "81");
  // Immediate execution: each operator finishes the one before it.
  CHECK_TEXT(shows("2+3*4="), "20");
  CHECK_TEXT(shows("2+3*"), "5");
  CHECK_TEXT(shows("10-2-3-1="), "4");
  CHECK_TEXT(shows("2*3*4*5="), "120");
  // A second operator in a row replaces the first.
  CHECK_TEXT(shows("2+*3="), "6");
  CHECK_TEXT(shows("8-+/2="), "4");
  // "=" without a right operand uses the left one.
  CHECK_TEXT(shows("2+="), "4");
  CHECK_TEXT(shows("2*="), "4");
  CHECK_TEXT(shows("2*=="), "8");
  CHECK_TEXT(shows("7="), "7");
  CHECK_TEXT(shows("="), "0");
  // Carrying on from a result.
  CHECK_TEXT(shows("2+3=*4="), "20");
  CHECK_TEXT(shows("2+3=7"), "7");
  // A number typed after "=" followed by "=" repeats the last operation.
  CHECK_TEXT(shows("2+3=7="), "10");
  CHECK_TEXT(shows("10/2=8="), "4");
  // A new calculation after a result forgets the old one.
  CHECK_TEXT(shows("2+3=7*2="), "14");
  CHECK_TEXT(shows("2+3=7*2=="), "28");
}

static void test_percent() {
  CHECK_TEXT(shows("50%"), "0.5");
  CHECK_TEXT(shows("50%%"), "0.005");
  CHECK_TEXT(shows("200*10%="), "20");
  CHECK_TEXT(shows("200-10%="), "180");
  CHECK_TEXT(shows("200/10%="), "2,000");
  CHECK_TEXT(shows("5+%"), "0.25");
  CHECK_TEXT(shows("5+%="), "5.25");
  CHECK_TEXT(shows("50=%"), "0.5");
  CHECK_TEXT(shows("%"), "0");
  // A digit after "%" starts a new number.
  CHECK_TEXT(shows("200+10%5"), "5");
  CHECK_TEXT(shows("200+10%5="), "205");
  CHECK_TEXT(shows("7%n"), "-0.07");
}

static void test_sign() {
  CHECK_TEXT(shows("5n"), "-5");
  CHECK_TEXT(shows("5nn"), "5");
  CHECK_TEXT(shows("n"), "-0");
  CHECK_TEXT(shows("n5"), "-5");
  CHECK_TEXT(shows("1234567n"), "-1,234,567");
  CHECK_TEXT(shows("2+3=n"), "-5");
  CHECK_TEXT(shows("5+3n="), "2");
  CHECK_TEXT(shows("5*n3="), "-15");
  CHECK_TEXT(shows("8-3=n="), "-8");
  CHECK_TEXT(shows("0.5n"), "-0.5");
}

static void test_clear_and_error() {
  CHECK_TEXT(shows("5+C"), "0");
  CHECK_TEXT(expression("5+C"), "");
  CHECK_TEXT(shows("2+3=C="), "0");
  // Only a new number or AC leaves the error.
  CHECK_TEXT(shows("5/0=+"), "Error");
  CHECK_TEXT(shows("5/0=="), "Error");
  CHECK_TEXT(shows("5/0=%"), "Error");
  CHECK_TEXT(shows("5/0=n"), "Error");
  CHECK_TEXT(shows("5/0=<"), "Error");
  CHECK_TEXT(shows("5/0=7"), "7");
  CHECK_TEXT(shows("5/0=."), "0.");
  CHECK_TEXT(shows("5/0=C"), "0");
  CHECK_TEXT(shows("5/0=7+1="), "8");
  // Division by zero in the middle of a chain.
  CHECK_TEXT(shows("5/0+"), "Error");
  CHECK_TEXT(shows("0/0="), "Error");
  Calculator calculator;
  type(calculator, "5/0=");
  CHECK(calculator.error());
  type(calculator, "C");
  CHECK(!calculator.error());
}

static void test_precision_and_range() {
  CHECK_TEXT(shows("1/3="), "0.333333333");
  CHECK_TEXT(shows("2/3="), "0.666666667");
  CHECK_TEXT(shows("1/3*3="), "1");
  CHECK_TEXT(shows("0.3-0.3="), "0");
  CHECK_TEXT(shows("0.3-0.1="), "0.2");
  CHECK_TEXT(shows("1.1*1.1="), "1.21");
  CHECK_TEXT(shows("12345678.9-12345678.8="), "0.1");
  CHECK_TEXT(shows("0.7+0.1="), "0.8");
  CHECK_TEXT(shows("4.35*100="), "435");
  // From 1e9 up and below 1e-8 the display switches to "1.5e12".
  CHECK_TEXT(shows("999999999+1="), "1e9");
  CHECK_TEXT(shows("999999999*999999999="), "9.99999998e17");
  CHECK_TEXT(shows("0.00001/10000="), "1e-9");
  CHECK_TEXT(shows("150000*10000000="), "1.5e12");
  CHECK_TEXT(shows("999999999+0.4="), "999,999,999");
  // Overflow is an error, underflow is zero.
  CHECK_TEXT(shows("999999999*999999999=*=*="), "9.99999992e71");
  CHECK_TEXT(shows("999999999*999999999=*=*=*="), "Error");
  CHECK_TEXT(shows("0.00000001*0.00000001=*=*="), "1e-64");
  CHECK_TEXT(shows("0.00000001*0.00000001=*=*=*="), "0");
}

static void test_expression_line() {
  CHECK_TEXT(expression(""), "");
  CHECK_TEXT(expression("1250"), "");
  CHECK_TEXT(expression("1250*"), std::string("1,250 ") + TIMES);
  CHECK_TEXT(expression("1250*3"), std::string("1,250 ") + TIMES);
  CHECK_TEXT(expression("9-4"), std::string("9 ") + MINUS);
  CHECK_TEXT(expression("9-4="), std::string("9 ") + MINUS + " 4");
  CHECK_TEXT(expression("2+3*"), std::string("5 ") + TIMES);
  CHECK_TEXT(expression("2+3=="), "5 + 3");
  CHECK_TEXT(expression("2+3=7="), "7 + 3");
  CHECK_TEXT(expression("200+10%="), "200 + 20");
  // A new number after a result clears the line.
  CHECK_TEXT(expression("2+3=7"), "");
  CHECK_TEXT(expression("7="), "");
}

static void test_format_number() {
  CHECK_TEXT(format_number(0.0), "0");
  CHECK_TEXT(format_number(-0.0), "0");
  CHECK_TEXT(format_number(4587.5), "4,587.5");
  CHECK_TEXT(format_number(-4587.5), "-4,587.5");
  CHECK_TEXT(format_number(0.1 + 0.2), "0.3");
  CHECK_TEXT(format_number(1234.5678), "1,234.5678");
  CHECK_TEXT(format_number(123456789.0), "123,456,789");
  CHECK_TEXT(format_number(123456789.4), "123,456,789");
  CHECK_TEXT(format_number(999999999.5), "1e9");
  CHECK_TEXT(format_number(1e9), "1e9");
  CHECK_TEXT(format_number(-2.5e-9), "-2.5e-9");
  CHECK_TEXT(format_number(0.00000001), "0.00000001");
  CHECK_TEXT(format_number(1000.0), "1,000");
  CHECK_TEXT(format_number(999.0), "999");
  CHECK_TEXT(format_number(std::numeric_limits<double>::infinity()), "Error");
  CHECK_TEXT(format_number(std::nan("")), "Error");
  CHECK_TEXT(group_digits("1"), "1");
  CHECK_TEXT(group_digits("1250"), "1,250");
  CHECK_TEXT(group_digits("123456789"), "123,456,789");
  CHECK_TEXT(format_entry("", false), "0");
  CHECK_TEXT(format_entry("1250.", false), "1,250.");
  CHECK_TEXT(format_entry("0", true), "-0");
  // Never longer than the sheet can show, even in its smallest font.
  CHECK(format_number(-1.23456789e-99).size() <= 15);
  CHECK(format_number(-123456789.0).size() <= 12);
}

int main() {
  test_required_cases();
  test_entry();
  test_backspace();
  test_operations();
  test_percent();
  test_sign();
  test_clear_and_error();
  test_precision_and_range();
  test_expression_line();
  test_format_number();
  if (failures != 0) {
    std::cerr << failures << " of " << checks << " calculator checks failed\n";
    return 1;
  }
  std::cout << checks << " calculator checks passed\n";
  return 0;
}
