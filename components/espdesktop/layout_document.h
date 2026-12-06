#pragma once

// Saved layouts (fork add-on, phase P9): what a "layout" is inside the panel's
// configuration document, and the three operations on it. Pure C++, host
// tested by tests/firmware/layout_document_test.cpp.
//
// THE SPLIT (decided in P9, binding for later phases):
//   Layout   = the device profile record, every PAGE record (home page 1 =
//              root page, home pages 2..5 and every folder page), every CARD
//              record (with all nine fields: entity, label, icon, icon_on,
//              sensor, unit, type, precision, options = the per-card
//              options), every NAVIGATION record, every ENTITY record, the
//              SETTING "button_order" (the root order, which must equal the
//              root page's order) and the STRING records these use.
//   Settings = every other SETTING record (Wi-Fi is not in the document at
//              all; timezone, brightness, clock bar, theme, screensaver,
//              companion options, warm light ... all stay as they are).
// extract_layout() keeps the layout records of a document; merge_layout()
// builds "current settings + stored layout"; layout_fingerprint() hashes the
// layout part without depending on the document's dictionary numbering, so a
// document rewritten by the web editor still matches when nothing changed.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include "button_grid_order_parser.h"
#include "configuration_buffer.h"
#include "layout_store.h"
#include "page_owner_policy.h"
#include "panel_config_document_v2.h"

namespace espdesktop::layouts {

enum class DocStatus : uint8_t {
  OK,
  INVALID_DOCUMENT,
  PROFILE_MISMATCH,
  NO_MEMORY,
  TOO_LARGE,
};

inline const char *doc_status_text(DocStatus status) {
  switch (status) {
    case DocStatus::OK: return "ok";
    case DocStatus::INVALID_DOCUMENT: return "This is not a valid layout file";
    case DocStatus::PROFILE_MISMATCH: return "This layout was made for another panel model";
    case DocStatus::NO_MEMORY: return "Not enough memory; try again";
    case DocStatus::TOO_LARGE: return "The layout is too large";
  }
  return "error";
}

inline constexpr std::string_view BUTTON_ORDER_KEY = "button_order";

namespace doc_detail {
using configuration::PanelConfigStatus;
using configuration::PanelConfigV2Field;
using configuration::PanelConfigV2Kind;
using configuration::PanelConfigV2Reader;
using configuration::PanelConfigV2Record;
using configuration::PanelConfigV2Writer;
using Allocate = configuration::ConfigurationBuffer::Allocate;
using Release = configuration::ConfigurationBuffer::Release;

// A validated v2 document together with the index buffer it needs.
class Document {
 public:
  Document(const uint8_t *data, size_t size, Allocate allocate, Release release)
      : reader_(data, size), index_(allocate, release) {}
  DocStatus open() {
    size_t bytes = 0;
    if (reader_.workspace_bytes(&bytes) != PanelConfigStatus::OK) return DocStatus::INVALID_DOCUMENT;
    void *workspace = index_.allocate(std::max<size_t>(bytes, 8));
    if (!workspace) return DocStatus::NO_MEMORY;
    if (reader_.validate(workspace, bytes) != PanelConfigStatus::OK) return DocStatus::INVALID_DOCUMENT;
    return DocStatus::OK;
  }
  const PanelConfigV2Reader &reader() const { return reader_; }
  size_t count_kind(PanelConfigV2Kind kind) const {
    size_t n = 0;
    PanelConfigV2Record r;
    for (size_t i = 0; i < reader_.record_count(); ++i)
      if (reader_.record(i, &r) && r.kind == kind) ++n;
    return n;
  }
  std::string_view profile() const {
    PanelConfigV2Record r;
    return reader_.record(PanelConfigV2Kind::DEVICE_PROFILE, 0, &r) ? r.text : std::string_view{};
  }

 private:
  PanelConfigV2Reader reader_;
  configuration::ConfigurationBuffer index_;
};

// Writes a new document; strings are re-numbered from 1 and deduplicated.
class Builder {
 public:
  Builder(uint8_t *output, size_t capacity, size_t max_records, Allocate allocate, Release release)
      : writer_(output, capacity), max_records_(max_records), table_(allocate, release),
        workspace_(allocate, release) {}

