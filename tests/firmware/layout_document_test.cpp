// Host tests for the saved-layout document operations
// (components/espdesktop/layout_document.h): which records are layout and
// which are settings, extract, merge (settings kept, cards / pages replaced),
// the fingerprint (independent of dictionary numbering) and the thumbnail
// summary.

#include <cstdint>
#include <cstdio>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "layout_document.h"

using namespace espdesktop;
using namespace espdesktop::layouts;
using namespace espdesktop::configuration;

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

namespace {

using Bytes = std::vector<uint8_t>;
const Allocate ALLOC = ConfigurationBuffer::allocate_host;
const Release FREE = ConfigurationBuffer::release_host;

struct Card {
  uint16_t page;  // page id
  uint16_t slot;
  std::string type, entity, label, options, sensor;
};
struct Page {
  uint16_t id;
  uint16_t parent;
  uint16_t owner;  // card id
  std::string order;
};
struct Doc {
  std::string profile = "guition-esp32-s3-4848s040";
  std::string root_order;
  std::vector<Card> cards;  // card id = index + 1 + id_offset
  std::vector<Page> pages;
  std::vector<std::pair<std::string, std::string>> settings;
  uint16_t id_offset = 0;      // shifts card ids, to prove ids do not matter
  bool reverse_strings = false;  // numbers the dictionary differently
};

// Builds a v2 document with PanelConfigV2Writer (STRING ids assigned in
// first-use order, optionally reversed).
Bytes build(const Doc &d) {
  std::vector<std::string> strings;
  auto want = [&](const std::string &s) {
    if (s.empty()) return;
    for (auto &x : strings)
      if (x == s) return;
    strings.push_back(s);
  };
  want(d.root_order);
  for (auto &c : d.cards) { want(c.type); want(c.entity); want(c.label); want(c.options); want(c.sensor); }
  for (auto &p : d.pages) want(p.order);
  for (auto &s : d.settings) { want(s.first); want(s.second); }
  if (d.reverse_strings) std::reverse(strings.begin(), strings.end());
  auto sid = [&](const std::string &s) -> uint16_t {
    if (s.empty()) return 0;
    for (size_t i = 0; i < strings.size(); ++i)
      if (strings[i] == s) return uint16_t(i + 1);
    return 0;
  };
  // Entities: one per distinct entity / sensor text, id = 100 + n.
  std::vector<std::string> entities;
  auto eid = [&](const std::string &s) -> uint16_t {
    if (s.empty()) return 0;
    for (size_t i = 0; i < entities.size(); ++i)
      if (entities[i] == s) return uint16_t(100 + i);
    entities.push_back(s);
    return uint16_t(100 + entities.size() - 1);
  };
  Bytes out(65536);
  PanelConfigV2Writer w(out.data(), out.size());
  w.begin();
  PanelConfigV2Record r;
  r.kind = PanelConfigV2Kind::DEVICE_PROFILE;
  r.text = d.profile;
  CHECK(w.append(r) == PanelConfigStatus::OK);
  for (size_t i = 0; i < strings.size(); ++i) {
    r = {};
    r.kind = PanelConfigV2Kind::STRING;
    r.id = uint16_t(i + 1);
    r.text = strings[i];
    CHECK(w.append(r) == PanelConfigStatus::OK);
  }
  r = {};
  r.kind = PanelConfigV2Kind::PAGE;
  r.id = 0;
  r.first = PANEL_CONFIG_V2_NO_ID;
  r.second = PANEL_CONFIG_V2_NO_ID;
  r.third = sid(d.root_order);
  CHECK(w.append(r) == PanelConfigStatus::OK);
  for (auto &p : d.pages) {
    r = {};
    r.kind = PanelConfigV2Kind::PAGE;
    r.id = p.id;
    r.first = p.parent;
    r.second = uint16_t(p.owner + d.id_offset);
    r.third = sid(p.order);
    CHECK(w.append(r) == PanelConfigStatus::OK);
  }
  for (size_t i = 0; i < d.cards.size(); ++i) {
    const Card &c = d.cards[i];
    r = {};
    r.kind = PanelConfigV2Kind::CARD;
    r.id = uint16_t(i + 1 + d.id_offset);
    r.first = c.page;
    r.second = c.slot;
    auto set = [&](PanelConfigV2Field f, uint16_t id) {
      if (!id) return;
      r.fields[size_t(f)] = id;
      r.field_mask |= uint16_t(1u << size_t(f));
    };
    set(PanelConfigV2Field::ENTITY, eid(c.entity));
    set(PanelConfigV2Field::LABEL, sid(c.label));
    set(PanelConfigV2Field::SENSOR, eid(c.sensor));
    set(PanelConfigV2Field::TYPE, sid(c.type));
    set(PanelConfigV2Field::OPTIONS, sid(c.options));
    CHECK(w.append(r) == PanelConfigStatus::OK);
  }
  for (size_t i = 0; i < entities.size(); ++i) {
    r = {};
    r.kind = PanelConfigV2Kind::ENTITY;
    r.id = uint16_t(100 + i);
    r.first = sid(entities[i]);
    if (!r.first) {
      // Entity texts must be strings too.
      std::cerr << "entity text missing\n";
    }
    CHECK(w.append(r) == PanelConfigStatus::OK);
  }
  for (auto &p : d.pages) {
    // Folder cards (subpage type) navigate to their page.
    r = {};
    r.kind = PanelConfigV2Kind::NAVIGATION;
    r.id = uint16_t(p.owner + d.id_offset);
    r.first = p.id;
    CHECK(w.append(r) == PanelConfigStatus::OK);
  }
  for (auto &s : d.settings) {
    r = {};
    r.kind = PanelConfigV2Kind::SETTING;
    r.id = sid(s.first);
    r.first = sid(s.second);
    CHECK(w.append(r) == PanelConfigStatus::OK);
  }
  Bytes workspace(8 * 4096);
  size_t size = 0;
  const auto status = w.finish(workspace.data(), workspace.size(), &size);
  if (status != PanelConfigStatus::OK) std::cerr << "build failed " << int(status) << "\n";
  CHECK(status == PanelConfigStatus::OK);
  out.resize(size);
  return out;
}

// The owner-like layout: page 1 apps + folder + music widget, a hidden
// home-page owner (slot 29) with page 2 of widgets, settings.
Doc work_doc() {
  Doc d;
  d.root_order = "1,4,3,5,2";
  d.cards = {
      {0, 1, "companion", "linux.com.anthropic.Claude", "Claude", "", ""},
      {0, 2, "subpage", "", "Processor", "subpage_kind=companion_stat", ""},
      {0, 3, "companion", "linux.obsidian", "Obsidian", "", ""},
      {0, 4, "widget", "", "", "widget_kind=now_playing", ""},
      {0, 5, "companion", "shortcut.control+s", "Save", "", ""},
      {0, 29, "subpage", "", "", "home_page", ""},
      {1, 1, "companion_mac_lock", "shortcut.command+control+q", "Lock", "", ""},
      {2, 1, "widget", "", "", "widget_kind=clock,widget_seconds", ""},
      {2, 2, "widget", "", "", "widget_kind=date", ""},
  };
  // Page 1 = folder of card 2 (root slot 2); page 2 = home page owned by card 6.
  d.pages = {{1, 0, 2, "B,1"}, {2, 0, 6, "1w,,2"}};
  d.settings = {{"button_order", "1,4,3,5,2"},
                {"screen_timezone", "Europe/London (GMT+0)"},
                {"screen_clock_bar", "1"},
                {"display_warmth", "0"}};
  return d;
}

Doc minimal_doc() {
  Doc d;
  d.root_order = "1,2,3";
  d.cards = {{0, 1, "companion", "linux.kitty", "kitty", "", ""},
             {0, 2, "widget", "", "", "widget_kind=clock", ""},
             {0, 3, "companion", "shortcut.control+p", "Print", "", ""}};
  d.settings = {{"button_order", "1,2,3"},
                {"screen_timezone", "Europe/London"},
                {"screen_clock_bar", "0"},
                {"web_onboarding_complete", "1"}};
  return d;
}

struct Parsed {
  std::map<std::string, std::string> settings;
  size_t cards = 0, pages = 0, navigations = 0;
};
Parsed parse(const Bytes &doc) {
  Parsed p;
  doc_detail::Document d(doc.data(), doc.size(), ALLOC, FREE);
  CHECK(d.open() == DocStatus::OK);
  PanelConfigV2Record r;
  for (size_t i = 0; i < d.reader().record_count(); ++i) {
    d.reader().record(i, &r);
    if (r.kind == PanelConfigV2Kind::SETTING)
      p.settings[std::string(d.reader().string(r.id))] = std::string(d.reader().string(r.first));
    if (r.kind == PanelConfigV2Kind::CARD) ++p.cards;
    if (r.kind == PanelConfigV2Kind::PAGE) ++p.pages;
    if (r.kind == PanelConfigV2Kind::NAVIGATION) ++p.navigations;
  }
  return p;
}

uint32_t fp(const Bytes &doc) { return layout_fingerprint(doc.data(), doc.size(), ALLOC, FREE); }

Bytes extract(const Bytes &doc) {
  Bytes out(doc.size());
  size_t size = 0;
  CHECK(extract_layout(doc.data(), doc.size(), out.data(), out.size(), &size, ALLOC, FREE) == DocStatus::OK);
  out.resize(size);
  return out;
}

Bytes merge(const Bytes &current, const Bytes &layout, DocStatus expect = DocStatus::OK) {
  Bytes out(current.size() + layout.size());
  size_t size = 0;
  CHECK(merge_layout(current.data(), current.size(), layout.data(), layout.size(), out.data(), out.size(), &size,
                     ALLOC, FREE) == expect);
  out.resize(size);
  return out;
}

void test_split() {
  const Bytes work = build(work_doc());
  const Bytes layout = extract(work);
  const Parsed p = parse(layout);
  // Only button_order of the settings is layout.
  CHECK(p.settings.size() == 1);
  CHECK(p.settings.at("button_order") == "1,4,3,5,2");
  CHECK(p.cards == 9);
  CHECK(p.pages == 3);
  CHECK(p.navigations == 2);
  CHECK(layout.size() < work.size());
  // Same layout, same fingerprint.
  CHECK(fp(layout) == fp(work));
  CHECK(fp(layout) != 0);
  // Extract twice is stable.
  CHECK(extract(layout) == layout);
}

void test_merge_keeps_settings() {
  const Bytes work = build(work_doc());
  const Bytes minimal = build(minimal_doc());
  const Bytes work_layout = extract(work);
  // Apply "Work" while the panel shows "Minimal" with its own settings.
  const Bytes merged = merge(minimal, work_layout);
  const Parsed m = parse(merged);
  const Parsed before = parse(minimal);
  // Every setting except button_order is exactly the current one.
  for (const auto &[key, value] : before.settings) {
    if (key == "button_order") continue;
    CHECK(m.settings.count(key) == 1);
    CHECK(m.settings.at(key) == value);
  }
  CHECK(m.settings.size() == before.settings.size());
  CHECK(m.settings.at("button_order") == "1,4,3,5,2");
  // Settings of the stored layout's source never travel.
  CHECK(m.settings.count("display_warmth") == 0);
  // Cards / pages are the layout's.
  CHECK(m.cards == 9);
  CHECK(m.pages == 3);
  CHECK(fp(merged) == fp(work_layout));
  CHECK(fp(merged) != fp(minimal));
  // And back.
  const Bytes back = merge(merged, extract(minimal));
  CHECK(fp(back) == fp(minimal));
  const Parsed b = parse(back);
  CHECK(b.settings == before.settings);
  CHECK(b.cards == 3);
  CHECK(b.pages == 1);
}

void test_fingerprint_ignores_numbering() {
  Doc d = work_doc();
  const uint32_t base = fp(build(d));
  d.reverse_strings = true;
  CHECK(fp(build(d)) == base);
  d.id_offset = 40;
  CHECK(fp(build(d)) == base);
  // Settings do not count.
  d.settings.push_back({"screen_rotation", "180"});
  CHECK(fp(build(d)) == base);
  // A changed label, option, order or position does.
  Doc e = work_doc();
  e.cards[0].label = "Claude AI";
  CHECK(fp(build(e)) != base);
  e = work_doc();
  e.cards[7].options = "widget_kind=clock";
  CHECK(fp(build(e)) != base);
  e = work_doc();
  e.root_order = "1,3,4,5,2";
  e.settings[0].second = e.root_order;
  CHECK(fp(build(e)) != base);
  e = work_doc();
  e.pages[1].order = "1,2";
  CHECK(fp(build(e)) != base);
}

void test_profile_mismatch() {
  Doc other = minimal_doc();
  other.profile = "guition-esp32-p4-jc1060p470";
  const Bytes work = build(work_doc());
  merge(work, extract(build(other)), DocStatus::PROFILE_MISMATCH);
}

void test_invalid_inputs() {
  Bytes junk(64, 0x41);
  Bytes out(256);
  size_t size = 0;
  CHECK(extract_layout(junk.data(), junk.size(), out.data(), out.size(), &size, ALLOC, FREE) ==
        DocStatus::INVALID_DOCUMENT);
  CHECK(layout_fingerprint(junk.data(), junk.size(), ALLOC, FREE) == 0);
  const Bytes work = build(work_doc());
  // Output too small.
  Bytes tiny(40);
  CHECK(extract_layout(work.data(), work.size(), tiny.data(), tiny.size(), &size, ALLOC, FREE) ==
        DocStatus::TOO_LARGE);
  // A truncated document.
  Bytes cut(work.begin(), work.begin() + long(work.size() / 2));
  CHECK(extract_layout(cut.data(), cut.size(), out.data(), out.size(), &size, ALLOC, FREE) ==
        DocStatus::INVALID_DOCUMENT);
}

void test_summary() {
  const Bytes work = build(work_doc());
  Summary s;
  CHECK(summarize_layout(work.data(), work.size(), &s, ALLOC, FREE) == DocStatus::OK);
  CHECK(s.pages == 2);
  // Page 1, order 1,4,3,5,2: app, widget, app / shortcut, folder.
  CHECK(std::string(s.cells[0].data(), 9) == "awasf....");
  // Page 2, order 1w,,2: wide clock covers two cells, then the date.
  CHECK(std::string(s.cells[1].data(), 9) == "www......");
  CHECK(s.cards == 7);
  CHECK(std::string(s.cells[2].data(), 9) == ".........");
  const Bytes minimal = build(minimal_doc());
  CHECK(summarize_layout(minimal.data(), minimal.size(), &s, ALLOC, FREE) == DocStatus::OK);
  CHECK(s.pages == 1);
  CHECK(s.cards == 3);
  CHECK(std::string(s.cells[0].data(), 9) == "aws......");
}

void test_card_kinds() {
  using doc_detail::card_kind;
  CHECK(card_kind("", "", "", "") == CellKind::EMPTY);
  CHECK(card_kind("widget", "", "", "widget_kind=tools") == CellKind::WIDGET);
  CHECK(card_kind("companion", "linux.kitty", "", "") == CellKind::APP);
  CHECK(card_kind("companion", "linux.codium", "", "app_shortcuts") == CellKind::APP);
  CHECK(card_kind("companion", "shortcut.control+s", "", "") == CellKind::SHORTCUT);
  CHECK(card_kind("companion", "stat.cpu", "", "") == CellKind::SHORTCUT);
  CHECK(card_kind("subpage", "", "", "") == CellKind::FOLDER);
  CHECK(card_kind("light_switch", "light.desk", "", "") == CellKind::OTHER);
}

}  // namespace

int main() {
  test_split();
  test_merge_keeps_settings();
  test_fingerprint_ignores_numbering();
  test_profile_mismatch();
  test_invalid_inputs();
  test_summary();
  test_card_kinds();
  std::cout << checks << " checks, " << failures << " failures\n";
  return failures ? 1 : 0;
}
