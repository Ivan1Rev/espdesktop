// Host tests for the saved-layout record store
// (components/espdesktop/layout_store.h): save / read / replace / delete,
// the slot and size limits, names, and power cuts at every flash operation
// of a save, a replace and a delete (a half-written layout is never listed,
// the other layouts and the bytes outside the region are never touched).

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "companion_capabilities_generated.h"
#include "layout_store.h"
#include "panel_flash_layout.h"

using namespace espdesktop::layouts;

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

// NOR flash: erase sets 0xFF, write clears bits. After `budget` operations
// the power goes: the operation in progress is applied only partly (half of
// an erase or a write) and every later operation fails.
class FakeFlash final : public LayoutFlash {
 public:
  explicit FakeFlash(size_t sectors, size_t guard = 4096) : bytes_(guard + sectors * SECTOR_BYTES + guard, 0xA5),
                                                            guard_(guard), size_(sectors * SECTOR_BYTES) {
    std::memset(bytes_.data() + guard_, 0x5A, size_);  // never-erased garbage
  }
  size_t size() const override { return size_; }
  bool read(size_t offset, void *out, size_t n) override {
    if (dead_ || offset + n > size_) return false;
    std::memcpy(out, bytes_.data() + guard_ + offset, n);
    return true;
  }
  bool erase(size_t offset, size_t n) override {
    if (dead_ || offset % SECTOR_BYTES || n % SECTOR_BYTES || offset + n > size_) return false;
    ++ops_;
    if (cut_now()) {
      std::memset(bytes_.data() + guard_ + offset, 0xFF, n / 2 + 17);
      return false;
    }
    std::memset(bytes_.data() + guard_ + offset, 0xFF, n);
    return true;
  }
  bool write(size_t offset, const void *data, size_t n) override {
    if (dead_ || offset + n > size_) return false;
    ++ops_;
    const auto *src = static_cast<const uint8_t *>(data);
    const size_t count = cut_now() ? n / 2 : n;
    for (size_t i = 0; i < count; ++i) bytes_[guard_ + offset + i] &= src[i];
    return count == n;
  }
  void set_budget(long budget) { budget_ = budget; dead_ = false; }
  void power_on() { dead_ = false; budget_ = -1; }
  size_t ops() const { return ops_; }
  bool guards_intact() const {
    for (size_t i = 0; i < guard_; ++i)
      if (bytes_[i] != 0xA5 || bytes_[bytes_.size() - 1 - i] != 0xA5) return false;
    return true;
  }

 private:
  bool cut_now() {
    if (budget_ < 0) return false;
    if (budget_ == 0) { dead_ = true; return true; }
    --budget_;
    return false;
  }
  std::vector<uint8_t> bytes_;
  size_t guard_, size_;
  size_t ops_{0};
  long budget_{-1};
  bool dead_{false};
};

std::vector<uint8_t> doc(size_t size, uint8_t seed) {
  std::vector<uint8_t> d(size);
  for (size_t i = 0; i < size; ++i) d[i] = uint8_t(seed + i * 7 + (i >> 8));
  return d;
}

Summary summary(char kind) {
  Summary s;
  s.pages = 1;
  s.cards = 3;
  s.cells[0][0] = kind;
  return s;
}

bool has(LayoutStore &store, uint8_t slot, const std::vector<uint8_t> &expected, const char *name) {
  const LayoutEntry *e = store.entry(slot);
  if (!e || std::strcmp(e->name, name) != 0 || e->size != expected.size()) return false;
  std::vector<uint8_t> out(expected.size());
  size_t size = 0;
  return store.read(slot, out.data(), out.size(), &size) == StoreStatus::OK && out == expected;
}

