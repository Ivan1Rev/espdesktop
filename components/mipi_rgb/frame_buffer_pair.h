#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "warm_filter.h"

namespace esphome::mipi_rgb {

// LVGL may flush a page in many rotated strips. Keep them off the scanned
// buffer until the driver presents the complete refresh at a frame boundary.
class FrameBufferPair {
 public:
  void reset(uint16_t *front, uint16_t *back, int width, int height) {
    this->front_ = front;
    this->back_ = back;
    this->width_ = width;
    this->height_ = height;
    this->dirty_ = false;
  }

  bool available() const { return this->front_ && this->back_; }
  bool dirty() const { return this->dirty_; }
  const uint16_t *front() const { return this->front_; }
  const uint16_t *pending() const { return this->back_; }

  bool write(int x, int y, int width, int height, const uint8_t *pixels,
             int x_offset, int y_offset, int x_pad) {
    if (!this->available() || !pixels || x < 0 || y < 0 || width <= 0 || height <= 0 ||
        x > this->width_ || width > this->width_ - x ||
        y > this->height_ || height > this->height_ - y ||
        x_offset < 0 || y_offset < 0 || x_pad < 0) return false;
    const size_t stride = (static_cast<size_t>(x_offset) + width + x_pad) * sizeof(uint16_t);
    pixels += static_cast<size_t>(y_offset) * stride + x_offset * sizeof(uint16_t);
    const WarmFilter &warm = warm_filter();
    if (warm.active()) {
      // Fork add-on (warm light): every pixel tinted on its way in.
      for (int row = 0; row < height; ++row)
        warm.copy(this->back_ + static_cast<size_t>(y + row) * this->width_ + x, pixels + row * stride, width);
    } else {
      for (int row = 0; row < height; ++row) {
        std::memcpy(this->back_ + static_cast<size_t>(y + row) * this->width_ + x,
                    pixels + row * stride, width * sizeof(uint16_t));
      }
    }
    if (!this->dirty_) this->rect_count_ = 0;
    this->add_rect_(Rect{x, y, x + width, y + height});
    this->dirty_ = true;
    return true;
  }

  // Call only after the RGB driver signals the old front buffer is reusable.
  // Copy just the changed rectangles so partial updates start from the same
  // image next time, without a whole-frame copy for every clock/status update.
  // Returns the number of pixels copied.
  size_t complete() {
    if (!this->dirty_) return 0;
    std::swap(this->front_, this->back_);
    size_t copied = 0;
    for (size_t i = 0; i < this->rect_count_; ++i) {
      const Rect &r = this->rects_[i];
      for (int row = r.top; row < r.bottom; ++row) {
        const size_t offset = static_cast<size_t>(row) * this->width_ + r.left;
        std::memcpy(this->back_ + offset, this->front_ + offset, (r.right - r.left) * sizeof(uint16_t));
      }
      copied += r.area();
    }
    this->last_copied_ = copied;
    this->dirty_ = false;
    return copied;
  }

  // Fork (P11): how many separate dirty rectangles a frame keeps (1..8). A
  // write that touches or overlaps one (or with all of them in use: the one
  // that grows least) is merged into it, so two small updates far apart (the
  // old and the new focused card) copy two small areas instead of the large
  // rectangle around both. 1 = the stock behaviour (one union rectangle).
  void set_max_rects(size_t count) {
    this->max_rects_ = std::max<size_t>(1, std::min(count, MAX_RECTS));
  }
  size_t max_rects() const { return this->max_rects_; }
  // The rectangles of the pending frame (valid until complete()).
  size_t rect_count() const { return this->dirty_ ? this->rect_count_ : 0; }
  // Pixels the single union rectangle of the pending frame would cover (what
  // the stock driver copies): for measurements.
  size_t union_area() const {
    if (!this->dirty_ || this->rect_count_ == 0) return 0;
    Rect u = this->rects_[0];
    for (size_t i = 1; i < this->rect_count_; ++i) u = u.join(this->rects_[i]);
    return u.area();
  }
  size_t last_copied() const { return this->last_copied_; }

  static constexpr size_t MAX_RECTS = 8;

 protected:
  struct Rect {
    int left, top, right, bottom;
    size_t area() const { return static_cast<size_t>(right - left) * static_cast<size_t>(bottom - top); }
    Rect join(const Rect &o) const {
      return Rect{std::min(left, o.left), std::min(top, o.top), std::max(right, o.right), std::max(bottom, o.bottom)};
    }
    // Overlapping or sharing an edge: joining them costs nothing extra when
    // they line up (LVGL flushes one area as strips of whole rows).
    bool touches(const Rect &o) const {
      return left <= o.right && o.left <= right && top <= o.bottom && o.top <= bottom;
    }
  };

  void add_rect_(const Rect &r) {
    // Merge into a rectangle when the join is not bigger than both apart.
    size_t best = MAX_RECTS;
    long long best_growth = 0;
    for (size_t i = 0; i < this->rect_count_; ++i) {
      const Rect &e = this->rects_[i];
      const long long growth = static_cast<long long>(e.join(r).area()) - static_cast<long long>(e.area()) -
                               static_cast<long long>(r.area());
      if (best == MAX_RECTS || growth < best_growth) {
        best = i;
        best_growth = growth;
      }
    }
    if (best != MAX_RECTS && (this->rect_count_ >= this->max_rects_ ||
                              (best_growth <= 0 && this->rects_[best].touches(r)))) {
      this->rects_[best] = this->rects_[best].join(r);
      return;
    }
    this->rects_[this->rect_count_++] = r;
  }

  uint16_t *front_ = nullptr;
  uint16_t *back_ = nullptr;
  int width_ = 0;
  int height_ = 0;
  Rect rects_[MAX_RECTS]{};
  size_t rect_count_ = 0;
  size_t max_rects_ = MAX_RECTS;
  size_t last_copied_ = 0;
  bool dirty_ = false;
};

}  // namespace esphome::mipi_rgb
