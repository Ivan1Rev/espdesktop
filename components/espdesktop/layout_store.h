#pragma once

// Saved layouts (fork add-on, phase P9): a small crash-safe record store for
// up to eight named layouts in a flash region of its own.
//
// Pure C++ (host tested by tests/firmware/layout_store_test.cpp). The region
// is reached through LayoutFlash, so the same store can later sit on another
// medium (an SD card file) without touching the callers.
//
// Format. The region is a run of 4 KiB sectors. A record starts at a sector:
//   [0..4)    magic "EPLY", written LAST (the publication marker)
//   [4..128)  header (format version, generation, payload size and CRC32,
//             fingerprint, slot, name, thumbnail summary, header CRC32)
//   [128..)   payload: the layout document, contiguous over as many sectors
//             as it needs.
// A record is listed only when its magic, header CRC and payload CRC are all
// valid, so a half-written record is never listed.
//
// Writes (only on save / delete / rename, never at boot):
//   save:   erase the sectors of a free run, write payload, write the header
//           without magic, read both back and check them, write the magic,
//           and only then erase the first sector of the record it replaces
//           (same slot). A power cut before the magic leaves the old record;
//           a cut after it leaves two records for the slot and the higher
//           generation wins (the older one is erased by the next write).
//   delete: erase the record's first sector (its header).
// Nothing outside the region is ever touched: the active configuration lives
// in other sectors and is never read or written by this store.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace espdesktop::layouts {

inline constexpr size_t MAX_LAYOUTS = 8;
inline constexpr size_t LAYOUT_NAME_MAX = 24;
inline constexpr size_t SECTOR_BYTES = 4096;
inline constexpr size_t HEADER_BYTES = 128;
inline constexpr size_t SUMMARY_PAGES = 5;
inline constexpr size_t SUMMARY_CELLS = 9;
inline constexpr uint16_t FORMAT_VERSION = 1;

// Thumbnail kinds, one ASCII letter per cell (also what the HTTP API sends).
enum class CellKind : char {
  EMPTY = '.',
  APP = 'a',
  SHORTCUT = 's',
  WIDGET = 'w',
  FOLDER = 'f',
  OTHER = 'o',
};

struct Summary {
  uint8_t pages{0};   // home pages (1..5)
  uint16_t cards{0};  // cards placed on the home pages
  std::array<std::array<char, SUMMARY_CELLS>, SUMMARY_PAGES> cells{};
  Summary() {
    for (auto &page : cells) page.fill(static_cast<char>(CellKind::EMPTY));
  }
};

// The medium. Offsets are relative to the region; erase works on whole
// sectors; write may only clear bits (NOR flash), the store always erases
// first. Every call returns false on an I/O error.
class LayoutFlash {
 public:
  virtual ~LayoutFlash() = default;
  virtual size_t size() const = 0;
  virtual bool read(size_t offset, void *output, size_t size) = 0;
  virtual bool erase(size_t offset, size_t size) = 0;
  virtual bool write(size_t offset, const void *data, size_t size) = 0;
};

enum class StoreStatus : uint8_t {
  OK,
  NOT_FOUND,
  INVALID_SLOT,
  INVALID_NAME,
  EMPTY_DOCUMENT,
  TOO_LARGE,  // larger than the whole region can ever hold
  NO_ROOM,    // not enough free space now (delete a layout first)
  FULL,       // all eight slots are in use
  IO_ERROR,
  CORRUPT,    // stored bytes no longer match their checksum
  BUFFER_TOO_SMALL,
};

inline const char *store_status_text(StoreStatus status) {
  switch (status) {
    case StoreStatus::OK: return "ok";
    case StoreStatus::NOT_FOUND: return "There is no layout in this slot";
    case StoreStatus::INVALID_SLOT: return "Layout slots are numbered 1 to 8";
    case StoreStatus::INVALID_NAME: return "A layout name has 1 to 24 letters, digits, spaces or - _ . , ( ) ' ! & : #";
    case StoreStatus::EMPTY_DOCUMENT: return "The layout is empty";
    case StoreStatus::TOO_LARGE: return "This layout is too large to store on the panel";
    case StoreStatus::NO_ROOM: return "Not enough room on the panel for this layout; delete a saved layout first";
    case StoreStatus::FULL: return "All 8 layout slots are in use; delete a layout first";
    case StoreStatus::IO_ERROR: return "The panel's storage could not be read or written";
    case StoreStatus::CORRUPT: return "The stored layout is damaged";
    case StoreStatus::BUFFER_TOO_SMALL: return "Not enough memory";
  }
  return "error";
}

