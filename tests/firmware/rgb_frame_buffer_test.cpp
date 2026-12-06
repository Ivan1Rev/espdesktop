#include <array>
#include <cassert>
#include <cstdint>
#include <random>
#include <vector>
#include "../../components/mipi_rgb/frame_buffer_pair.h"

namespace {

// P11: several dirty rectangles per frame. Random frames of random writes
// against a reference image: after complete() both buffers must equal the
// reference (every written pixel copied), whatever the rectangle limit.
void several_rectangles() {
  using esphome::mipi_rgb::FrameBufferPair;
  constexpr int W = 37, H = 29;
  std::vector<uint16_t> front(W * H, 0), back(W * H, 0), reference(W * H, 0);
  FrameBufferPair frames;
  frames.reset(front.data(), back.data(), W, H);
  std::mt19937 random(1234);
  uint16_t colour = 1;
  for (int frame = 0; frame < 4000; ++frame) {
    frames.set_max_rects(1 + random() % 9);  // 1..9, clamped to 8
    const int writes = 1 + random() % 12;
    for (int i = 0; i < writes; ++i) {
      const int x = random() % W, y = random() % H;
      const int w = 1 + random() % (W - x), h = 1 + random() % (H - y);
      std::vector<uint16_t> pixels(w * h);
      for (auto &p : pixels) p = colour++;
      assert(frames.write(x, y, w, h, reinterpret_cast<const uint8_t *>(pixels.data()), 0, 0, 0));
      for (int row = 0; row < h; ++row)
        for (int col = 0; col < w; ++col) reference[(y + row) * W + x + col] = pixels[row * w + col];
      assert(frames.rect_count() >= 1 && frames.rect_count() <= frames.max_rects());
    }
    const size_t union_px = frames.union_area();
    const size_t copied = frames.complete();
    assert(frames.last_copied() == copied);
    if (frames.max_rects() == 1) assert(copied == union_px);  // stock behaviour
    const uint16_t *a = frames.front();
    const uint16_t *b = frames.pending();
    for (int i = 0; i < W * H; ++i) assert(a[i] == reference[i] && b[i] == reference[i]);
  }
  // Two small updates in opposite corners: two small copies, not the screen.
  std::vector<uint16_t> f2(100 * 100, 0), b2(100 * 100, 0), card(10 * 10, 7);
  frames.reset(f2.data(), b2.data(), 100, 100);
  frames.set_max_rects(8);
  // Each card arrives as two strips of five rows (one LVGL area).
  for (int strip = 0; strip < 2; ++strip) {
    assert(frames.write(0, strip * 5, 10, 5, reinterpret_cast<const uint8_t *>(card.data()), 0, 0, 0));
  }
  for (int strip = 0; strip < 2; ++strip) {
    assert(frames.write(90, 90 + strip * 5, 10, 5, reinterpret_cast<const uint8_t *>(card.data()), 0, 0, 0));
  }
  assert(frames.rect_count() == 2 && frames.union_area() == 10000);
  assert(frames.complete() == 200);
  assert(f2 == b2 && f2[0] == 7 && f2[99 * 100 + 99] == 7 && f2[50 * 100 + 50] == 0);
  // With the limit at one rectangle the same frame copies the union (stock).
  frames.set_max_rects(1);
  for (int strip = 0; strip < 2; ++strip)
    assert(frames.write(0, strip * 5, 10, 5, reinterpret_cast<const uint8_t *>(card.data()), 0, 0, 0));
  assert(frames.write(90, 90, 10, 10, reinterpret_cast<const uint8_t *>(card.data()), 0, 0, 0));
  assert(frames.rect_count() == 1 && frames.complete() == 10000 && f2 == b2);
  // A frame with nothing written copies nothing.
  assert(frames.complete() == 0);
}

}  // namespace

int main() {
  several_rectangles();
  using esphome::mipi_rgb::FrameBufferPair;
  std::array<uint16_t, 24> front{}, back{};
  FrameBufferPair frames;
  frames.reset(front.data(), back.data(), 6, 4);
  // A full page arrives in separate strips: none may touch the scanned image.
  for (int row = 0; row < 4; ++row) {
    std::array<uint16_t, 6> strip;
    strip.fill(row + 1);
    assert(frames.write(0, row, 6, 1, reinterpret_cast<const uint8_t *>(strip.data()), 0, 0, 0));
    for (auto pixel : front) assert(pixel == 0);
  }
  assert(frames.dirty() && frames.pending() == back.data());
  // Once the driver confirms presentation, the old front is synchronized.
  frames.complete();
  assert(front == back && !frames.dirty());
  for (int row = 0; row < 4; ++row)
    for (int col = 0; col < 6; ++col) assert(front[row * 6 + col] == row + 1);
  // Padded/offset source rows and repeated partial updates preserve old pixels.
  std::array<uint16_t, 16> source{};
  source[5] = 91; source[6] = 92; source[9] = 93; source[10] = 94;
  for (int visit = 0; visit < 20; ++visit) {
    const auto original = front;
    const auto old_back = back;
    assert(frames.write(2, 1, 2, 2, reinterpret_cast<const uint8_t *>(source.data()), 1, 1, 1));
    // The scanned buffer remains unchanged regardless of which buffer is front.
    if (frames.pending() == back.data()) assert(front == original);
    else assert(back == old_back);
    frames.complete();
    assert(front == back && front[8] == 91 && front[9] == 92 && front[14] == 93 && front[15] == 94);
    assert(front[0] == 1 && front[23] == 4);
  }
  const auto original = front;
  assert(!frames.write(-1, 0, 1, 1, reinterpret_cast<const uint8_t *>(source.data()), 0, 0, 0));
  assert(!frames.write(5, 3, 2, 1, reinterpret_cast<const uint8_t *>(source.data()), 0, 0, 0));
  assert(!frames.write(0, 0, 1, 1, nullptr, 0, 0, 0));
  assert(!frames.write(0, 0, 1, 1, reinterpret_cast<const uint8_t *>(source.data()), -1, 0, 0));
  frames.complete();
  assert(front == original && back == original && !frames.dirty());
  frames.reset(nullptr, nullptr, 6, 4);
  assert(!frames.available());
}
