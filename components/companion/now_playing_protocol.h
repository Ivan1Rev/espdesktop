#pragma once

// Now-playing artwork transfer rules. Restored from the pre-#350 firmware
// (3c1595693^:components/companion/now_playing_protocol.h) with one change for
// the Spotify pop-up fork: every binary artwork frame starts with the ASCII
// magic "ARTW", so artwork and app-icon ("ICON") frames are dispatched by
// their first four bytes instead of by transfer state.
//
// Binary artwork frame (all integers big-endian):
//   offset 0  : 'A' 'R' 'T' 'W'
//   offset 4  : u32 generation   (now_playing generation of the transfer)
//   offset 8  : u32 byte offset  (must equal the panel's last artwork.ack nextOffset)
//   offset 12 : 1..COMPANION_ARTWORK_CHUNK_BYTES bytes of JPEG data
// The computer sends one frame per artwork.ack (stop-and-wait).

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "../espdesktop/companion_capabilities_generated.h"

namespace esphome::companion::protocol {

static constexpr size_t MAX_ARTWORK_BYTES = COMPANION_MAXIMUM_ARTWORK_BYTES;
static constexpr size_t MAX_ARTWORK_CHUNK_BYTES = COMPANION_ARTWORK_CHUNK_BYTES;
static constexpr size_t MAX_APP_ICON_FRAME_CHUNK_BYTES = COMPANION_APP_ICON_CHUNK_BYTES;
static constexpr size_t MAX_TEXT_FIELD_BYTES = 256;
static constexpr size_t MIN_ARTWORK_BYTES = 12;

static constexpr char ARTWORK_FRAME_MAGIC[4] = {'A', 'R', 'T', 'W'};
static constexpr char APP_ICON_FRAME_MAGIC[4] = {'I', 'C', 'O', 'N'};
static constexpr size_t ARTWORK_FRAME_HEADER_BYTES = 12;
static constexpr size_t APP_ICON_FRAME_HEADER_BYTES = 12;
static constexpr size_t MAX_ARTWORK_FRAME_BYTES = ARTWORK_FRAME_HEADER_BYTES + MAX_ARTWORK_CHUNK_BYTES;
static constexpr size_t MAX_APP_ICON_FRAME_BYTES = APP_ICON_FRAME_HEADER_BYTES + MAX_APP_ICON_FRAME_CHUNK_BYTES;
// Largest binary WebSocket frame the panel accepts (larger frames close the session).
static constexpr size_t MAX_BINARY_FRAME_BYTES =
    MAX_ARTWORK_FRAME_BYTES > MAX_APP_ICON_FRAME_BYTES ? MAX_ARTWORK_FRAME_BYTES : MAX_APP_ICON_FRAME_BYTES;

inline bool text_field_valid(size_t utf8_bytes) {
  return utf8_bytes <= MAX_TEXT_FIELD_BYTES;
}

inline bool artwork_begin_valid(bool authenticated, uint32_t generation,
                                uint32_t current_generation, bool artwork_expected,
                                size_t byte_length, bool jpeg_mime, bool sha256_valid) {
  return authenticated && generation != 0 && generation == current_generation &&
         artwork_expected && byte_length >= MIN_ARTWORK_BYTES && byte_length <= MAX_ARTWORK_BYTES &&
         jpeg_mime && sha256_valid;
}

inline bool artwork_chunk_valid(bool authenticated, uint32_t generation,
                                uint32_t transfer_generation, size_t offset,
                                size_t expected_offset, size_t chunk_size,
                                size_t declared_length) {
  return authenticated && generation != 0 && generation == transfer_generation &&
         offset == expected_offset && chunk_size > 0 &&
         chunk_size <= MAX_ARTWORK_CHUNK_BYTES && expected_offset <= declared_length &&
         chunk_size <= declared_length - expected_offset;
}

inline bool artwork_complete_valid(bool authenticated, uint32_t generation,
                                   uint32_t transfer_generation, size_t received,
                                   size_t declared_length, bool jpeg_signature,
                                   bool sha256_matches) {
  return authenticated && generation != 0 && generation == transfer_generation &&
         received == declared_length && jpeg_signature && sha256_matches;
}

inline bool jpeg_signature_valid(const uint8_t *data, size_t size) {
  return data && size >= 4 && data[0] == 0xff && data[1] == 0xd8 &&
         data[size - 2] == 0xff && data[size - 1] == 0xd9;
}

enum class BinaryFrameKind : uint8_t { UNKNOWN, APP_ICON, ARTWORK };

inline BinaryFrameKind binary_frame_kind(const uint8_t *data, size_t size) {
  if (!data || size < 4) return BinaryFrameKind::UNKNOWN;
  if (std::memcmp(data, ARTWORK_FRAME_MAGIC, 4) == 0) return BinaryFrameKind::ARTWORK;
  if (std::memcmp(data, APP_ICON_FRAME_MAGIC, 4) == 0) return BinaryFrameKind::APP_ICON;
  return BinaryFrameKind::UNKNOWN;
}

inline uint32_t read_u32_be(const uint8_t *data) {
  return (static_cast<uint32_t>(data[0]) << 24) | (static_cast<uint32_t>(data[1]) << 16) |
         (static_cast<uint32_t>(data[2]) << 8) | static_cast<uint32_t>(data[3]);
}

struct ArtworkFrame {
  uint32_t generation{0};
  uint32_t offset{0};
  const uint8_t *payload{nullptr};
  size_t payload_size{0};
};

// Parses the framing only; artwork_chunk_valid() checks it against the transfer.
inline bool parse_artwork_frame(const uint8_t *data, size_t size, ArtworkFrame &frame) {
  if (binary_frame_kind(data, size) != BinaryFrameKind::ARTWORK ||
      size <= ARTWORK_FRAME_HEADER_BYTES || size > MAX_ARTWORK_FRAME_BYTES) return false;
  frame.generation = read_u32_be(data + 4);
  frame.offset = read_u32_be(data + 8);
  frame.payload = data + ARTWORK_FRAME_HEADER_BYTES;
  frame.payload_size = size - ARTWORK_FRAME_HEADER_BYTES;
  return frame.generation != 0;
}

}  // namespace esphome::companion::protocol