// 1..24 Latin letters, digits, spaces and - _ . , ( ) ' ! & : # (never % or +,
// so a name read from a URL query is never ambiguous), not starting or ending
// with a space.
inline bool valid_name_char(char c) {
  if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ') return true;
  return std::strchr("-_.,()'!&:#", c) != nullptr && c != 0;
}
inline bool valid_name(const char *name, size_t length) {
  if (name == nullptr || length == 0 || length > LAYOUT_NAME_MAX) return false;
  if (name[0] == ' ' || name[length - 1] == ' ') return false;
  for (size_t i = 0; i < length; ++i)
    if (!valid_name_char(name[i])) return false;
  return true;
}
inline bool valid_name(const char *name) { return name != nullptr && valid_name(name, std::strlen(name)); }

namespace store_detail {
inline uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t size) {
  for (size_t i = 0; i < size; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
  }
  return crc;
}
inline uint32_t crc32(const uint8_t *data, size_t size) { return ~crc32_update(0xFFFFFFFFU, data, size); }
inline void put16(uint8_t *p, uint16_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
inline void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i)); }
inline uint16_t get16(const uint8_t *p) { return uint16_t(p[0] | (p[1] << 8)); }
inline uint32_t get32(const uint8_t *p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
inline constexpr uint8_t MAGIC[4] = {'E', 'P', 'L', 'Y'};
// Header field offsets.
inline constexpr size_t H_VERSION = 4, H_HEADER_SIZE = 6, H_GENERATION = 8, H_PAYLOAD_SIZE = 12,
                        H_PAYLOAD_CRC = 16, H_FINGERPRINT = 20, H_SLOT = 24, H_NAME_LENGTH = 25,
                        H_NAME = 26, H_PAGES = 50, H_CARDS = 52, H_CELLS = 54,
                        H_HEADER_CRC = HEADER_BYTES - 4;
static_assert(H_NAME + LAYOUT_NAME_MAX <= H_PAGES);
static_assert(H_CELLS + SUMMARY_PAGES * SUMMARY_CELLS <= H_HEADER_CRC);
inline constexpr size_t sectors_for(size_t payload) { return (HEADER_BYTES + payload + SECTOR_BYTES - 1) / SECTOR_BYTES; }
}  // namespace store_detail

struct LayoutEntry {
  bool used{false};
  uint8_t slot{0};
  char name[LAYOUT_NAME_MAX + 1]{};
  uint32_t generation{0};
  uint32_t size{0};         // payload bytes
  uint32_t payload_crc{0};
  uint32_t fingerprint{0};  // layout_fingerprint() of the payload
  Summary summary{};
  uint16_t first_sector{0};
  uint16_t sectors{0};
};

class LayoutStore {
 public:
  explicit LayoutStore(LayoutFlash &flash) : flash_(flash) {}

  // Reads every header in the region. Call once before anything else and
  // again whenever the medium may have changed underneath.
  StoreStatus scan() {
    using namespace store_detail;
    entries_ = {};
    stale_count_ = 0;
    max_generation_ = 0;
    scanned_ = false;
    const size_t total = sector_count();
    size_t sector = 0;
    while (sector < total) {
      LayoutEntry entry;
      bool io_error = false;
      if (!read_record(sector, &entry, &io_error)) {
        if (io_error) return StoreStatus::IO_ERROR;
        ++sector;
        continue;
      }
      max_generation_ = std::max(max_generation_, entry.generation);
      LayoutEntry &current = entries_[entry.slot - 1];
      if (!current.used || current.generation < entry.generation) {
        if (current.used) remember_stale(current);
        current = entry;
      } else {
        remember_stale(entry);
      }
      // Bytes inside a valid record are payload, never another header.
      sector += entry.sectors;
    }
    scanned_ = true;
    return StoreStatus::OK;
  }

