// Host tests for the lyrics of the Spotify sheet (phase P5): which line is
// "now" for a position, the time until the next one, the paging of unsynced
// lyrics, and the store that puts the Companion's frames back together.

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "now_playing_lyrics.h"

using namespace espdesktop::now_playing::lyrics;

static int failures = 0;

#define CHECK(condition)                                                        \
  do {                                                                          \
    if (!(condition)) {                                                         \
      std::cerr << __FILE__ << ":" << __LINE__ << ": " #condition "\n";         \
      ++failures;                                                               \
    }                                                                           \
  } while (false)

static Frame frame(uint32_t generation, uint32_t total, uint32_t offset, size_t count, bool synced = true,
                   uint32_t first_time = 0, uint32_t step = 1000) {
  Frame out;
  out.generation = generation;
  out.state = State::OK;
  out.synced = synced;
  out.total = total;
  out.offset = offset;
  for (size_t i = 0; i < count; ++i) {
    Line line;
    line.timed = synced;
    line.t = first_time + static_cast<uint32_t>((offset + i) * step);
    line.text = "Line " + std::to_string(offset + i);
    out.lines.push_back(line);
  }
  return out;
}

static void test_line_selection() {
  const uint32_t times[] = {1000, 5000, 5000, 9000, 20000};
  const size_t count = 5;
  // Before the first line.
  CHECK(line_at(times, count, 0) == -1);
  CHECK(line_at(times, count, 999) == -1);
  // Exactly on and between lines.
  CHECK(line_at(times, count, 1000) == 0);
  CHECK(line_at(times, count, 4999) == 0);
  // Identical timestamps: the last of them is "now".
  CHECK(line_at(times, count, 5000) == 2);
  CHECK(line_at(times, count, 8999) == 2);
  CHECK(line_at(times, count, 9000) == 3);
  // After the last line.
  CHECK(line_at(times, count, 20000) == 4);
  CHECK(line_at(times, count, 86400000) == 4);
  // A seek backwards simply asks again.
  CHECK(line_at(times, count, 15000) == 3);
  CHECK(line_at(times, count, 1200) == 0);
  CHECK(line_at(nullptr, 0, 5000) == -1);
  CHECK(line_at(times, 0, 5000) == -1);

  CHECK(ms_until_next(times, count, -1, 0) == 1000);
  CHECK(ms_until_next(times, count, 0, 1500) == 3500);
  // From line 0 the next start after the position is 5000 (lines 1 and 2 share it).
  CHECK(ms_until_next(times, count, 0, 4000) == 1000);
  CHECK(ms_until_next(times, count, 2, 6000) == 3000);
  CHECK(ms_until_next(times, count, 4, 25000) == UINT32_MAX);
}

static void test_paging() {
  CHECK(page_start_for(0, 200000, 40) == 0);
  CHECK(page_start_for(100000, 200000, 40) == 18);   // line 20 sits third
  CHECK(page_start_for(200000, 200000, 40) == 35);   // never past the last screen
  CHECK(page_start_for(300000, 200000, 40) == 35);
  CHECK(page_start_for(50000, 0, 40) == 0);
  CHECK(page_start_for(50000, 200000, 4) == 0);      // fits on one screen
  CHECK(page_step(0, +1, 40) == 5);
  CHECK(page_step(33, +1, 40) == 35);
  CHECK(page_step(35, +1, 40) == 35);
  CHECK(page_step(7, -1, 40) == 2);
  CHECK(page_step(3, -1, 40) == 0);
  CHECK(page_step(0, +1, 5) == 0);
}

static void test_clean_line() {
  CHECK(clean_line("plain") == "plain");
  CHECK(clean_line("a\nb\tc") == "a b c");
  CHECK(clean_line(std::string(120, 'x')).size() == MAX_LINE_BYTES);
  // 47 two-byte letters = 94 bytes, the 48th would pass 96 only if cut in half.
  std::string accents;
  for (int i = 0; i < 49; ++i) accents += "\xC3\xA9";
  const std::string cut = clean_line(accents);
  CHECK(cut.size() == 96);
  CHECK(cut.substr(94) == "\xC3\xA9");
  // A sequence that is cut short at the end of the text is dropped, not split.
  CHECK(clean_line("ab\xC3") == "ab");
}