  DocStatus begin() {
    if (writer_.begin() != PanelConfigStatus::OK) return DocStatus::TOO_LARGE;
    strings_ = reinterpret_cast<Interned *>(table_.allocate(std::max<size_t>(max_records_, 1) * sizeof(Interned)));
    if (!strings_) return DocStatus::NO_MEMORY;
    string_count_ = 0;
    return DocStatus::OK;
  }
  bool failed() const { return failed_; }

  // 0 for the empty string (an absent optional reference).
  uint16_t intern(std::string_view text) {
    if (text.empty() || failed_) return 0;
    for (size_t i = 0; i < string_count_; ++i)
      if (strings_[i].length == text.size() && std::memcmp(strings_[i].data, text.data(), text.size()) == 0)
        return strings_[i].id;
    if (string_count_ >= max_records_ || string_count_ + 1 >= configuration::PANEL_CONFIG_V2_NO_ID) {
      failed_ = true;
      return 0;
    }
    const auto id = uint16_t(string_count_ + 1);
    PanelConfigV2Record r;
    r.kind = PanelConfigV2Kind::STRING;
    r.id = id;
    r.text = text;
    if (!append(r)) return 0;
    strings_[string_count_++] = {text.data(), text.size(), id};
    return id;
  }

  bool append(const PanelConfigV2Record &record) {
    if (failed_) return false;
    if (writer_.append(record) != PanelConfigStatus::OK) {
      failed_ = true;
      return false;
    }
    ++records_;
    return true;
  }

  // Copies one record of `source`, re-numbering the strings it uses. ENTITY,
  // PAGE, CARD and NAVIGATION identities are kept (they come from one source).
  bool copy(const PanelConfigV2Reader &source, PanelConfigV2Record r) {
    switch (r.kind) {
      case PanelConfigV2Kind::DEVICE_PROFILE:
      case PanelConfigV2Kind::NAVIGATION:
        return append(r);
      case PanelConfigV2Kind::STRING:
        return true;  // written on first use
      case PanelConfigV2Kind::ENTITY:
        r.first = intern(source.string(r.first));
        return !failed_ && append(r);
      case PanelConfigV2Kind::PAGE:
        r.third = intern(source.string(r.third));
        return !failed_ && append(r);
      case PanelConfigV2Kind::CARD:
        for (size_t i = 0; i < r.fields.size(); ++i) {
          if (!r.fields[i]) continue;
          if (i == size_t(PanelConfigV2Field::ENTITY) || i == size_t(PanelConfigV2Field::SENSOR)) continue;
          r.fields[i] = intern(source.string(r.fields[i]));
        }
        if (r.flags & configuration::PANEL_CONFIG_V2_RAW_SOURCE) r.raw_source = intern(source.string(r.raw_source));
        return !failed_ && append(r);
      case PanelConfigV2Kind::SETTING:
        r.id = intern(source.string(r.id));
        r.first = intern(source.string(r.first));
        return !failed_ && r.id && append(r);
    }
    return false;
  }

  DocStatus finish(size_t *size) {
    *size = 0;
    if (failed_) return DocStatus::TOO_LARGE;
    void *workspace = workspace_.allocate(std::max<size_t>(records_, 1) * 8);
    if (!workspace) return DocStatus::NO_MEMORY;
    const auto status = writer_.finish(workspace, std::max<size_t>(records_, 1) * 8, size);
    if (status == PanelConfigStatus::BUFFER_TOO_SMALL) return DocStatus::TOO_LARGE;
    return status == PanelConfigStatus::OK ? DocStatus::OK : DocStatus::INVALID_DOCUMENT;
  }

