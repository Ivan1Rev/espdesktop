"""Fork add-on in the artwork component: the post-process hook that runs between
"decoded" and "shown" (the Spotify sheet paints its glass panel there).

Compiles the production block of ArtworkImage::finish_download_() and the
production discard_decode_buffer_() with the rest of the component stubbed."""
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
source_cpp = (ROOT / "components/artwork_image/artwork_image.cpp").read_text()
header = (ROOT / "components/artwork_image/artwork_image.h").read_text()

finish = source_cpp[source_cpp.index("bool ArtworkImage::finish_download_() {"):]
start = finish.index("  // Fork add-on: let the owner work on the decoded picture")
end = finish.index("  if (!this->promote_decode_buffer_()) {")
hook = finish[start:end]
assert hook.rstrip().endswith("this->post_process_started_ = false;")
# It sits after the "newer URL queued" check and before the picture is shown.
assert finish.index("has_newer_pending_update_()") < start
discard = source_cpp[source_cpp.index("void ArtworkImage::discard_decode_buffer_() {"):]
discard = discard[:discard.index("\n}") + 2]

# The header declares the hook; unset is the default.
assert "using PostProcess = std::function<bool(uint8_t *pixels, int width, int height, bool first)>;" in header
assert "void set_post_process(PostProcess callback) { this->post_process_ = std::move(callback); }" in header
assert "PostProcess post_process_{};" in header and "bool post_process_started_{false};" in header

code = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
struct Allocator { int frees = 0; void deallocate(uint8_t *, size_t) { ++frees; } };
struct ArtworkImage {
  using PostProcess = std::function<bool(uint8_t *pixels, int width, int height, bool first)>;
  PostProcess post_process_{};
  bool post_process_started_{false};
  uint8_t *decode_buffer_{nullptr};
  int decode_buffer_width_{0}, decode_buffer_height_{0};
  int decode_content_width_{0}, decode_content_height_{0}, decode_offset_x_{0}, decode_offset_y_{0};
  Allocator allocator_;
  int loop_enables = 0, promotions = 0;
  void enable_loop() { ++loop_enables; }
  size_t get_decode_buffer_size_() const { return 1; }
  void discard_decode_buffer_();
  // The part of finish_download_() around the hook.
  bool finish() {
''' + hook + r'''
    ++promotions;
    return true;
  }
};
''' + discard + r'''
int main() {
  uint8_t pixels[8]{};
  // Without a hook the picture is shown at once, as in the stock component.
  {
    ArtworkImage image;
    image.decode_buffer_ = pixels;
    image.decode_buffer_width_ = image.decode_buffer_height_ = 2;
    assert(image.finish() && image.promotions == 1 && image.loop_enables == 0);
  }
  // With one, loop() comes back until it says it is finished.
  ArtworkImage image;
  int calls = 0, firsts = 0, passes_needed = 3;
  image.post_process_ = [&](uint8_t *data, int width, int height, bool first) {
    assert(data == pixels && width == 2 && height == 2);
    ++calls;
    if (first) ++firsts;
    return calls >= passes_needed;
  };
  image.decode_buffer_ = pixels;
  image.decode_buffer_width_ = image.decode_buffer_height_ = 2;
  assert(!image.finish() && image.promotions == 0 && image.loop_enables == 1);
  assert(!image.finish() && image.promotions == 0 && image.loop_enables == 2);
  assert(image.finish() && image.promotions == 1);
  assert(calls == 3 && firsts == 1);
  assert(!image.post_process_started_);
  // The next picture starts with "first" again.
  calls = 0; firsts = 0; passes_needed = 1;
  assert(image.finish() && calls == 1 && firsts == 1 && image.promotions == 2);
  // A picture that goes away half-way (a newer one, a release) starts over.
  calls = 0; firsts = 0; passes_needed = 5;
  assert(!image.finish() && firsts == 1 && image.post_process_started_);
  image.discard_decode_buffer_();
  assert(!image.post_process_started_ && image.decode_buffer_ == nullptr && image.allocator_.frees == 1);
  image.decode_buffer_ = pixels;
  image.decode_buffer_width_ = image.decode_buffer_height_ = 2;
  assert(!image.finish() && firsts == 2);
  // Nothing decoded: the hook is not called (the stock code reports the failure).
  ArtworkImage empty;
  bool called = false;
  empty.post_process_ = [&](uint8_t *, int, int, bool) { called = true; return true; };
  assert(empty.finish() && !called && empty.promotions == 1);
  std::puts("artwork_post_process_test: ok");
}
'''
compiler = sys.argv[1] if len(sys.argv) > 1 else "c++"
with tempfile.TemporaryDirectory(prefix="artwork-post-process-") as temp:
    cpp = Path(temp) / "test.cpp"
    cpp.write_text(code)
    binary = Path(temp) / "test"
    subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG", str(cpp), "-o", str(binary)],
                   check=True)
    subprocess.run([str(binary)], check=True)
