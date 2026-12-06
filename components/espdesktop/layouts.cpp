// Saved layouts (fork add-on, phase P9). See layouts_api.h (panel side),
// layouts.h (HTTP side), layout_store.h (the crash-safe record store) and
// layout_document.h (what a layout is: the split between layout and
// settings, merge, fingerprint, thumbnails).
//
// Storage: the 13 free sectors (52 KiB) at the end of the card_images
// partition, after the last app-icon record and before the panel identity
// block (panel_layouts_flash_region in panel_flash_layout.h). The active
// configuration slots, the identity block and the icon cache are never
// touched. The layout last applied or saved is remembered in NVS
// ("espdesktop_lay" / "last", one byte, written only on save / switch /
// delete).
//
// Every operation goes through the same configuration service as a
// PUT /api/v1/config: the HTTP task uses the main-loop transactions, the
// panel's sheet queues its request for EspDesktopApp::loop, which calls the
// service directly (outside LVGL's event handling).

#include "layouts.h"

#ifdef ESPDESKTOP_LAYOUTS

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>

#include <esp_heap_caps.h>
#include <esp_partition.h>
#include <nvs.h>

#include "esphome/core/log.h"

#include "companion_capabilities_generated.h"
#include "configuration_buffer.h"
#include "configuration_main_loop.h"
#include "configuration_service.h"
#include "debug_remote.h"
#include "layout_document.h"
#include "layout_store.h"
#include "panel_config_capabilities.h"
#include "panel_config_durable_representation.h"
#include "panel_config_http_context.h"
#include "panel_config_http_limits.h"
#include "panel_config_representation.h"
#include "panel_config_upload.h"
#include "panel_config_write_status.h"
#include "panel_flash_layout.h"
#include "sheets_api.h"

#ifdef USE_COMPANION
#include "esphome/components/companion/app_icon_store.h"
#endif

#ifdef USE_WEBSERVER
#include <esp_http_server.h>
#include "esphome/components/web_server_idf/web_server_idf.h"
#endif