void test_basics() {
  FakeFlash flash(13);
  LayoutStore store(flash);
  CHECK(store.scan() == StoreStatus::OK);
  CHECK(store.count() == 0);
  CHECK(store.first_free_slot() == 1);
  CHECK(store.capacity_bytes() == 13 * 4096);
  const auto work = doc(3400, 1), minimal = doc(900, 2);
  CHECK(store.save(1, "Work", work.data(), work.size(), 0x1234, summary('a')) == StoreStatus::OK);
  CHECK(store.save(2, "Minimal", minimal.data(), minimal.size(), 0x5678, summary('w')) == StoreStatus::OK);
  CHECK(has(store, 1, work, "Work"));
  CHECK(has(store, 2, minimal, "Minimal"));
  CHECK(store.entry(1)->fingerprint == 0x1234);
  CHECK(store.entry(2)->summary.cells[0][0] == 'w');
  CHECK(store.find_name("Minimal") == 2);
  CHECK(store.find_name("minimal") == 0);
  // A fresh scan sees the same.
  LayoutStore again(flash);
  CHECK(again.scan() == StoreStatus::OK);
  CHECK(again.count() == 2);
  CHECK(has(again, 1, work, "Work"));
  CHECK(has(again, 2, minimal, "Minimal"));
  CHECK(again.entry(1)->summary.cards == 3);
  // Replace slot 1 with other content and a new name.
  const auto work2 = doc(5000, 9);
  CHECK(again.save(1, "Work 2", work2.data(), work2.size(), 0x9999, summary('f')) == StoreStatus::OK);
  CHECK(has(again, 1, work2, "Work 2"));
  LayoutStore third(flash);
  CHECK(third.scan() == StoreStatus::OK);
  CHECK(third.count() == 2);
  CHECK(has(third, 1, work2, "Work 2"));
  CHECK(third.stale_count() == 0);
  // Delete.
  CHECK(third.remove(2) == StoreStatus::OK);
  CHECK(third.count() == 1);
  CHECK(third.remove(2) == StoreStatus::NOT_FOUND);
  LayoutStore fourth(flash);
  CHECK(fourth.scan() == StoreStatus::OK);
  CHECK(fourth.count() == 1);
  CHECK(fourth.entry(2) == nullptr);
  CHECK(flash.guards_intact());
}

void test_limits() {
  FakeFlash flash(13);
  LayoutStore store(flash);
  store.scan();
  const auto small = doc(1000, 3);
  CHECK(store.save(0, "Zero", small.data(), small.size(), 1, summary('a')) == StoreStatus::INVALID_SLOT);
  CHECK(store.save(9, "Nine", small.data(), small.size(), 1, summary('a')) == StoreStatus::INVALID_SLOT);
  CHECK(store.save(1, "", small.data(), small.size(), 1, summary('a')) == StoreStatus::INVALID_NAME);
  CHECK(store.save(1, " Lead", small.data(), small.size(), 1, summary('a')) == StoreStatus::INVALID_NAME);
  CHECK(store.save(1, "Twenty-five characters!!x", small.data(), small.size(), 1, summary('a')) ==
        StoreStatus::INVALID_NAME);
  CHECK(store.save(1, "Caf\xc3\xa9", small.data(), small.size(), 1, summary('a')) == StoreStatus::INVALID_NAME);
  CHECK(store.save(1, "Twenty-four characters!!", small.data(), small.size(), 1, summary('a')) == StoreStatus::OK);
  CHECK(store.save(2, "Empty", small.data(), 0, 1, summary('a')) == StoreStatus::EMPTY_DOCUMENT);
  const auto huge = doc(13 * 4096, 4);
  CHECK(store.save(2, "Huge", huge.data(), huge.size(), 1, summary('a')) == StoreStatus::TOO_LARGE);
  for (uint8_t slot = 2; slot <= 8; ++slot) {
    const std::string name = "Copy " + std::to_string(slot);
    CHECK(store.save(slot, name.c_str(), small.data(), small.size(), slot, summary('a')) == StoreStatus::OK);
  }
  CHECK(store.count() == 8);
  CHECK(store.first_free_slot() == 0);
  // There is no ninth slot (the API refuses before it reaches the store).
  CHECK(store.save(9, "Ninth", small.data(), small.size(), 1, summary('a')) == StoreStatus::INVALID_SLOT);
  // Replacing one still works while all eight are used.
  CHECK(store.save(4, "Copy 4b", small.data(), small.size(), 4, summary('s')) == StoreStatus::OK);
  CHECK(store.count() == 8);
  // Eight one-sector layouts leave five sectors: a 6-sector layout has no room.
  const auto big = doc(5 * 4096, 5);
  CHECK(store.save(5, "Big", big.data(), big.size(), 5, summary('a')) == StoreStatus::NO_ROOM);
  CHECK(has(store, 5, small, "Copy 5"));
  CHECK(store.free_bytes() == 5 * 4096);
  CHECK(store.largest_free_payload() <= 5 * 4096 - HEADER_BYTES);  // may be fragmented
  CHECK(flash.guards_intact());
}