 private:
  struct Interned {
    const char *data;
    size_t length;
    uint16_t id;
  };
  PanelConfigV2Writer writer_;
  size_t max_records_;
  configuration::ConfigurationBuffer table_, workspace_;
  Interned *strings_{nullptr};
  size_t string_count_{0};
  size_t records_{0};
  bool failed_{false};
};

inline bool is_layout_setting(const PanelConfigV2Reader &reader, const PanelConfigV2Record &r) {
  return r.kind == PanelConfigV2Kind::SETTING && reader.string(r.id) == BUTTON_ORDER_KEY;
}
inline bool is_layout_record(const PanelConfigV2Reader &reader, const PanelConfigV2Record &r) {
  switch (r.kind) {
    case PanelConfigV2Kind::DEVICE_PROFILE:
    case PanelConfigV2Kind::ENTITY:
    case PanelConfigV2Kind::PAGE:
    case PanelConfigV2Kind::CARD:
    case PanelConfigV2Kind::NAVIGATION:
      return true;
    case PanelConfigV2Kind::SETTING:
      return is_layout_setting(reader, r);
    default:
      return false;
  }
}

inline std::string_view field_text(const PanelConfigV2Reader &reader, const PanelConfigV2Record &card,
                                   PanelConfigV2Field field) {
  const uint16_t id = card.fields[size_t(field)];
  if (!id) return {};
  if (field == PanelConfigV2Field::ENTITY || field == PanelConfigV2Field::SENSOR) return reader.entity(id);
  return reader.string(id);
}

// 64-bit FNV-1a.
struct Hash {
  uint64_t value{1469598103934665603ULL};
  void byte(uint8_t b) {
    value ^= b;
    value *= 1099511628211ULL;
  }
  void bytes(std::string_view text) {
    for (char c : text) byte(uint8_t(c));
    byte(0xFF);  // separator
  }
  void word(uint16_t v) {
    byte(uint8_t(v));
    byte(uint8_t(v >> 8));
  }
};

// Where a card sits, by slots from the root page: {slot} on the root page,
// {owner slot, slot} on a page owned by a root card, and so on.
struct Path {
  std::array<uint16_t, 4> slots{};
  uint8_t length{0};
};
inline bool page_path(const PanelConfigV2Reader &reader, uint16_t page_id, Path *path, int depth = 0);
inline bool card_path(const PanelConfigV2Reader &reader, const PanelConfigV2Record &card, Path *path, int depth = 0) {
  if (depth > 3) return false;
  if (!page_path(reader, card.first, path, depth + 1)) return false;
  if (path->length >= path->slots.size()) return false;
  path->slots[path->length++] = card.second;
  return true;
}
inline bool page_path(const PanelConfigV2Reader &reader, uint16_t page_id, Path *path, int depth) {
  if (page_id == 0) {
    path->length = 0;
    return true;
  }
  PanelConfigV2Record page, owner;
  if (depth > 3 || !reader.record(PanelConfigV2Kind::PAGE, page_id, &page) ||
      !reader.record(PanelConfigV2Kind::CARD, page.second, &owner))
    return false;
  return card_path(reader, owner, path, depth + 1);
}
inline void hash_path(Hash &h, const Path &path) {
  h.byte(path.length);
  for (uint8_t i = 0; i < path.length; ++i) h.word(path.slots[i]);
}

inline CellKind card_kind(std::string_view type, std::string_view entity, std::string_view sensor,
                          std::string_view options) {
  if (type.empty() && entity.empty()) return CellKind::EMPTY;
  if (type == "widget") return CellKind::WIDGET;
  if (type == "companion") {
    const bool not_app = !sensor.empty() || entity.empty() || entity.rfind("shortcut.", 0) == 0 ||
                         entity.rfind("obs.", 0) == 0 || entity.rfind("appleshortcut.", 0) == 0 ||
                         entity.rfind("stat", 0) == 0 || entity.rfind("folder.", 0) == 0;
    return not_app ? CellKind::SHORTCUT : CellKind::APP;
  }
  if (page_card_owns_subpage(type, sensor, options)) return CellKind::FOLDER;
  return CellKind::OTHER;
}
}  // namespace doc_detail

using Allocate = doc_detail::Allocate;
using Release = doc_detail::Release;

// The layout part of `document` (a v2 document) as a document of its own.
// `capacity` >= `size` is always enough.
inline DocStatus extract_layout(const uint8_t *document, size_t size, uint8_t *output, size_t capacity,
                                size_t *output_size, Allocate allocate, Release release) {
  using namespace doc_detail;
  *output_size = 0;
  Document source(document, size, allocate, release);
  if (const auto status = source.open(); status != DocStatus::OK) return status;
  const auto &reader = source.reader();
  Builder builder(output, capacity, reader.record_count() + 1, allocate, release);
  if (const auto status = builder.begin(); status != DocStatus::OK) return status;
  PanelConfigV2Record r;
  for (size_t i = 0; i < reader.record_count(); ++i) {
    if (!reader.record(i, &r) || !is_layout_record(reader, r)) continue;
    if (!builder.copy(reader, r)) return DocStatus::TOO_LARGE;
  }
  return builder.finish(output_size);
}

// Current settings + stored layout. `capacity` >= current + layout sizes is
// always enough. The layout must be for the same device profile.
inline DocStatus merge_layout(const uint8_t *current, size_t current_size, const uint8_t *layout, size_t layout_size,
                              uint8_t *output, size_t capacity, size_t *output_size, Allocate allocate,
                              Release release) {
  using namespace doc_detail;
  *output_size = 0;
  Document now(current, current_size, allocate, release), stored(layout, layout_size, allocate, release);
  if (const auto status = now.open(); status != DocStatus::OK) return status;
  if (const auto status = stored.open(); status != DocStatus::OK) return status;
  if (now.profile() != stored.profile()) return DocStatus::PROFILE_MISMATCH;
  const auto &a = now.reader();
  const auto &b = stored.reader();
  Builder builder(output, capacity, a.record_count() + b.record_count() + 1, allocate, release);
  if (const auto status = builder.begin(); status != DocStatus::OK) return status;
  PanelConfigV2Record r;
  // The layout first (device profile included), then every setting of the
  // current document except the layout's own button_order.
  for (size_t i = 0; i < b.record_count(); ++i) {
    if (!b.record(i, &r) || !is_layout_record(b, r)) continue;
    if (!builder.copy(b, r)) return DocStatus::TOO_LARGE;
  }
  for (size_t i = 0; i < a.record_count(); ++i) {
    if (!a.record(i, &r) || r.kind != PanelConfigV2Kind::SETTING || is_layout_setting(a, r)) continue;
    if (!builder.copy(a, r)) return DocStatus::TOO_LARGE;
  }
  return builder.finish(output_size);
}

// Order-independent hash of the layout part. 0 only for an invalid document.
inline uint32_t layout_fingerprint(const uint8_t *document, size_t size, Allocate allocate, Release release,
                                   DocStatus *status_out = nullptr) {
  using namespace doc_detail;
  Document doc(document, size, allocate, release);
  const auto status = doc.open();
  if (status_out) *status_out = status;
  if (status != DocStatus::OK) return 0;
  const auto &reader = doc.reader();
  uint64_t sum = 0;
  PanelConfigV2Record r;
  for (size_t i = 0; i < reader.record_count(); ++i) {
    if (!reader.record(i, &r)) continue;
    Hash h;
    Path path;
    switch (r.kind) {
      case PanelConfigV2Kind::CARD: {
        // Placeholders a converter synthesised and empty cards mean nothing.
        if (r.flags == configuration::PANEL_CONFIG_V2_ABSENT_IMPORT || !r.field_mask) continue;
        if (!card_path(reader, r, &path)) continue;
        h.byte('C');
        hash_path(h, path);
        for (size_t f = 0; f < configuration::PANEL_CONFIG_V2_FIELD_COUNT; ++f)
          h.bytes(field_text(reader, r, PanelConfigV2Field(f)));
        break;
      }
      case PanelConfigV2Kind::PAGE: {
        if (r.flags == configuration::PANEL_CONFIG_V2_ABSENT_IMPORT) continue;
        if (!page_path(reader, r.id, &path)) continue;
        h.byte('P');
        hash_path(h, path);
        h.bytes(reader.string(r.third));
        break;
      }
      case PanelConfigV2Kind::SETTING:
        if (!is_layout_setting(reader, r)) continue;
        h.byte('O');
        h.bytes(reader.string(r.first));
        break;
      default:
        continue;
    }
    sum += h.value;
  }
  const auto folded = uint32_t(sum ^ (sum >> 32));
  return folded ? folded : 1;
}

// Thumbnail data: for each home page the 3 x 3 cells' card kinds.
inline DocStatus summarize_layout(const uint8_t *document, size_t size, Summary *summary, Allocate allocate,
                                  Release release) {
  using namespace doc_detail;
  *summary = Summary{};
  Document doc(document, size, allocate, release);
  if (const auto status = doc.open(); status != DocStatus::OK) return status;
  const auto &reader = doc.reader();
  PanelConfigV2Record r, root;
  if (!reader.record(PanelConfigV2Kind::PAGE, 0, &root)) return DocStatus::INVALID_DOCUMENT;
  // Home pages: page 1 = root, then the pages owned by hidden home-page
  // owner cards on the root page, in owner-slot order.
  struct HomePage {
    uint16_t page_id;
    uint16_t owner_slot;
    uint16_t order;
  };
  std::array<HomePage, SUMMARY_PAGES> pages{};
  size_t page_count = 0;
  pages[page_count++] = {0, 0, root.third};
  for (size_t i = 0; i < reader.record_count(); ++i) {
    if (!reader.record(i, &r) || r.kind != PanelConfigV2Kind::PAGE || r.id == 0 || r.first != 0) continue;
    PanelConfigV2Record owner;
    if (!reader.record(PanelConfigV2Kind::CARD, r.second, &owner)) continue;
    if (!page_card_is_home_page_owner(field_text(reader, owner, PanelConfigV2Field::TYPE),
                                      field_text(reader, owner, PanelConfigV2Field::OPTIONS)))
      continue;
    if (page_count == pages.size()) break;
    pages[page_count++] = {r.id, owner.second, r.third};
  }
  // Owner-slot order (insertion sort: at most four pages).
  for (size_t i = 2; i < page_count; ++i)
    for (size_t j = i; j > 1 && pages[j - 1].owner_slot > pages[j].owner_slot; --j) std::swap(pages[j - 1], pages[j]);
  summary->pages = uint8_t(page_count);
  for (size_t p = 0; p < page_count; ++p) {
    OrderResult order;
    parse_order_string(std::string(reader.string(pages[p].order)), int(SUMMARY_CELLS), order);
    auto &cells = summary->cells[p];
    for (int position = 0; position < int(SUMMARY_CELLS); ++position) {
      const int slot = order.positions[position];
      if (slot <= 0) continue;
      CellKind kind = CellKind::EMPTY;
      for (size_t i = 0; i < reader.record_count(); ++i) {
        if (!reader.record(i, &r) || r.kind != PanelConfigV2Kind::CARD || r.first != pages[p].page_id ||
            r.second != slot)
          continue;
        kind = card_kind(field_text(reader, r, PanelConfigV2Field::TYPE),
                         field_text(reader, r, PanelConfigV2Field::ENTITY),
                         field_text(reader, r, PanelConfigV2Field::SENSOR),
                         field_text(reader, r, PanelConfigV2Field::OPTIONS));
        break;
      }
      if (kind == CellKind::EMPTY) continue;
      ++summary->cards;
      const int rows = std::max(1, order.row_span[slot - 1]);
      const int cols = std::max(1, order.col_span[slot - 1]);
      for (int dr = 0; dr < rows; ++dr) {
        for (int dc = 0; dc < cols; ++dc) {
          if (position % 3 + dc >= 3) continue;
          const int cell = position + dr * 3 + dc;
          if (cell < int(SUMMARY_CELLS)) cells[size_t(cell)] = static_cast<char>(kind);
        }
      }
    }
  }
  return DocStatus::OK;
}

}  // namespace espdesktop::layouts