  bool scanned() const { return scanned_; }
  size_t sector_count() const { return flash_.size() / SECTOR_BYTES; }
  size_t capacity_bytes() const { return sector_count() * SECTOR_BYTES; }
  // The largest payload a single layout can ever have in this region.
  size_t max_layout_bytes() const {
    return capacity_bytes() > HEADER_BYTES ? capacity_bytes() - HEADER_BYTES : 0;
  }
  const LayoutEntry *entry(uint8_t slot) const {
    return slot >= 1 && slot <= MAX_LAYOUTS && entries_[slot - 1].used ? &entries_[slot - 1] : nullptr;
  }
  size_t count() const {
    return size_t(std::count_if(entries_.begin(), entries_.end(), [](const LayoutEntry &e) { return e.used; }));
  }
  uint8_t first_free_slot() const {
    for (size_t i = 0; i < MAX_LAYOUTS; ++i)
      if (!entries_[i].used) return uint8_t(i + 1);
    return 0;
  }
  // The slot holding a layout of this name (exact match), 0 when none.
  uint8_t find_name(const char *name) const {
    for (size_t i = 0; i < MAX_LAYOUTS; ++i)
      if (entries_[i].used && name && std::strcmp(entries_[i].name, name) == 0) return uint8_t(i + 1);
    return 0;
  }
  // Bytes not used by a listed layout (headers included).
  size_t free_bytes() const {
    size_t used = 0;
    for (const auto &e : entries_)
      if (e.used) used += e.sectors;
    return (sector_count() - std::min(sector_count(), used)) * SECTOR_BYTES;
  }
  // The largest payload that fits in one free run right now.
  size_t largest_free_payload() const {
    const size_t run = longest_free_run();
    return run * SECTOR_BYTES > HEADER_BYTES ? run * SECTOR_BYTES - HEADER_BYTES : 0;
  }

  // Stores `document` under `slot` (1..8) with `name`, replacing what the
  // slot held. The previous record stays valid until the new one is
  // complete.
  StoreStatus save(uint8_t slot, const char *name, const uint8_t *document, size_t size, uint32_t fingerprint,
                   const Summary &summary) {
    using namespace store_detail;
    if (!scanned_) return StoreStatus::IO_ERROR;
    if (slot < 1 || slot > MAX_LAYOUTS) return StoreStatus::INVALID_SLOT;
    if (!valid_name(name)) return StoreStatus::INVALID_NAME;
    if (document == nullptr || size == 0) return StoreStatus::EMPTY_DOCUMENT;
    if (size > max_layout_bytes() || size > UINT32_MAX) return StoreStatus::TOO_LARGE;
    const LayoutEntry *previous = entry(slot);
    if (!previous && count() >= MAX_LAYOUTS) return StoreStatus::FULL;
    const size_t needed = sectors_for(size);
    const size_t first = find_free_run(needed);
    if (first == SIZE_MAX) return StoreStatus::NO_ROOM;

    // Stale duplicates of other slots from an earlier power cut: their
    // sectors are free (not listed), find_free_run already ignores them.
    LayoutEntry next;
    next.used = true;
    next.slot = slot;
    std::strncpy(next.name, name, LAYOUT_NAME_MAX);
    next.generation = max_generation_ + 1;
    next.size = uint32_t(size);
    next.payload_crc = crc32(document, size);
    next.fingerprint = fingerprint;
    next.summary = summary;
    next.first_sector = uint16_t(first);
    next.sectors = uint16_t(needed);

    const size_t base = first * SECTOR_BYTES;
    if (!flash_.erase(base, needed * SECTOR_BYTES)) return StoreStatus::IO_ERROR;
    if (!flash_.write(base + HEADER_BYTES, document, size)) return StoreStatus::IO_ERROR;
    uint8_t header[HEADER_BYTES];
    encode_header(next, header);
    if (!flash_.write(base + H_VERSION, header + H_VERSION, HEADER_BYTES - H_VERSION)) return StoreStatus::IO_ERROR;
    // Read everything back before publishing it.
    LayoutEntry check;
    bool io_error = false;
    if (!read_record(first, &check, &io_error, /*require_magic=*/false))
      return io_error ? StoreStatus::IO_ERROR : StoreStatus::CORRUPT;
    if (!flash_.write(base, MAGIC, sizeof(MAGIC))) return StoreStatus::IO_ERROR;
    if (!read_record(first, &check, &io_error)) return io_error ? StoreStatus::IO_ERROR : StoreStatus::CORRUPT;

    max_generation_ = next.generation;
    const LayoutEntry old = previous ? *previous : LayoutEntry{};
    entries_[slot - 1] = next;
    // From here the new record is the one listed even if the next erase is
    // cut short. Retire the replaced record and any stale leftovers.
    if (old.used) erase_header(old.first_sector);
    erase_stale();
    return StoreStatus::OK;
  }

