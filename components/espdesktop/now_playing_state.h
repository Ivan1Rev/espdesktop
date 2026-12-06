#pragma once

// Now-playing state shared by the Companion transport (writer) and the
// Spotify pop-up (reader). Both sides run on the ESPHome main loop: the
// Companion parses frames on its HTTP task and hands snapshots and artwork to
// the main loop with defer(). The store keeps its own dirty flag so a
// now-playing update never triggers the full Companion card refresh.
//
// Pure C++ (no ESPHome or LVGL types) so the host tests can exercise it.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace espdesktop::now_playing {

// auth.accepted.features entry and artwork edge advertised to the Companion.
// The cover is the background of the whole 480 x 480 sheet (220 before the
// sheet was rebuilt); 480 is also the largest size the protocol allows.
inline constexpr const char *POPUP_FEATURE = "now_playing_popup";
inline constexpr uint16_t ARTWORK_SIDE = 480;
// Contract limits (product/v2/companion_capabilities.json, now_playing.upNext).
inline constexpr size_t MAX_UP_NEXT_ITEMS = 10;
inline constexpr size_t MAX_UP_NEXT_ROWS = 8;
inline constexpr uint32_t RECONNECT_GRACE_MS = 5000;

enum class PlaybackState : uint8_t {
  UNAVAILABLE = 0,
  STOPPED,
  PAUSED,
  PLAYING,
};

inline const char *playback_state_name(PlaybackState state) {
  switch (state) {
    case PlaybackState::PLAYING: return "playing";
    case PlaybackState::PAUSED: return "paused";
    case PlaybackState::STOPPED: return "stopped";
    case PlaybackState::UNAVAILABLE: return "unavailable";
  }
  return "unavailable";
}

// The optional now_playing `controls` field (phase N15): which controls the
// current player offers. Absent = every control (the Spotify extension and
// older companions); present = only the listed ones (an empty list: none).
enum Control : uint8_t {
  CONTROL_PLAY_PAUSE = 1u << 0,
  CONTROL_NEXT = 1u << 1,
  CONTROL_PREVIOUS = 1u << 2,
  CONTROL_SEEK = 1u << 3,
  CONTROL_LIKE = 1u << 4,
  CONTROL_QUEUE = 1u << 5,
  CONTROL_LYRICS = 1u << 6,
  CONTROL_SHUFFLE = 1u << 7,
};
inline constexpr uint8_t ALL_CONTROLS = 0xFF;

// Bit of one contract name, 0 for an unknown one.
inline uint8_t control_bit(const std::string &name) {
  static const char *const NAMES[] = {"play_pause", "next", "previous", "seek", "like", "queue", "lyrics", "shuffle"};
  for (uint8_t i = 0; i < 8; ++i)
    if (name == NAMES[i]) return static_cast<uint8_t>(1u << i);
  return 0;
}

struct QueueItem {
  std::string id;
  std::string title;
  std::string artist;
  uint32_t duration_ms{0};
  bool has_duration{false};
};

struct Snapshot {
  uint32_t generation{0};
  PlaybackState state{PlaybackState::UNAVAILABLE};
  std::string application_id;
  std::string application_name;
  std::string content_id;
  std::string title;
  std::string artist;
  std::string album;
  uint32_t duration_ms{0};
  // Position when the Companion sent the message; the pop-up interpolates
  // from received_at_ms with playback_rate.
  uint32_t position_ms{0};
  float playback_rate{0.0f};
  uint32_t received_at_ms{0};
  bool has_artwork{false};
  std::string artwork_sha256;  // lower-case hex, empty when not supplied
  int8_t liked{-1};            // -1 unknown, 0 not liked, 1 liked
  bool has_up_next{false};
  std::vector<QueueItem> up_next;
  bool has_up_next_total{false};
  uint32_t up_next_total{0};
  uint8_t controls{ALL_CONTROLS};  // Control bits; ALL_CONTROLS when the field was absent
  uint32_t revision{0};        // assigned by Store::set
};

