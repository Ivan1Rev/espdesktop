#pragma once
#include <cstddef>
namespace espdesktop {
// The deployed 2 MiB card_images partition stores configuration at the front.
// Reserve the final four sectors for an independent NVS store for panel identity.
constexpr size_t PANEL_IDENTITY_STORAGE_BYTES = 16 * 1024;
constexpr size_t PANEL_DATA_PARTITION_BYTES = 2 * 1024 * 1024;
constexpr size_t PANEL_FLASH_SECTOR_BYTES = 4096;
constexpr size_t PANEL_CONFIG_FLASH_HEADER_BYTES = 16;
constexpr size_t PANEL_CONFIG_LEGACY_FLASH_SLOT_BYTES = 40 * 1024;
constexpr size_t PANEL_CONFIG_EXPANDED_FLASH_SLOT_BYTES = 128 * 1024;
constexpr size_t PANEL_CONFIG_NVS_SLOT_BYTES = 16 * 1024;

constexpr size_t panel_config_flash_slot_stride(size_t capacity) {
  return ((PANEL_CONFIG_FLASH_HEADER_BYTES + capacity + PANEL_FLASH_SECTOR_BYTES - 1) /
          PANEL_FLASH_SECTOR_BYTES) * PANEL_FLASH_SECTOR_BYTES;
}

constexpr size_t PANEL_CONFIG_LEGACY_FLASH_END =
    2 * panel_config_flash_slot_stride(PANEL_CONFIG_LEGACY_FLASH_SLOT_BYTES);
constexpr size_t PANEL_CONFIG_EXPANDED_FLASH_START =
    PANEL_DATA_PARTITION_BYTES - PANEL_IDENTITY_STORAGE_BYTES -
    2 * panel_config_flash_slot_stride(PANEL_CONFIG_EXPANDED_FLASH_SLOT_BYTES);
static_assert(PANEL_CONFIG_LEGACY_FLASH_END < PANEL_CONFIG_EXPANDED_FLASH_START);

constexpr size_t panel_config_partition_bytes(size_t size) {
  return size == PANEL_DATA_PARTITION_BYTES ? size - PANEL_IDENTITY_STORAGE_BYTES : 0;
}

// Saved layouts (fork add-on, phase P9): the whole sectors that nothing else
// in card_images uses. The app-icon cache (AppIconStore::begin() in
// components/companion/app_icon_store.cpp) keeps records of
// `icon_record_bytes` from PANEL_CONFIG_LEGACY_FLASH_END, at most
// `icon_max_records` of them, up to `data_end` (the panel identity block, or
// the expanded configuration slots). The rest up to `data_end` is free: on the
// 2 MiB partition with 40 KiB configuration slots that is 13 sectors (52 KiB)
// right before the identity block. The same arithmetic as the icon cache, so
// the region can never overlap an icon record, a configuration slot or the
// identity block (host tested in layout_store_test).
struct PanelFlashRegion {
  size_t start{0};
  size_t end{0};
  constexpr size_t size() const { return end > start ? end - start : 0; }
};
constexpr PanelFlashRegion panel_layouts_flash_region(size_t partition_size, bool expanded,
                                                      size_t icon_record_bytes, size_t icon_max_records) {
  if (partition_size <= PANEL_IDENTITY_STORAGE_BYTES || icon_record_bytes == 0) return {};
  size_t data_end = partition_size - PANEL_IDENTITY_STORAGE_BYTES;
  if (expanded && partition_size == PANEL_DATA_PARTITION_BYTES) data_end = PANEL_CONFIG_EXPANDED_FLASH_START;
  if (data_end <= PANEL_CONFIG_LEGACY_FLASH_END) return {};
  size_t slots = (data_end - PANEL_CONFIG_LEGACY_FLASH_END) / icon_record_bytes;
  if (slots > icon_max_records) slots = icon_max_records;
  size_t start = PANEL_CONFIG_LEGACY_FLASH_END + slots * icon_record_bytes;
  start = (start + PANEL_FLASH_SECTOR_BYTES - 1) / PANEL_FLASH_SECTOR_BYTES * PANEL_FLASH_SECTOR_BYTES;
  data_end = data_end / PANEL_FLASH_SECTOR_BYTES * PANEL_FLASH_SECTOR_BYTES;
  return start < data_end ? PanelFlashRegion{start, data_end} : PanelFlashRegion{};
}
}  // namespace espdesktop