void test_full_slot_count_with_new_slot() {
  FakeFlash flash(40);
  LayoutStore store(flash);
  store.scan();
  const auto small = doc(500, 6);
  for (uint8_t slot = 1; slot <= 8; ++slot)
    CHECK(store.save(slot, "Layout", small.data(), small.size(), 1, summary('a')) == StoreStatus::OK);
  CHECK(store.count() == 8);
}

// The listing after a power cut: the slot shows the old content or the new
// content, never anything else; the other layout is untouched.
void test_power_cut_during_save_and_replace() {
  const auto keep = doc(2000, 11), old = doc(4500, 12), next = doc(7000, 13);
  // Count the operations of a clean replace first.
  size_t clean_ops = 0;
  {
    FakeFlash flash(13);
    LayoutStore store(flash);
    store.scan();
    store.save(1, "Keep", keep.data(), keep.size(), 1, summary('a'));
    store.save(2, "Old", old.data(), old.size(), 2, summary('a'));
    const size_t before = flash.ops();
    CHECK(store.save(2, "New", next.data(), next.size(), 3, summary('w')) == StoreStatus::OK);
    clean_ops = flash.ops() - before;
  }
  CHECK(clean_ops >= 4);
  size_t saw_old = 0, saw_new = 0;
  for (long cut = 0; cut <= long(clean_ops); ++cut) {
    FakeFlash flash(13);
    {
      LayoutStore store(flash);
      store.scan();
      store.save(1, "Keep", keep.data(), keep.size(), 1, summary('a'));
      store.save(2, "Old", old.data(), old.size(), 2, summary('a'));
      flash.set_budget(cut);
      store.save(2, "New", next.data(), next.size(), 3, summary('w'));
    }
    flash.power_on();
    LayoutStore after(flash);
    CHECK(after.scan() == StoreStatus::OK);
    CHECK(has(after, 1, keep, "Keep"));
    const bool is_old = has(after, 2, old, "Old");
    const bool is_new = has(after, 2, next, "New");
    CHECK(is_old != is_new);
    saw_old += is_old;
    saw_new += is_new;
    CHECK(after.count() == 2);
    // The store keeps working after the cut, and leftovers are cleaned up.
    const auto more = doc(1500, 14);
    CHECK(after.save(3, "More", more.data(), more.size(), 4, summary('s')) == StoreStatus::OK);
    LayoutStore again(flash);
    CHECK(again.scan() == StoreStatus::OK);
    CHECK(again.count() == 3);
    CHECK(again.stale_count() == 0);
    CHECK(has(again, 1, keep, "Keep"));
    CHECK(has(again, 3, more, "More"));
    CHECK(flash.guards_intact());
  }
  CHECK(saw_old > 0);
  CHECK(saw_new > 0);
}

void test_power_cut_during_first_save() {
  const auto first = doc(3000, 21);
  for (long cut = 0; cut <= 6; ++cut) {
    FakeFlash flash(13);
    {
      LayoutStore store(flash);
      store.scan();
      flash.set_budget(cut);
      store.save(1, "Work", first.data(), first.size(), 1, summary('a'));
    }
    flash.power_on();
    LayoutStore after(flash);
    CHECK(after.scan() == StoreStatus::OK);
    // Either nothing or the complete layout.
    CHECK(after.count() == 0 || has(after, 1, first, "Work"));
    CHECK(flash.guards_intact());
  }
}

