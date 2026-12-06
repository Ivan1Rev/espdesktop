#pragma once
#include <string_view>

namespace espdesktop {
inline bool page_card_owns_subpage(std::string_view type, std::string_view sensor,
                                  std::string_view options) {
  if (type == "subpage") return true;
  if (type != "companion" || !sensor.empty()) return false;
  while (!options.empty()) {
    const auto end = options.find(',');
    if (options.substr(0, end) == "app_shortcuts") return true;
    if (end == std::string_view::npos) break;
    options.remove_prefix(end + 1);
  }
  return false;
}

// Fork add-on (several home pages): a hidden root folder card whose page is an
// extra home page (pages 2..5) instead of a folder. Only owners above the
// visible root grid qualify; the page has no Back cell.
inline bool page_card_is_home_page_owner(std::string_view type, std::string_view options) {
  if (type != "subpage") return false;
  while (!options.empty()) {
    const auto end = options.find(',');
    if (options.substr(0, end) == "home_page") return true;
    if (end == std::string_view::npos) break;
    options.remove_prefix(end + 1);
  }
  return false;
}
constexpr int HOME_PAGE_MAX_PAGES = 5;
} // namespace espdesktop