inline bool playback_available(const Snapshot &snapshot) {
  return snapshot.state != PlaybackState::UNAVAILABLE;
}

inline bool offers(const Snapshot &snapshot, Control control) { return (snapshot.controls & control) != 0; }

// A complete encoded JPEG pushed by the Companion. The store owns the bytes
// until the pop-up takes them; release() returns them to their allocator.
struct PendingArtwork {
  using Release = void (*)(uint8_t *data, size_t size);
  uint32_t generation{0};
  std::string sha256;
  uint8_t *data{nullptr};
  size_t size{0};
  Release release_fn{nullptr};

  explicit operator bool() const { return data != nullptr; }
  void release() {
    if (data && release_fn) release_fn(data, size);
    data = nullptr;
    size = 0;
  }
};

class Store {
 public:
  Store() = default;
  Store(const Store &) = delete;
  Store &operator=(const Store &) = delete;
  ~Store() {
    std::lock_guard<std::mutex> lock(mutex_);
    artwork_.release();
  }

  void set(Snapshot snapshot) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      snapshot.revision = ++revision_;
      if (snapshot.revision == 0) snapshot.revision = ++revision_;
      snapshot_ = std::move(snapshot);
    }
    dirty_.store(true);
  }

  // Marks the current snapshot unavailable (disconnect grace expiry). Returns
  // false when it already was, so callers can avoid waking the UI for nothing.
  bool mark_unavailable() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (snapshot_.state == PlaybackState::UNAVAILABLE) return false;
      snapshot_.state = PlaybackState::UNAVAILABLE;
      snapshot_.has_artwork = false;
      snapshot_.playback_rate = 0.0f;
      snapshot_.revision = ++revision_;
      artwork_.release();
    }
    dirty_.store(true);
    return true;
  }

  Snapshot snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return snapshot_;
  }

  // Revision of the current snapshot (Store::set numbers them): a reader that
  // only needs to know whether anything changed need not copy the snapshot.
  uint32_t revision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return snapshot_.revision;
  }

  bool consume_dirty() { return dirty_.exchange(false); }
  bool dirty() const { return dirty_.load(); }

  // Ownership of data transfers to the store. A newer offer replaces (and
  // releases) an older one that the pop-up has not consumed yet.
  void offer_artwork(uint32_t generation, std::string sha256, uint8_t *data, size_t size,
                     PendingArtwork::Release release_fn) {
    if (!data) return;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      artwork_.release();
      artwork_ = PendingArtwork{generation, std::move(sha256), data, size, release_fn};
    }
    dirty_.store(true);
  }

  // The caller owns the returned bytes and must load or release() them.
  PendingArtwork take_artwork() {
    std::lock_guard<std::mutex> lock(mutex_);
    PendingArtwork taken = artwork_;
    artwork_ = PendingArtwork{};
    return taken;
  }

  bool artwork_pending() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<bool>(artwork_);
  }

  // Installed by the Companion transport; asks the computer to resend the
  // artwork of a generation (artwork.request).
  void set_artwork_requester(std::function<void(uint32_t)> requester) {
    std::lock_guard<std::mutex> lock(mutex_);
    artwork_requester_ = std::move(requester);
  }

  bool request_artwork(uint32_t generation) {
    std::function<void(uint32_t)> requester;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      requester = artwork_requester_;
    }
    if (!requester || generation == 0) return false;
    requester(generation);
    return true;
  }

  void reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot_ = Snapshot{};
    artwork_.release();
    dirty_.store(false);
  }

 private:
  mutable std::mutex mutex_;
  Snapshot snapshot_{};
  PendingArtwork artwork_{};
  std::function<void(uint32_t)> artwork_requester_;
  uint32_t revision_{0};
  std::atomic<bool> dirty_{false};
};

inline Store &store() {
  static Store instance;
  return instance;
}

}  // namespace espdesktop::now_playing