namespace espdesktop::layouts {
namespace {

constexpr const char *const TAG = "layouts";
constexpr const char *NVS_NAMESPACE = "espdesktop_lay";
constexpr const char *NVS_LAST = "last";
constexpr size_t MAX_UPLOAD_BYTES = 64 * 1024;

// The icon cache's record size and count (AppIconStore::begin()).
constexpr size_t ICON_RECORD_BYTES = ((COMPANION_APP_ICON_PIXEL_BYTES + 256 + 4095) / 4096) * 4096;
constexpr size_t ICON_MAX_RECORDS = 256;
#ifdef USE_COMPANION
static_assert(ICON_RECORD_BYTES == esphome::companion::APP_ICON_RECORD_BYTES,
              "the layouts region must follow the app-icon records");
static_assert(ICON_MAX_RECORDS == esphome::companion::APP_ICON_MAX_RECORDS,
              "the layouts region must follow the app-icon records");
#endif
#ifdef ESPDESKTOP_EXPANDED_PANEL_CONFIG
constexpr bool EXPANDED = true;
#else
constexpr bool EXPANDED = false;
#endif

using configuration::ConfigurationBuffer;
using configuration::ServiceLoadResult;
using configuration::ServiceSaveResult;
using configuration::ServiceStatus;

// PSRAM, eight-byte aligned: the same allocator as the configuration
// service's (espdesktop_app.cpp), usable before its HTTP context is bound.
uint8_t *allocate_buffer(size_t size) {
  return static_cast<uint8_t *>(heap_caps_aligned_alloc(8, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}
void release_buffer(uint8_t *buffer) { heap_caps_free(buffer); }

class PartitionFlash final : public LayoutFlash {
 public:
  bool begin() {
    partition_ = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "card_images");
    if (partition_ == nullptr || partition_->encrypted) return false;
    const auto region = panel_layouts_flash_region(partition_->size, EXPANDED, ICON_RECORD_BYTES, ICON_MAX_RECORDS);
    if (region.size() < SECTOR_BYTES) return false;
    base_ = region.start;
    size_ = region.size();
    ESP_LOGI(TAG, "Layout storage: card_images 0x%06x..0x%06x (%u bytes)", unsigned(region.start),
             unsigned(region.end), unsigned(size_));
    return true;
  }
  size_t size() const override { return size_; }
  bool read(size_t offset, void *output, size_t size) override {
    return in_range(offset, size) && esp_partition_read(partition_, base_ + offset, output, size) == ESP_OK;
  }
  bool erase(size_t offset, size_t size) override {
    return in_range(offset, size) && offset % SECTOR_BYTES == 0 && size % SECTOR_BYTES == 0 &&
           esp_partition_erase_range(partition_, base_ + offset, size) == ESP_OK;
  }
  bool write(size_t offset, const void *data, size_t size) override {
    return in_range(offset, size) && esp_partition_write(partition_, base_ + offset, data, size) == ESP_OK;
  }

 private:
  bool in_range(size_t offset, size_t size) const {
    return partition_ != nullptr && offset <= size_ && size <= size_ - offset;
  }
  const esp_partition_t *partition_{nullptr};
  size_t base_{0};
  size_t size_{0};
};

struct State {
  std::recursive_mutex mutex;  // store, flash, last slot, live cache
  PartitionFlash flash;
  LayoutStore store{flash};
  bool begun{false};
  bool available{false};
  uint8_t last_slot{0};
  // The live layout's fingerprint for one configuration generation.
  bool live_known{false};
  uint32_t live_generation{0};
  uint32_t live_fingerprint{0};
  std::atomic<uint32_t> revision{1};
  // One queued panel operation.
  std::atomic<bool> pending{false};
  Op op{Op::SAVE};
  uint8_t op_slot{0};
  char op_name[LAYOUT_NAME_MAX + 1]{};
  DoneCallback done{nullptr};
  std::atomic<bool> go_home_pending{false};
  void (*go_home)(){nullptr};
  char active_name[LAYOUT_NAME_MAX + 16]{};
  char keep_name[LAYOUT_NAME_MAX + 1]{};
};

State &state() {
  static State instance;
  return instance;
}

void load_last_slot_locked(State &s) {
  nvs_handle_t handle;
  uint8_t value = 0;
  if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
    if (nvs_get_u8(handle, NVS_LAST, &value) != ESP_OK) value = 0;
    nvs_close(handle);
  }
  s.last_slot = value <= MAX_LAYOUTS ? value : 0;
}

void set_last_slot_locked(State &s, uint8_t slot) {
  if (s.last_slot == slot) return;
  s.last_slot = slot;
  nvs_handle_t handle;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return;
  if (nvs_set_u8(handle, NVS_LAST, slot) == ESP_OK) nvs_commit(handle);
  nvs_close(handle);
}

bool ensure_locked(State &s) {
  if (!s.begun) {
    s.begun = true;
    s.available = s.flash.begin() && s.store.scan() == StoreStatus::OK;
    load_last_slot_locked(s);
    if (s.last_slot && !s.store.entry(s.last_slot)) s.last_slot = 0;
    ESP_LOGI(TAG, "Layouts %s: %u stored, last %u", s.available ? "ready" : "unavailable",
             unsigned(s.available ? s.store.count() : 0), unsigned(s.last_slot));
  }
  return s.available;
}

void changed(State &s) { s.revision.fetch_add(1, std::memory_order_relaxed); }

uint8_t active_slot_locked(State &s, uint32_t live) {
  if (!live || !s.available) return 0;
  if (const auto *e = s.store.entry(s.last_slot); e && e->fingerprint == live) return s.last_slot;
  uint8_t best = 0;
  uint32_t generation = 0;
  for (uint8_t slot = 1; slot <= MAX_LAYOUTS; ++slot) {
    const auto *e = s.store.entry(slot);
    if (e && e->fingerprint == live && (!best || e->generation > generation)) {
      best = slot;
      generation = e->generation;
    }
  }
  return best;
}

// The name an unsaved live layout is kept under before a switch: "Main", or
// "Main 2".."Main 8" when that name is taken.
bool keep_name_locked(State &s, char (&name)[LAYOUT_NAME_MAX + 1]) {
  for (int n = 1; n <= int(MAX_LAYOUTS); ++n) {
    if (n == 1) std::snprintf(name, sizeof(name), "%s", KEEP_NAME);
    else std::snprintf(name, sizeof(name), "%s %d", KEEP_NAME, n);
    if (!s.store.find_name(name)) return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
// Configuration access: through the main-loop transactions (HTTP task) or the
// service itself (main loop).
// ---------------------------------------------------------------------------

struct Access {
  bool via_transactions{false};
  ServiceLoadResult load(uint8_t *output, size_t capacity, bool *busy) const {
    auto &context = configuration::panel_config_http_context();
    *busy = false;
    if (via_transactions) {
      const auto transaction = context.transactions->load(output, capacity);
      if (transaction.dispatch != configuration::ConfigurationDispatchStatus::COMPLETED) {
        *busy = true;
        return {};
      }
      return transaction.result;
    }
    return context.service->load(output, capacity);
  }
  ServiceSaveResult save(uint32_t generation, uint16_t version, const uint8_t *document, size_t size,
                         bool *busy) const {
    auto &context = configuration::panel_config_http_context();
    *busy = false;
    if (via_transactions) {
      const auto transaction = context.transactions->save_if_generation(generation, version, document, size,
                                                                        configuration::ConfigurationWriteSource{2});
      if (transaction.dispatch != configuration::ConfigurationDispatchStatus::COMPLETED) {
        *busy = true;
        return {};
      }
      return transaction.result;
    }
    return context.service->save_if_generation(generation, version, document, size,
                                               configuration::ConfigurationWriteSource{2});
  }
};

struct Result {
  const char *status{"200 OK"};
  std::string message;
  bool ok() const { return std::strncmp(status, "2", 1) == 0; }
};
Result fail(const char *status, std::string message) { return {status, std::move(message)}; }

const char *store_http_status(StoreStatus status) {
  switch (status) {
    case StoreStatus::OK: return "200 OK";
    case StoreStatus::NOT_FOUND: return "404 Not Found";
    case StoreStatus::INVALID_SLOT:
    case StoreStatus::INVALID_NAME:
    case StoreStatus::EMPTY_DOCUMENT: return "400 Bad Request";
    case StoreStatus::TOO_LARGE:
    case StoreStatus::NO_ROOM: return "413 Content Too Large";
    case StoreStatus::FULL: return "409 Conflict";
    case StoreStatus::BUFFER_TOO_SMALL: return "503 Service Unavailable";
    default: return "500 Internal Server Error";
  }
}

const char *doc_http_status(DocStatus status) {
  switch (status) {
    case DocStatus::NO_MEMORY: return "503 Service Unavailable";
    case DocStatus::TOO_LARGE: return "413 Content Too Large";
    default: return "400 Bad Request";
  }
}

bool context_ready() {
  auto &context = configuration::panel_config_http_context();
  return configuration::panel_config_http_context_ready() && context.service != nullptr &&
         context.transactions != nullptr && context.allocate != nullptr;
}

// The live configuration as a v2 document.
struct Current {
  ConfigurationBuffer raw{allocate_buffer, release_buffer};
  configuration::PanelConfigRepresentation converted{allocate_buffer, release_buffer};
  const uint8_t *data{nullptr};
  size_t size{0};
  uint32_t generation{0};
};

Result load_current(const Access &access, Current &current) {
  if (!context_ready()) return fail("503 Service Unavailable", "The panel's configuration is starting; try again");
  auto &context = configuration::panel_config_http_context();
  uint8_t *raw = current.raw.allocate(context.document_capacity);
  if (!raw) return fail("503 Service Unavailable", "Not enough memory; try again");
  bool busy = false;
  const ServiceLoadResult loaded = access.load(raw, context.document_capacity, &busy);
  if (busy) return fail("503 Service Unavailable", "The panel is busy; try again");
  if (!loaded.ok()) return fail("500 Internal Server Error", "The panel's configuration could not be read");
  current.generation = loaded.generation;
  if (loaded.document_version == 2) {
    current.data = raw;
    current.size = loaded.document_size;
    return {};
  }
  if (loaded.document_version != 1 ||
      current.converted.convert(1, 2, raw, loaded.document_size, configuration::PANEL_CONFIG_V2_HTTP_MAX_BYTES) !=
          configuration::PanelConfigRepresentationStatus::OK)
    return fail("500 Internal Server Error", "The panel's configuration could not be read");
  current.data = current.converted.data();
  current.size = current.converted.size();
  return {};
}

// The layout part of the live configuration, ready to store.
struct Prepared {
  ConfigurationBuffer buffer{allocate_buffer, release_buffer};
  uint8_t *data{nullptr};
  size_t size{0};
  uint32_t fingerprint{0};
  Summary summary{};
};

Result prepare_layout(const uint8_t *document, size_t size, Prepared &out) {
  out.data = out.buffer.allocate(size);
  if (!out.data) return fail("503 Service Unavailable", "Not enough memory; try again");
  DocStatus status = extract_layout(document, size, out.data, size, &out.size, allocate_buffer, release_buffer);
  if (status != DocStatus::OK) return fail(doc_http_status(status), doc_status_text(status));
  out.fingerprint = layout_fingerprint(out.data, out.size, allocate_buffer, release_buffer, &status);
  if (status != DocStatus::OK) return fail(doc_http_status(status), doc_status_text(status));
  status = summarize_layout(out.data, out.size, &out.summary, allocate_buffer, release_buffer);
  if (status != DocStatus::OK) return fail(doc_http_status(status), doc_status_text(status));
  return {};
}

void remember_live_locked(State &s, uint32_t generation, uint32_t fingerprint) {
  s.live_known = true;
  s.live_generation = generation;
  s.live_fingerprint = fingerprint;
}

Result store_locked(State &s, uint8_t slot, const char *name, const Prepared &layout) {
  if (const uint8_t other = s.store.find_name(name); other && other != slot)
    return fail("409 Conflict", std::string("A layout named ") + name + " already exists");
  const StoreStatus status = s.store.save(slot, name, layout.data, layout.size, layout.fingerprint, layout.summary);
  if (status != StoreStatus::OK) {
    ESP_LOGW(TAG, "Saving layout %u failed: %s", unsigned(slot), store_status_text(status));
    return fail(store_http_status(status), store_status_text(status));
  }
  changed(s);
  return {};
}

// ---------------------------------------------------------------------------
// Operations (HTTP task or main loop)
// ---------------------------------------------------------------------------

Result op_save_current(const Access &access, uint8_t slot, const char *name) {
  if (slot < 1 || slot > MAX_LAYOUTS) return fail("400 Bad Request", store_status_text(StoreStatus::INVALID_SLOT));
  if (!valid_name(name)) return fail("400 Bad Request", store_status_text(StoreStatus::INVALID_NAME));
  Current current;
  if (auto r = load_current(access, current); !r.ok()) return r;
  Prepared layout;
  if (auto r = prepare_layout(current.data, current.size, layout); !r.ok()) return r;
  State &s = state();
  std::lock_guard<std::recursive_mutex> lock(s.mutex);
  if (!ensure_locked(s)) return fail("503 Service Unavailable", "Layout storage is not available on this panel");
  if (auto r = store_locked(s, slot, name, layout); !r.ok()) return r;
  set_last_slot_locked(s, slot);
  remember_live_locked(s, current.generation, layout.fingerprint);
  ESP_LOGI(TAG, "Saved the current layout as %u \"%s\" (%u bytes)", unsigned(slot), name, unsigned(layout.size));
  return {};
}

Result op_rename(uint8_t slot, const char *name) {
  if (!valid_name(name)) return fail("400 Bad Request", store_status_text(StoreStatus::INVALID_NAME));
  State &s = state();
  std::lock_guard<std::recursive_mutex> lock(s.mutex);
  if (!ensure_locked(s)) return fail("503 Service Unavailable", "Layout storage is not available on this panel");
  const LayoutEntry *e = s.store.entry(slot);
  if (!e) return fail("404 Not Found", store_status_text(StoreStatus::NOT_FOUND));
  if (std::strcmp(e->name, name) == 0) return {};
  Prepared layout;
  layout.data = layout.buffer.allocate(e->size);
  if (!layout.data) return fail("503 Service Unavailable", "Not enough memory; try again");
  const StoreStatus read = s.store.read(slot, layout.data, e->size, &layout.size);
  if (read != StoreStatus::OK) return fail(store_http_status(read), store_status_text(read));
  layout.fingerprint = e->fingerprint;
  layout.summary = e->summary;
  return store_locked(s, slot, name, layout);
}

Result op_import(const Access &access, uint8_t slot, const char *name, const uint8_t *body, size_t size) {
  if (slot < 1 || slot > MAX_LAYOUTS) return fail("400 Bad Request", store_status_text(StoreStatus::INVALID_SLOT));
  if (!valid_name(name)) return fail("400 Bad Request", store_status_text(StoreStatus::INVALID_NAME));
  if (!body || size < configuration::PANEL_CONFIG_HEADER_SIZE || std::memcmp(body, "EPCF", 4) != 0)
    return fail("400 Bad Request", doc_status_text(DocStatus::INVALID_DOCUMENT));
  // A version 1 file (an older editor's backup) is converted first.
  configuration::PanelConfigRepresentation converted(allocate_buffer, release_buffer);
  const uint16_t version = uint16_t(body[4] | (body[5] << 8));
  if (version == 1) {
    if (converted.convert(1, 2, body, size, configuration::PANEL_CONFIG_V2_HTTP_MAX_BYTES) !=
        configuration::PanelConfigRepresentationStatus::OK)
      return fail("400 Bad Request", doc_status_text(DocStatus::INVALID_DOCUMENT));
    body = converted.data();
    size = converted.size();
  } else if (version != 2) {
    return fail("400 Bad Request", doc_status_text(DocStatus::INVALID_DOCUMENT));
  }
  Prepared layout;
  if (auto r = prepare_layout(body, size, layout); !r.ok()) return r;
  // Same panel model as this one.
  Current current;
  if (auto r = load_current(access, current); !r.ok()) return r;
  {
    doc_detail::Document mine(current.data, current.size, allocate_buffer, release_buffer),
        theirs(layout.data, layout.size, allocate_buffer, release_buffer);
    if (mine.open() != DocStatus::OK || theirs.open() != DocStatus::OK)
      return fail("400 Bad Request", doc_status_text(DocStatus::INVALID_DOCUMENT));
    if (mine.profile() != theirs.profile())
      return fail("400 Bad Request", doc_status_text(DocStatus::PROFILE_MISMATCH));
  }
  State &s = state();
  std::lock_guard<std::recursive_mutex> lock(s.mutex);
  if (!ensure_locked(s)) return fail("503 Service Unavailable", "Layout storage is not available on this panel");
  if (!s.store.entry(slot) && s.store.count() >= MAX_LAYOUTS)
    return fail("409 Conflict", store_status_text(StoreStatus::FULL));
  return store_locked(s, slot, name, layout);
}

Result op_remove(uint8_t slot) {
  State &s = state();
  std::lock_guard<std::recursive_mutex> lock(s.mutex);
  if (!ensure_locked(s)) return fail("503 Service Unavailable", "Layout storage is not available on this panel");
  const StoreStatus status = s.store.remove(slot);
  if (status != StoreStatus::OK) return fail(store_http_status(status), store_status_text(status));
  if (s.last_slot == slot) set_last_slot_locked(s, 0);
  changed(s);
  ESP_LOGI(TAG, "Deleted layout %u", unsigned(slot));
  return {};
}

// Switch to the stored layout `slot`: build "current settings + stored
// layout" and save it through the service exactly like a PUT /api/v1/config.
// An unsaved live layout is stored first (as "Main") so it is never lost.
Result op_apply(const Access &access, uint8_t slot, bool go_home_first, std::string *kept) {
  State &s = state();
  ConfigurationBuffer layout_buffer(allocate_buffer, release_buffer);
  uint8_t *layout = nullptr;
  size_t layout_size = 0;
  uint32_t layout_fingerprint_value = 0;
  {
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    if (!ensure_locked(s)) return fail("503 Service Unavailable", "Layout storage is not available on this panel");
    const LayoutEntry *e = s.store.entry(slot);
    if (!e) return fail("404 Not Found", store_status_text(StoreStatus::NOT_FOUND));
    layout = layout_buffer.allocate(e->size);
    if (!layout) return fail("503 Service Unavailable", "Not enough memory; try again");
    const StoreStatus read = s.store.read(slot, layout, e->size, &layout_size);
    if (read != StoreStatus::OK) return fail(store_http_status(read), store_status_text(read));
    layout_fingerprint_value = e->fingerprint;
  }
  Current current;
  if (auto r = load_current(access, current); !r.ok()) return r;
  DocStatus doc_status = DocStatus::OK;
  const uint32_t live = layout_fingerprint(current.data, current.size, allocate_buffer, release_buffer, &doc_status);
  if (doc_status != DocStatus::OK) return fail(doc_http_status(doc_status), doc_status_text(doc_status));
  if (live == layout_fingerprint_value) {
    // Already showing it: nothing to write.
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    set_last_slot_locked(s, slot);
    remember_live_locked(s, current.generation, live);
    changed(s);
    if (go_home_first) s.go_home_pending.store(true);
    return {};
  }
  {
    // Keep an unsaved live layout.
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    if (!active_slot_locked(s, live)) {
      char name[LAYOUT_NAME_MAX + 1];
      const uint8_t free_slot = s.store.first_free_slot();
      if (!free_slot || !keep_name_locked(s, name))
        return fail("409 Conflict",
                    "Your current layout is not saved and all 8 slots are in use; save it over another layout or "
                    "delete one first");
      Prepared mine;
      if (auto r = prepare_layout(current.data, current.size, mine); !r.ok()) return r;
      if (auto r = store_locked(s, free_slot, name, mine); !r.ok()) {
        r.message = "Your current layout could not be kept, so nothing was switched: " + r.message;
        return r;
      }
      if (kept) *kept = name;
      ESP_LOGI(TAG, "Kept the unsaved layout as %u \"%s\"", unsigned(free_slot), name);
    }
  }
  ConfigurationBuffer merged_buffer(allocate_buffer, release_buffer);
  const size_t capacity = current.size + layout_size;
  uint8_t *merged = merged_buffer.allocate(capacity);
  if (!merged) return fail("503 Service Unavailable", "Not enough memory; try again");
  size_t merged_size = 0;
  doc_status = merge_layout(current.data, current.size, layout, layout_size, merged, capacity, &merged_size,
                            allocate_buffer, release_buffer);
  if (doc_status != DocStatus::OK) return fail(doc_http_status(doc_status), doc_status_text(doc_status));
  layout_buffer.reset();

  auto &context = configuration::panel_config_http_context();
  configuration::PanelConfigDurableRepresentation durable(allocate_buffer, release_buffer);
  const auto selected = durable.select(2, context.service->write_version(), merged, merged_size,
                                       configuration::panel_config_writable_document_bytes());
  if (selected != configuration::PanelConfigRepresentationStatus::OK)
    return fail(selected == configuration::PanelConfigRepresentationStatus::TOO_LARGE ? "413 Content Too Large"
                                                                                       : "503 Service Unavailable",
                "The layout cannot be stored in the panel's configuration; the current layout stays");
  if (durable.size() > configuration::panel_config_writable_document_bytes())
    return fail("413 Content Too Large", "The layout is larger than the panel's configuration storage");
  bool busy = false;
  const ServiceSaveResult saved = access.save(current.generation, durable.version(), durable.data(), durable.size(),
                                              &busy);
  if (busy) return fail("503 Service Unavailable", "The panel is busy; try again");
  using configuration::PanelConfigWriteResponse;
  switch (configuration::panel_config_write_response(saved.status)) {
    case PanelConfigWriteResponse::NO_CONTENT:
    case PanelConfigWriteResponse::ACCEPTED_WITH_LEGACY_WARNING:
      break;
    case PanelConfigWriteResponse::GENERATION_CONFLICT:
      return fail("409 Conflict", "The panel's layout changed meanwhile; try again");
    case PanelConfigWriteResponse::CAPACITY_EXCEEDED:
      return fail("413 Content Too Large",
                  "This layout exceeds the panel's page, image or text limits; the current layout stays");
    case PanelConfigWriteResponse::BAD_REQUEST:
    case PanelConfigWriteResponse::INCOMPATIBLE_REPLACEMENT:
      return fail("400 Bad Request", "The stored layout is not valid for this panel; the current layout stays");
    case PanelConfigWriteResponse::RUNTIME_UNAVAILABLE:
      return fail("503 Service Unavailable", "Not enough resources to switch; the current layout stays");
    default:
      if (!saved.durable()) return fail("500 Internal Server Error", "The layout could not be saved");
      break;
  }
  if (context.configuration_saved) context.configuration_saved(durable.data(), durable.size());
  {
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    set_last_slot_locked(s, slot);
    remember_live_locked(s, saved.generation, layout_fingerprint_value);
    changed(s);
  }
  if (go_home_first) s.go_home_pending.store(true);
  ESP_LOGI(TAG, "Switched to layout %u (generation %u)", unsigned(slot), unsigned(saved.generation));
  if (saved.status == ServiceStatus::RUNTIME_APPLY_FAILED)
    return fail("500 Internal Server Error", "The layout was saved but could not be shown; restart the panel");
  return {};
}

// The live fingerprint for the main loop: recomputed once per generation.
uint32_t live_fingerprint_main_loop(State &s) {
  if (!context_ready()) return 0;
  auto &context = configuration::panel_config_http_context();
  const auto compatibility = context.service->compatibility_state();
  {
    std::lock_guard<std::recursive_mutex> lock(s.mutex);
    if (compatibility.known && s.live_known && s.live_generation == compatibility.generation)
      return s.live_fingerprint;
  }
  Current current;
  if (!load_current(Access{false}, current).ok()) return 0;
  const uint32_t live = layout_fingerprint(current.data, current.size, allocate_buffer, release_buffer);
  std::lock_guard<std::recursive_mutex> lock(s.mutex);
  remember_live_locked(s, current.generation, live);
  return live;
}

void describe_state(std::string &json) {
  State &s = state();
  std::lock_guard<std::recursive_mutex> lock(s.mutex);
  char buffer[200];
  std::snprintf(buffer, sizeof(buffer),
                "{\"available\":%s,\"count\":%u,\"last\":%u,\"live\":%u,\"revision\":%u,\"busy\":%s,\"free\":%u}",
                s.available ? "true" : "false", unsigned(s.available ? s.store.count() : 0), unsigned(s.last_slot),
                unsigned(s.live_fingerprint), unsigned(s.revision.load()), s.pending.load() ? "true" : "false",
                unsigned(s.available ? s.store.free_bytes() : 0));
  json += buffer;
}

}  // namespace

// ---------------------------------------------------------------------------
// layouts_api.h
// ---------------------------------------------------------------------------

bool overview(Overview *out) {
  *out = Overview{};
  State &s = state();
  const uint32_t live = live_fingerprint_main_loop(s);
  std::lock_guard<std::recursive_mutex> lock(s.mutex);
  if (!ensure_locked(s)) return false;
  out->available = true;
  for (uint8_t slot = 1; slot <= MAX_LAYOUTS; ++slot) {
    const LayoutEntry *e = s.store.entry(slot);
    if (!e) continue;
    Tile &tile = out->tiles[out->count++];
    tile.slot = slot;
    std::memcpy(tile.name, e->name, sizeof(tile.name));
    tile.bytes = e->size;
    tile.summary = e->summary;
  }
  out->active_slot = active_slot_locked(s, live);
  out->last_slot = s.last_slot;
  out->current_saved = out->active_slot != 0;
  out->modified = !out->active_slot && s.last_slot && s.store.entry(s.last_slot);
  out->free_bytes = s.store.free_bytes();
  out->capacity_bytes = s.store.capacity_bytes();
  return true;
}

const char *active_name() {
  State &s = state();
  Overview view;
  s.active_name[0] = 0;
  if (!overview(&view)) return s.active_name;
  const uint8_t slot = view.active_slot ? view.active_slot : view.modified ? view.last_slot : 0;
  for (size_t i = 0; i < view.count; ++i) {
    if (view.tiles[i].slot != slot) continue;
    std::snprintf(s.active_name, sizeof(s.active_name), view.active_slot ? "%s" : "%s (changed)",
                  view.tiles[i].name);
  }
  return s.active_name;
}

const char *keep_name_for_switch(bool *no_room) {
  State &s = state();
  if (no_room) *no_room = false;
  Overview view;
  s.keep_name[0] = 0;
  if (!overview(&view) || view.current_saved) return s.keep_name;
  std::lock_guard<std::recursive_mutex> lock(s.mutex);
  if (!s.store.first_free_slot() || !keep_name_locked(s, s.keep_name)) {
    s.keep_name[0] = 0;
    if (no_room) *no_room = true;
  }
  return s.keep_name;
}

bool request(Op op, uint8_t slot, const char *name) {
  State &s = state();
  if (s.pending.load()) return false;
  s.op = op;
  s.op_slot = slot;
  std::snprintf(s.op_name, sizeof(s.op_name), "%s", name ? name : "");
  s.pending.store(true);
  return true;
}

bool busy() { return state().pending.load(); }
void set_done_callback(DoneCallback callback) { state().done = callback; }
uint32_t revision() { return state().revision.load(std::memory_order_relaxed); }

void visit_stored_documents(const std::function<void(const uint8_t *, size_t)> &visit) {
  State &s = state();
  std::lock_guard<std::recursive_mutex> lock(s.mutex);
  if (!ensure_locked(s)) return;
  for (uint8_t slot = 1; slot <= MAX_LAYOUTS; ++slot) {
    const LayoutEntry *e = s.store.entry(slot);
    if (!e) continue;
    ConfigurationBuffer buffer(allocate_buffer, release_buffer);
    uint8_t *data = buffer.allocate(e->size);
    size_t size = 0;
    if (data && s.store.read(slot, data, e->size, &size) == StoreStatus::OK) visit(data, size);
  }
}

void bind_go_home(void (*go_home)()) {
  state().go_home = go_home;
  debug_remote::register_state_section("layouts", describe_state);
}

void loop(bool ui_ready) {
  State &s = state();
  if (!ui_ready) return;
  if (s.go_home_pending.exchange(false)) {
    // After a switch: no sheet left open, home page 1.
    sheets::close_all();
    if (s.go_home) s.go_home();
  }
  if (!s.pending.load() || !context_ready()) return;
  const Op op = s.op;
  const uint8_t slot = s.op_slot;
  char name[LAYOUT_NAME_MAX + 1];
  std::memcpy(name, s.op_name, sizeof(name));
  Result result;
  std::string kept;
  switch (op) {
    case Op::SAVE: result = op_save_current(Access{false}, slot, name); break;
    case Op::APPLY:
      // Home page 1 first, so the rebuilt grid opens there.
      if (s.go_home) s.go_home();
      result = op_apply(Access{false}, slot, false, &kept);
      if (result.ok()) s.go_home_pending.store(true);
      break;
    case Op::REMOVE: result = op_remove(slot); break;
  }
  s.pending.store(false);
  if (!result.ok()) ESP_LOGW(TAG, "Layout operation failed: %s", result.message.c_str());
  if (s.done) s.done(op, slot, result.ok(), result.message.c_str());
}

// ---------------------------------------------------------------------------
// HTTP
// ---------------------------------------------------------------------------

#ifdef USE_WEBSERVER
namespace {

constexpr char PATH[] = "/api/v1/layouts";

void send_text(httpd_req_t *raw, const char *status, const char *type, const std::string &body) {
  httpd_resp_set_status(raw, status);
  httpd_resp_set_type(raw, type);
  httpd_resp_set_hdr(raw, "Cache-Control", "no-store");
  httpd_resp_send(raw, body.data(), body.size());
}
void send_json(httpd_req_t *raw, const char *status, const std::string &body) {
  send_text(raw, status, "application/json", body);
}
void send_error(httpd_req_t *raw, const char *status, const std::string &message) {
  send_json(raw, status, "{\"error\":\"" + message + "\"}");
}
void send_result(httpd_req_t *raw, const Result &result, const std::string &ok_body) {
  if (result.ok()) send_json(raw, "200 OK", ok_body);
  else send_error(raw, result.status, result.message);
}

std::string url_decode(std::string value) {
  if (value.find_first_of("%+") == std::string::npos) return value;
  std::string out;
  for (size_t i = 0; i < value.size(); ++i) {
    const char c = value[i];
    if (c == '+') out += ' ';
    else if (c == '%' && i + 2 < value.size() + 0 && std::isxdigit(uint8_t(value[i + 1])) &&
             std::isxdigit(uint8_t(value[i + 2]))) {
      out += char(std::stoi(value.substr(i + 1, 2), nullptr, 16));
      i += 2;
    } else out += c;
  }
  return out;
}

std::string list_json(uint32_t live) {
  State &s = state();
  std::lock_guard<std::recursive_mutex> lock(s.mutex);
  std::string json = "{\"version\":1,\"storage\":\"panel\",\"slots\":" + std::to_string(MAX_LAYOUTS);
  if (!ensure_locked(s)) return json + ",\"available\":false,\"layouts\":[]}";
  const uint8_t active = active_slot_locked(s, live);
  const bool modified = !active && s.last_slot && s.store.entry(s.last_slot);
  char keep[LAYOUT_NAME_MAX + 1] = "";
  if (!active && (!s.store.first_free_slot() || !keep_name_locked(s, keep))) keep[0] = 0;
  json += ",\"available\":true,\"capacity_bytes\":" + std::to_string(s.store.capacity_bytes()) +
          ",\"free_bytes\":" + std::to_string(s.store.free_bytes()) +
          ",\"largest_free_bytes\":" + std::to_string(s.store.largest_free_payload()) +
          ",\"max_layout_bytes\":" + std::to_string(s.store.max_layout_bytes()) +
          ",\"active\":" + std::to_string(active) + ",\"last\":" + std::to_string(s.last_slot) +
          ",\"modified\":" + (modified ? "true" : "false") + ",\"current_saved\":" + (active ? "true" : "false") +
          ",\"keep_name\":\"" + (active ? "" : keep) + "\",\"layouts\":[";
  bool first = true;
  for (uint8_t slot = 1; slot <= MAX_LAYOUTS; ++slot) {
    const LayoutEntry *e = s.store.entry(slot);
    if (!e) continue;
    if (!first) json += ",";
    first = false;
    json += "{\"slot\":" + std::to_string(slot) + ",\"name\":\"" + e->name + "\",\"bytes\":" +
            std::to_string(e->size) + ",\"cards\":" + std::to_string(e->summary.cards) +
            ",\"pages\":" + std::to_string(e->summary.pages) + ",\"active\":" + (slot == active ? "true" : "false") +
            ",\"modified\":" + (modified && slot == s.last_slot ? "true" : "false") + ",\"cells\":[";
    for (uint8_t p = 0; p < e->summary.pages && p < SUMMARY_PAGES; ++p) {
      if (p) json += ",";
      json += "\"" + std::string(e->summary.cells[p].data(), SUMMARY_CELLS) + "\"";
    }
    json += "]}";
  }
  return json + "]}";
}

std::string entry_json(uint8_t slot) {
  State &s = state();
  std::lock_guard<std::recursive_mutex> lock(s.mutex);
  const LayoutEntry *e = s.store.entry(slot);
  if (!e) return "{}";
  return "{\"slot\":" + std::to_string(slot) + ",\"name\":\"" + e->name + "\",\"bytes\":" + std::to_string(e->size) +
         ",\"cards\":" + std::to_string(e->summary.cards) + ",\"pages\":" + std::to_string(e->summary.pages) + "}";
}

class LayoutsHandler final : public esphome::web_server_idf::AsyncWebHandler {
  struct Upload final : esphome::web_server_idf::RequestBodyContext {
    explicit Upload(size_t total) : body(total, allocate_buffer, release_buffer) {}
    configuration::PanelConfigUpload body;
  };

 public:
  bool canHandle(esphome::web_server_idf::AsyncWebServerRequest *request) const override {
    const auto method = request->method();
    if (method != HTTP_GET && method != HTTP_PUT && method != HTTP_POST) return false;
    char buffer[esphome::web_server_idf::AsyncWebServerRequest::URL_BUF_SIZE];
    const auto url = request->url_to(buffer);
    return std::strncmp(url.c_str(), PATH, sizeof(PATH) - 1) == 0 &&
           (url.c_str()[sizeof(PATH) - 1] == 0 || url.c_str()[sizeof(PATH) - 1] == '/');
  }
  size_t maximumBodySize() const override { return MAX_UPLOAD_BYTES; }
  bool canReceiveBody(esphome::web_server_idf::AsyncWebServerRequest *request) override {
    httpd_req_t *raw = *request;
    if (!authorized(request)) return false;
    const size_t total = request->contentLength();
    if (!total || total > MAX_UPLOAD_BYTES) {
      send_error(raw, "413 Content Too Large", "The layout file is too large");
      return false;
    }
    std::unique_ptr<Upload> upload(new (std::nothrow) Upload(total));
    if (!upload || !upload->body.ready()) {
      send_error(raw, "503 Service Unavailable", "Not enough memory; try again");
      return false;
    }
    request->set_body_context(std::move(upload));
    return true;
  }
  void handleBody(esphome::web_server_idf::AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index,
                  size_t total) override {
    auto *upload = static_cast<Upload *>(request->body_context());
    if (upload) upload->body.append(data, len, index, total);
  }

  void handleRequest(esphome::web_server_idf::AsyncWebServerRequest *request) override {
    httpd_req_t *raw = *request;
    if (!authorized(request)) return;
    if (!context_ready()) {
      send_error(raw, "503 Service Unavailable", "The panel's configuration is starting; try again");
      return;
    }
    // A browser page of another site never gets here with a valid epoch;
    // refuse cross-site requests outright as well.
    const auto site = request->get_header("Sec-Fetch-Site");
    const auto method = request->method();
    if (method != HTTP_GET && site.has_value() && !site->empty() && *site != "same-origin") {
      send_error(raw, "403 Forbidden", "same-origin request required");
      return;
    }
    char buffer[esphome::web_server_idf::AsyncWebServerRequest::URL_BUF_SIZE];
    const std::string url = request->url_to(buffer).c_str();
    std::string rest = url.substr(sizeof(PATH) - 1);
    if (rest.empty() || rest == "/") {
      if (method != HTTP_GET) {
        send_error(raw, "405 Method Not Allowed", "use GET");
        return;
      }
      list_(raw);
      return;
    }
    rest.erase(0, 1);
    const size_t slash = rest.find('/');
    const std::string slot_text = rest.substr(0, slash);
    const std::string action = slash == std::string::npos ? "" : rest.substr(slash + 1);
    const uint8_t slot = slot_text.size() == 1 && slot_text[0] >= '1' && slot_text[0] <= '8'
                             ? uint8_t(slot_text[0] - '0') : 0;
    if (!slot) {
      send_error(raw, "404 Not Found", store_status_text(StoreStatus::INVALID_SLOT));
      return;
    }
    const std::string name = url_decode(request->arg("name"));
    if (action.empty() && method == HTTP_GET) {
      download_(raw, slot);
    } else if (action.empty() && method == HTTP_PUT) {
      auto *upload = static_cast<Upload *>(request->body_context());
      Result result;
      if (request->arg("import") == "1") {
        if (!upload || !upload->body.complete()) {
          send_error(raw, "400 Bad Request", "Send the layout file as the request body");
          return;
        }
        result = op_import(Access{true}, slot, name.c_str(), upload->body.data(), upload->body.size());
      } else if (request->arg("rename") == "1") {
        result = op_rename(slot, name.c_str());
      } else {
        result = op_save_current(Access{true}, slot, name.c_str());
      }
      send_result(raw, result, entry_json(slot));
    } else if (action == "apply" && method == HTTP_POST) {
      std::string kept;
      const Result result = op_apply(Access{true}, slot, true, &kept);
      send_result(raw, result, "{\"applied\":" + std::to_string(slot) + ",\"kept\":\"" + kept + "\"}");
    } else if (action == "delete" && method == HTTP_POST) {
      send_result(raw, op_remove(slot), "{\"deleted\":" + std::to_string(slot) + "}");
    } else {
      send_error(raw, "404 Not Found", "unknown layouts request");
    }
  }

 private:
  static bool authorized(esphome::web_server_idf::AsyncWebServerRequest *request) {
#ifdef USE_WEBSERVER_AUTH
    auto &context = configuration::panel_config_http_context();
    if (!configuration::panel_config_http_context_ready()) {
      send_error(*request, "503 Service Unavailable", "The panel's configuration is starting; try again");
      return false;
    }
    if (!request->authenticate(context.username, context.password)) {
      request->requestAuthentication();
      return false;
    }
#else
    (void) request;
#endif
    return true;
  }

  static void list_(httpd_req_t *raw) {
    Current current;
    uint32_t live = 0;
    if (load_current(Access{true}, current).ok()) {
      live = layout_fingerprint(current.data, current.size, allocate_buffer, release_buffer);
      State &s = state();
      std::lock_guard<std::recursive_mutex> lock(s.mutex);
      remember_live_locked(s, current.generation, live);
    }
    send_json(raw, "200 OK", list_json(live));
  }

  static void download_(httpd_req_t *raw, uint8_t slot) {
    State &s = state();
    ConfigurationBuffer buffer(allocate_buffer, release_buffer);
    uint8_t *data = nullptr;
    size_t size = 0;
    char name[LAYOUT_NAME_MAX + 1]{};
    {
      std::lock_guard<std::recursive_mutex> lock(s.mutex);
      if (!ensure_locked(s)) {
        send_error(raw, "503 Service Unavailable", "Layout storage is not available on this panel");
        return;
      }
      const LayoutEntry *e = s.store.entry(slot);
      if (!e) {
        send_error(raw, "404 Not Found", store_status_text(StoreStatus::NOT_FOUND));
        return;
      }
      data = buffer.allocate(e->size);
      if (!data) {
        send_error(raw, "503 Service Unavailable", "Not enough memory; try again");
        return;
      }
      const StoreStatus read = s.store.read(slot, data, e->size, &size);
      if (read != StoreStatus::OK) {
        send_error(raw, store_http_status(read), store_status_text(read));
        return;
      }
      std::memcpy(name, e->name, sizeof(name));
    }
    char disposition[96];
    std::string file = name;
    for (char &c : file)
      if (!std::isalnum(uint8_t(c)) && c != '-' && c != '_') c = '-';
    std::snprintf(disposition, sizeof(disposition), "attachment; filename=\"%s.espdesktop-layout\"", file.c_str());
    httpd_resp_set_status(raw, "200 OK");
    httpd_resp_set_type(raw, "application/vnd.espdesktop.panel-config");
    httpd_resp_set_hdr(raw, "Cache-Control", "no-store");
    httpd_resp_set_hdr(raw, "Content-Disposition", disposition);
    httpd_resp_set_hdr(raw, "X-Layout-Name", name);
    httpd_resp_set_hdr(raw, "X-Panel-Config-Version", "2");
    httpd_resp_send(raw, reinterpret_cast<const char *>(data), size);
  }
};

}  // namespace

void register_endpoint(esphome::web_server_idf::AsyncWebServer &server) {
  static bool registered = false;
  if (registered) return;
  server.addHandler(new LayoutsHandler());
  configuration::panel_config_capabilities_extra() =
      ",\"layouts\":{\"version\":1,\"slots\":8,\"path\":\"/api/v1/layouts\",\"storage\":\"panel\"}";
  registered = true;
}
#else
void register_endpoint(esphome::web_server_idf::AsyncWebServer &) {}
#endif

}  // namespace espdesktop::layouts

#endif  // ESPDESKTOP_LAYOUTS