void test_power_cut_during_delete() {
  const auto a = doc(3000, 31), b = doc(3000, 32);
  for (long cut = 0; cut <= 2; ++cut) {
    FakeFlash flash(13);
    {
      LayoutStore store(flash);
      store.scan();
      store.save(1, "A", a.data(), a.size(), 1, summary('a'));
      store.save(2, "B", b.data(), b.size(), 2, summary('a'));
      flash.set_budget(cut);
      store.remove(2);
    }
    flash.power_on();
    LayoutStore after(flash);
    CHECK(after.scan() == StoreStatus::OK);
    CHECK(has(after, 1, a, "A"));
    CHECK(after.entry(2) == nullptr || has(after, 2, b, "B"));
  }
}

// Bit rot inside a payload: the layout is no longer listed; others stay.
void test_corruption() {
  FakeFlash flash(13);
  LayoutStore store(flash);
  store.scan();
  const auto a = doc(3000, 41), b = doc(3000, 42);
  store.save(1, "A", a.data(), a.size(), 1, summary('a'));
  store.save(2, "B", b.data(), b.size(), 2, summary('a'));
  const size_t offset = size_t(store.entry(2)->first_sector) * SECTOR_BYTES + HEADER_BYTES + 100;
  const uint8_t zero = 0;
  flash.write(offset, &zero, 1);
  LayoutStore after(flash);
  CHECK(after.scan() == StoreStatus::OK);
  CHECK(has(after, 1, a, "A"));
  CHECK(after.entry(2) == nullptr);
}

void test_names() {
  CHECK(valid_name("Work"));
  CHECK(valid_name("Layout 3"));
  CHECK(valid_name("A-b_c.d (e)"));
  CHECK(!valid_name(""));
  CHECK(!valid_name("Trailing "));
  CHECK(!valid_name("Tab\there"));
  CHECK(!valid_name("Quote\""));
  CHECK(!valid_name("Back\\slash"));
  CHECK(!valid_name("50%"));
  CHECK(!valid_name("A+B"));
  CHECK(valid_name("Work: 2 (old)"));
}

// The region is exactly the sectors the app-icon cache leaves free (same
// arithmetic as AppIconStore::begin()), never a configuration slot or the
// identity block.
void test_region() {
  using namespace espdesktop;
  constexpr size_t record = ((COMPANION_APP_ICON_PIXEL_BYTES + 256 + 4095) / 4096) * 4096;
  CHECK(record == 176128);
  const auto region = panel_layouts_flash_region(PANEL_DATA_PARTITION_BYTES, false, record, 256);
  const size_t icons = std::min<size_t>(256, (PANEL_DATA_PARTITION_BYTES - PANEL_IDENTITY_STORAGE_BYTES -
                                              PANEL_CONFIG_LEGACY_FLASH_END) / record);
  CHECK(icons == 11);
  CHECK(region.start == PANEL_CONFIG_LEGACY_FLASH_END + icons * record);
  CHECK(region.start == 2027520);
  CHECK(region.end == PANEL_DATA_PARTITION_BYTES - PANEL_IDENTITY_STORAGE_BYTES);
  CHECK(region.size() == 13 * 4096);
  CHECK(region.start % 4096 == 0);
  CHECK(region.start >= PANEL_CONFIG_LEGACY_FLASH_END);
  const auto expanded = panel_layouts_flash_region(PANEL_DATA_PARTITION_BYTES, true, record, 256);
  CHECK(expanded.end == PANEL_CONFIG_EXPANDED_FLASH_START);
  CHECK(expanded.start == PANEL_CONFIG_LEGACY_FLASH_END + 9 * record);
  CHECK(expanded.size() == 33 * 4096);
  // Other partition sizes still end before the identity block.
  const auto other = panel_layouts_flash_region(1024 * 1024, false, record, 256);
  CHECK(other.end == 1024 * 1024 - PANEL_IDENTITY_STORAGE_BYTES);
  CHECK(other.start >= PANEL_CONFIG_LEGACY_FLASH_END);
  CHECK(panel_layouts_flash_region(8192, false, record, 256).size() == 0);
}

}  // namespace

int main() {
  test_region();
  test_basics();
  test_limits();
  test_full_slot_count_with_new_slot();
  test_power_cut_during_save_and_replace();
  test_power_cut_during_first_save();
  test_power_cut_during_delete();
  test_corruption();
  test_names();
  std::cout << checks << " checks, " << failures << " failures\n";
  return failures ? 1 : 0;
}