static void test_store_single_frame() {
  Store store;
  // Nothing asked for: frames are ignored.
  CHECK(store.apply(frame(3, 2, 0, 2)) == Applied::IGNORED);
  CHECK(store.summary().state == State::IDLE);
  store.request(3, 100);
  CHECK(store.summary().state == State::LOADING);
  CHECK(store.summary().requested_at_ms == 100);
  CHECK(store.consume_dirty());
  // Another song's frame is ignored.
  CHECK(store.apply(frame(2, 2, 0, 2)) == Applied::IGNORED);
  CHECK(!store.consume_dirty());
  CHECK(store.apply(frame(3, 3, 0, 3, true, 2000)) == Applied::COMPLETE);
  CHECK(store.consume_dirty());
  const Summary summary = store.summary();
  CHECK(summary.state == State::OK);
  CHECK(summary.total == 3);
  CHECK(summary.synced);
  std::string text;
  uint32_t t = 0;
  CHECK(store.line(1, text, &t));
  CHECK(text == "Line 1");
  CHECK(t == 3000);
  CHECK(!store.line(3, text));
  CHECK(store.line_at(2500) == 0);
  CHECK(store.line_at(4000) == 2);
  CHECK(store.line_at(1000) == -1);
  CHECK(store.ms_until_next(0, 2500) == 500);
  CHECK(store.held_bytes() == 3 * 6 + 3 * 7);
  // The view closes: everything goes.
  store.clear();
  CHECK(store.summary().state == State::IDLE);
  CHECK(store.held_bytes() == 0);
  CHECK(!store.line(0, text));
}

static void test_store_chunks() {
  Store store;
  store.request(9, 0);
  // The worst case the brief names: 400 lines of 96 bytes would be 38,800
  // bytes; the panel keeps at most 32 KB, the Companion stops before that.
  // 400 short lines in seven frames of 64 (the last 16) are put back in order.
  uint32_t offset = 0;
  Applied last = Applied::PARTIAL;
  while (offset < 400) {
    const size_t count = offset + 64 <= 400 ? 64 : 400 - offset;
    last = store.apply(frame(9, 400, offset, count, true, 0, 500));
    offset += static_cast<uint32_t>(count);
    if (offset < 400) {
      CHECK(last == Applied::PARTIAL);
      CHECK(store.summary().state == State::LOADING);
    }
  }
  CHECK(last == Applied::COMPLETE);
  CHECK(store.summary().state == State::OK);
  CHECK(store.summary().total == 400);
  std::string text;
  CHECK(store.line(399, text) && text == "Line 399");
  CHECK(store.line(64, text) && text == "Line 64");
  CHECK(store.line_at(199999) == 399);

  // A frame out of order spoils the song: "none".
  store.request(10, 0);
  CHECK(store.apply(frame(10, 100, 0, 64)) == Applied::PARTIAL);
  CHECK(store.apply(frame(10, 100, 70, 30)) == Applied::REJECTED);
  CHECK(store.summary().state == State::NONE);
  CHECK(store.held_bytes() == 0);
  // A first frame again starts over.
  store.request(11, 0);
  CHECK(store.apply(frame(11, 70, 0, 64)) == Applied::PARTIAL);
  CHECK(store.apply(frame(11, 70, 0, 64)) == Applied::PARTIAL);
  CHECK(store.apply(frame(11, 70, 64, 6)) == Applied::COMPLETE);
  CHECK(store.summary().total == 70);
  // A frame that claims more lines than the total is refused.
  store.request(12, 0);
  CHECK(store.apply(frame(12, 10, 0, 11)) == Applied::REJECTED);
  // More than 400 lines or 64 per frame.
  store.request(13, 0);
  CHECK(store.apply(frame(13, 401, 0, 10)) == Applied::REJECTED);
  store.request(14, 0);
  CHECK(store.apply(frame(14, 100, 0, 65)) == Applied::REJECTED);
  // A later frame whose total or timing differs from the first.
  store.request(15, 0);
  CHECK(store.apply(frame(15, 100, 0, 64)) == Applied::PARTIAL);
  CHECK(store.apply(frame(15, 99, 64, 35)) == Applied::REJECTED);
}