  // Reads and checks the stored payload.
  StoreStatus read(uint8_t slot, uint8_t *output, size_t capacity, size_t *size) {
    using namespace store_detail;
    if (size) *size = 0;
    if (slot < 1 || slot > MAX_LAYOUTS) return StoreStatus::INVALID_SLOT;
    const LayoutEntry *e = entry(slot);
    if (!e) return StoreStatus::NOT_FOUND;
    if (!output || capacity < e->size) return StoreStatus::BUFFER_TOO_SMALL;
    if (!flash_.read(size_t(e->first_sector) * SECTOR_BYTES + HEADER_BYTES, output, e->size))
      return StoreStatus::IO_ERROR;
    if (crc32(output, e->size) != e->payload_crc) return StoreStatus::CORRUPT;
    if (size) *size = e->size;
    return StoreStatus::OK;
  }

  StoreStatus remove(uint8_t slot) {
    if (slot < 1 || slot > MAX_LAYOUTS) return StoreStatus::INVALID_SLOT;
    const LayoutEntry *e = entry(slot);
    if (!e) return StoreStatus::NOT_FOUND;
    const uint16_t first = e->first_sector;
    if (!erase_header(first)) return StoreStatus::IO_ERROR;
    entries_[slot - 1] = LayoutEntry{};
    erase_stale();
    return StoreStatus::OK;
  }

  size_t stale_count() const { return stale_count_; }

 private:
  bool read_record(size_t sector, LayoutEntry *out, bool *io_error, bool require_magic = true) {
    using namespace store_detail;
    *io_error = false;
    uint8_t header[HEADER_BYTES];
    const size_t base = sector * SECTOR_BYTES;
    if (!flash_.read(base, header, sizeof(header))) { *io_error = true; return false; }
    if (require_magic && std::memcmp(header, MAGIC, sizeof(MAGIC)) != 0) return false;
    if (get16(header + H_VERSION) != FORMAT_VERSION || get16(header + H_HEADER_SIZE) != HEADER_BYTES) return false;
    if (crc32(header + H_VERSION, H_HEADER_CRC - H_VERSION) != get32(header + H_HEADER_CRC)) return false;
    LayoutEntry e;
    e.used = true;
    e.slot = header[H_SLOT];
    e.generation = get32(header + H_GENERATION);
    e.size = get32(header + H_PAYLOAD_SIZE);
    e.payload_crc = get32(header + H_PAYLOAD_CRC);
    e.fingerprint = get32(header + H_FINGERPRINT);
    const size_t name_length = header[H_NAME_LENGTH];
    if (e.slot < 1 || e.slot > MAX_LAYOUTS || e.size == 0 || !valid_name(reinterpret_cast<const char *>(header + H_NAME), name_length))
      return false;
    std::memcpy(e.name, header + H_NAME, name_length);
    e.name[name_length] = 0;
    const size_t sectors = sectors_for(e.size);
    if (sector + sectors > sector_count()) return false;
    e.first_sector = uint16_t(sector);
    e.sectors = uint16_t(sectors);
    e.summary.pages = std::min<uint8_t>(header[H_PAGES], SUMMARY_PAGES);
    e.summary.cards = get16(header + H_CARDS);
    for (size_t p = 0; p < SUMMARY_PAGES; ++p)
      std::memcpy(e.summary.cells[p].data(), header + H_CELLS + p * SUMMARY_CELLS, SUMMARY_CELLS);
    // The payload checksum, in small pieces.
    uint32_t crc = 0xFFFFFFFFU;
    uint8_t chunk[256];
    for (size_t done = 0; done < e.size;) {
      const size_t n = std::min(sizeof(chunk), size_t(e.size) - done);
      if (!flash_.read(base + HEADER_BYTES + done, chunk, n)) { *io_error = true; return false; }
      crc = crc32_update(crc, chunk, n);
      done += n;
    }
    if (~crc != e.payload_crc) return false;
    *out = e;
    return true;
  }

