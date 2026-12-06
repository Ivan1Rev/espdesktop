#pragma once

// Weather (fork add-on, phase P3): what the weather widget, the weather sheet
// and the clock-bar weather slot show for the info feed's data. No LVGL, so
// the host tests can run it (tests/firmware/info_state_test.cpp).
//
// Icons are Material Design Icons code points. Every one of them is in the
// 44 px card icon font (product/v2/icons.json, names "Weather ...") AND in the
// 24 px status font (common/assets/network_status_glyphs.yaml), so the same
// UTF-8 string works at both sizes.

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "info_state.h"

namespace espdesktop::weather {

inline constexpr const char *ICON_SUNNY = "\U000F0599";                // weather-sunny
inline constexpr const char *ICON_NIGHT = "\U000F0594";                // weather-night
inline constexpr const char *ICON_PARTLY_CLOUDY = "\U000F0595";        // weather-partly-cloudy
inline constexpr const char *ICON_NIGHT_PARTLY_CLOUDY = "\U000F0F31";  // weather-night-partly-cloudy
inline constexpr const char *ICON_CLOUDY = "\U000F0590";               // weather-cloudy
inline constexpr const char *ICON_FOG = "\U000F0591";                  // weather-fog
inline constexpr const char *ICON_RAINY = "\U000F0597";                // weather-rainy
inline constexpr const char *ICON_POURING = "\U000F0596";              // weather-pouring
inline constexpr const char *ICON_PARTLY_RAINY = "\U000F0F33";         // weather-partly-rainy
inline constexpr const char *ICON_SNOWY = "\U000F0598";                // weather-snowy
inline constexpr const char *ICON_SNOWY_HEAVY = "\U000F0F36";          // weather-snowy-heavy
inline constexpr const char *ICON_SNOWY_RAINY = "\U000F067F";          // weather-snowy-rainy
inline constexpr const char *ICON_LIGHTNING_RAINY = "\U000F067E";      // weather-lightning-rainy
// No data yet. Only in the 44 px card icon font ("Cloud Off").
inline constexpr const char *ICON_NO_DATA = "\U000F0164";              // cloud-off-outline

// Colours (0xRRGGBB): the sun is yellow as in the mock-ups, everything else
// takes the text colour.
inline constexpr uint32_t SUN_YELLOW = 0xFFD25A;

struct Look {
  const char *icon;
  const char *text;  // "" for a code the table does not know
  bool sun;          // draw the icon in SUN_YELLOW
};

// WMO weather code (what Open-Meteo reports) -> icon and short wording
// (contract table, info-feed-contract.md section 5.1). `is_day` picks the
// sun or the moon for clear and partly cloudy skies.
inline Look look(uint32_t code, bool is_day) {
  switch (code) {
    case 0: return is_day ? Look{ICON_SUNNY, "Sunny", true} : Look{ICON_NIGHT, "Clear", false};
    case 1:
      return is_day ? Look{ICON_PARTLY_CLOUDY, "Mostly sunny", false}
                    : Look{ICON_NIGHT_PARTLY_CLOUDY, "Mostly clear", false};
    case 2:
      return is_day ? Look{ICON_PARTLY_CLOUDY, "Partly cloudy", false}
                    : Look{ICON_NIGHT_PARTLY_CLOUDY, "Partly cloudy", false};
    case 3: return {ICON_CLOUDY, "Cloudy", false};
    case 45:
    case 48: return {ICON_FOG, "Fog", false};
    case 51:
    case 53:
    case 55: return {ICON_RAINY, "Drizzle", false};
    case 56:
    case 57: return {ICON_SNOWY_RAINY, "Freezing drizzle", false};
    case 61: return {ICON_RAINY, "Light rain", false};
    case 63: return {ICON_RAINY, "Rain", false};
    case 65: return {ICON_POURING, "Heavy rain", false};
    case 66:
    case 67: return {ICON_SNOWY_RAINY, "Freezing rain", false};
    case 71: return {ICON_SNOWY, "Light snow", false};
    case 73:
    case 77: return {ICON_SNOWY, "Snow", false};
    case 75: return {ICON_SNOWY_HEAVY, "Heavy snow", false};
    case 80:
    case 81:
    case 82: return {ICON_PARTLY_RAINY, "Showers", false};
    case 85:
    case 86: return {ICON_SNOWY, "Snow showers", false};
    case 95:
    case 96:
    case 99: return {ICON_LIGHTNING_RAINY, "Thunderstorm", false};
    default: return {ICON_CLOUDY, "", false};
  }
}

// "24°" ("-3°"); the degree sign is U+00B0 (in every text font).
inline std::string degrees(int value) { return std::to_string(value) + "\xC2\xB0"; }

// "°C" / "°F", the small unit after the widget's big number.
inline std::string unit_suffix(char unit) { return std::string("\xC2\xB0") + (unit == 'F' ? "F" : "C"); }

// "26° / 18°"
inline std::string high_low(int high, int low) { return degrees(high) + " / " + degrees(low); }

// "Sunny · 26° / 18°" (the widget's second line); the wording alone when
// today's range is unknown, the range alone for an unknown code.
inline std::string summary_line(const info::Weather &w) {
  const Look l = look(w.code, w.is_day);
  std::string line = l.text;
  if (const info::WeatherDay *today = w.day(0)) {
    if (!line.empty()) line += " \xC2\xB7 ";
    line += high_low(today->high, today->low);
  }
  return line;
}

// "26° / 18°" (today's range alone; the summary when the wording does not
// fit), or the wording when today is unknown.
inline std::string range_line(const info::Weather &w) {
  if (const info::WeatherDay *today = w.day(0)) return high_low(today->high, today->low);
  return look(w.code, w.is_day).text;
}

// "Sunny · feels like 25°" (the sheet's subtitle).
inline std::string feels_line(const info::Weather &w) {
  const Look l = look(w.code, w.is_day);
  std::string line = l.text;
  if (!line.empty()) line += " \xC2\xB7 ";
  line += "feels like " + degrees(w.feels_like);
  return line;
}

inline const char *day_label(int offset) {
  return offset < 0 ? "Yesterday" : (offset == 0 ? "Today" : "Tomorrow");
}

inline const char *day_label_caps(int offset) {
  return offset < 0 ? "YESTERDAY" : (offset == 0 ? "TODAY" : "TOMORROW");
}

// "Rain 60%"; "" when the service had no chance of rain for that day.
inline std::string rain_line(int rain) {
  if (rain < 0) return {};
  return "Rain " + std::to_string(rain) + "%";
}

// The hour strip's labels: "Now" for the first entry, then "16:00" (24-hour
// panel) or "4 PM" (12-hour panel).
inline std::string hour_label(size_t index, uint32_t hour, bool use_12h) {
  if (index == 0) return "Now";
  char text[12];
  if (use_12h) {
    const unsigned h12 = hour % 12 == 0 ? 12u : static_cast<unsigned>(hour % 12);
    std::snprintf(text, sizeof(text), "%u %s", h12, hour < 12 ? "AM" : "PM");
  } else {
    std::snprintf(text, sizeof(text), "%02u:00", static_cast<unsigned>(hour % 24));
  }
  return text;
}

// How old the data is, for the "old" hints: "3 h old", "2 d old".
inline std::string age_text(uint32_t age_seconds) {
  if (age_seconds >= 2u * 86400u) return std::to_string(age_seconds / 86400u) + " d old";
  if (age_seconds >= 3600u) return std::to_string(age_seconds / 3600u) + " h old";
  return std::to_string(age_seconds / 60u) + " min old";
}

// The wide widget's second line, longest first; the widget shows the first
// that fits. Live: "Sunny · 26° / 18°", "26° / 18°". Stale: the same with
// " · 3 h old" (or " · old" without a clock), then the age alone.
inline std::vector<std::string> wide_lines(const info::Weather &w, bool stale, uint32_t age_seconds) {
  std::vector<std::string> lines;
  const std::string summary = summary_line(w), range = range_line(w);
  if (!stale) {
    lines.push_back(summary);
    if (range != summary) lines.push_back(range);
    return lines;
  }
  const std::string age = age_seconds > 0 ? age_text(age_seconds) : std::string("old");
  lines.push_back(summary + " \xC2\xB7 " + age);
  if (range != summary) lines.push_back(range + " \xC2\xB7 " + age);
  lines.push_back(age_seconds > 0 ? age : std::string("Old data"));
  return lines;
}

// ---------------------------------------------------------------------------
// Widget arrangement by card size
// ---------------------------------------------------------------------------

enum class WidgetLayout : uint8_t {
  COMPACT,  // 1x1 and tall: icon, temperature, wording, stacked and centred
  WIDE,     // 2x1: icon, big temperature + summary, "Tomorrow" column at the right
  LARGE,    // 2x2: the wide block on top and the three-day row under it
};

inline WidgetLayout widget_layout(int32_t width, int32_t height) {
  if (width >= 250 && height >= 250) return WidgetLayout::LARGE;
  if (width >= height * 3 / 2 && width >= 220) return WidgetLayout::WIDE;
  return WidgetLayout::COMPACT;
}

// What the widget and the clock bar draw right now.
enum class Shown : uint8_t {
  NO_DATA,  // nothing ever arrived (or it was forgotten)
  LIVE,
  STALE,    // keeps the values, dimmed, with an "old" hint
};

inline Shown shown_state(bool have, bool stale) {
  if (!have) return Shown::NO_DATA;
  return stale ? Shown::STALE : Shown::LIVE;
}

// The 1x1 widget's bottom line and the wide widget's second line while stale.
inline std::string stale_hint(const info::Weather &w, bool compact, uint32_t age_seconds) {
  if (compact) return age_seconds > 0 ? age_text(age_seconds) : std::string("Old data");
  std::string line = summary_line(w);
  if (!line.empty()) line += " \xC2\xB7 ";
  return line + (age_seconds > 0 ? age_text(age_seconds) : std::string("old"));
}

}  // namespace espdesktop::weather