static void test_store_text_limit() {
  Store store;
  store.request(4, 0);
  // The worst case: 400 lines of 96 bytes (38,800 bytes with terminators) in
  // seven frames all fit.
  Applied result = Applied::PARTIAL;
  for (uint32_t offset = 0; offset < 400 && result == Applied::PARTIAL; offset += 64) {
    Frame f = frame(4, 400, offset, offset + 64 <= 400 ? 64 : 400 - offset);
    for (Line &line : f.lines) line.text = std::string(96, 'w');
    result = store.apply(f);
  }
  CHECK(result == Applied::COMPLETE);
  CHECK(store.summary().text_bytes == 400 * 97);
  CHECK(store.held_bytes() == 400 * 97 + 400 * 6);
  std::string text;
  CHECK(store.line(399, text) && text.size() == 96);
  // Longer lines are cut to 96 bytes on the panel too.
  store.request(5, 0);
  Frame f = frame(5, 1, 0, 1);
  f.lines[0].text = std::string(200, 'x');
  CHECK(store.apply(f) == Applied::COMPLETE);
  CHECK(store.line(0, text) && text.size() == MAX_LINE_BYTES);
}

static void test_store_answers_and_times() {
  Store store;
  store.request(6, 0);
  Frame none;
  none.generation = 6;
  none.state = State::LOADING;
  CHECK(store.apply(none) == Applied::PARTIAL);
  CHECK(store.summary().state == State::LOADING);
  none.state = State::NONE;
  CHECK(store.apply(none) == Applied::COMPLETE);
  CHECK(store.summary().state == State::NONE);
  store.request(6, 0);
  none.state = State::UNSUPPORTED;
  CHECK(store.apply(none) == Applied::COMPLETE);
  CHECK(store.summary().state == State::UNSUPPORTED);
  // "ok" with no lines counts as none.
  store.request(6, 0);
  Frame empty = frame(6, 0, 0, 0);
  CHECK(store.apply(empty) == Applied::COMPLETE);
  CHECK(store.summary().state == State::NONE);

  // Times out of order are kept in order; an untimed line in synced lyrics
  // starts with the line before it.
  store.request(7, 0);
  Frame odd = frame(7, 4, 0, 4);
  odd.lines[0].t = 5000;
  odd.lines[1].t = 3000;
  odd.lines[2].timed = false;
  odd.lines[3].t = 8000;
  CHECK(store.apply(odd) == Applied::COMPLETE);
  uint32_t t = 0;
  std::string text;
  CHECK(store.line(1, text, &t) && t == 5000);
  CHECK(store.line(2, text, &t) && t == 5000);
  CHECK(store.line(3, text, &t) && t == 8000);
  CHECK(store.line_at(6000) == 2);

  // Unsynced lyrics have no "now" line.
  store.request(8, 0);
  CHECK(store.apply(frame(8, 3, 0, 3, false)) == Applied::COMPLETE);
  CHECK(!store.summary().synced);
  CHECK(store.line_at(100000) == -1);
  CHECK(store.ms_until_next(-1, 0) == UINT32_MAX);

  // A new song frees the old one at once.
  store.request(9, 0);
  CHECK(store.held_bytes() == 0);
  CHECK(store.summary().state == State::LOADING);
  // Revisions move with every visible change.
  const uint32_t before = store.summary().revision;
  store.apply(frame(9, 1, 0, 1));
  CHECK(store.summary().revision != before);
}

static void test_parse_state() {
  State state = State::IDLE;
  CHECK(parse_state("ok", state) && state == State::OK);
  CHECK(parse_state("none", state) && state == State::NONE);
  CHECK(parse_state("loading", state) && state == State::LOADING);
  CHECK(parse_state("unsupported", state) && state == State::UNSUPPORTED);
  CHECK(!parse_state("error", state));
  CHECK(std::string(state_name(State::OK)) == "ok");
}

int main() {
  test_line_selection();
  test_paging();
  test_clean_line();
  test_store_single_frame();
  test_store_chunks();
  test_store_text_limit();
  test_store_answers_and_times();
  test_parse_state();
  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "now_playing_lyrics_test passed\n";
  return 0;
}