  static void encode_header(const LayoutEntry &e, uint8_t (&header)[HEADER_BYTES]) {
    using namespace store_detail;
    std::memset(header, 0, sizeof(header));
    std::memcpy(header, MAGIC, sizeof(MAGIC));
    put16(header + H_VERSION, FORMAT_VERSION);
    put16(header + H_HEADER_SIZE, HEADER_BYTES);
    put32(header + H_GENERATION, e.generation);
    put32(header + H_PAYLOAD_SIZE, e.size);
    put32(header + H_PAYLOAD_CRC, e.payload_crc);
    put32(header + H_FINGERPRINT, e.fingerprint);
    header[H_SLOT] = e.slot;
    const size_t name_length = std::strlen(e.name);
    header[H_NAME_LENGTH] = uint8_t(name_length);
    std::memcpy(header + H_NAME, e.name, name_length);
    header[H_PAGES] = e.summary.pages;
    put16(header + H_CARDS, e.summary.cards);
    for (size_t p = 0; p < SUMMARY_PAGES; ++p)
      std::memcpy(header + H_CELLS + p * SUMMARY_CELLS, e.summary.cells[p].data(), SUMMARY_CELLS);
    put32(header + H_HEADER_CRC, crc32(header + H_VERSION, H_HEADER_CRC - H_VERSION));
  }

  bool erase_header(uint16_t sector) { return flash_.erase(size_t(sector) * SECTOR_BYTES, SECTOR_BYTES); }

  bool sector_used(size_t sector) const {
    for (const auto &e : entries_)
      if (e.used && sector >= e.first_sector && sector < size_t(e.first_sector) + e.sectors) return true;
    return false;
  }
  size_t find_free_run(size_t needed) const {
    size_t run = 0;
    for (size_t s = 0; s < sector_count(); ++s) {
      run = sector_used(s) ? 0 : run + 1;
      if (run == needed) return s + 1 - needed;
    }
    return SIZE_MAX;
  }
  size_t longest_free_run() const {
    size_t run = 0, best = 0;
    for (size_t s = 0; s < sector_count(); ++s) {
      run = sector_used(s) ? 0 : run + 1;
      best = std::max(best, run);
    }
    return best;
  }
  void remember_stale(const LayoutEntry &e) {
    if (stale_count_ < stale_.size()) stale_[stale_count_] = e.first_sector;
    ++stale_count_;
  }
  // Older duplicates left by a power cut between publishing a replacement
  // and retiring the record it replaced. Never a listed record.
  void erase_stale() {
    const size_t n = std::min(stale_count_, stale_.size());
    for (size_t i = 0; i < n; ++i)
      if (!sector_used(stale_[i])) erase_header(stale_[i]);
    stale_count_ = 0;
  }

  LayoutFlash &flash_;
  std::array<LayoutEntry, MAX_LAYOUTS> entries_{};
  std::array<uint16_t, MAX_LAYOUTS> stale_{};
  size_t stale_count_{0};
  uint32_t max_generation_{0};
  bool scanned_{false};
};

}  // namespace espdesktop::layouts
