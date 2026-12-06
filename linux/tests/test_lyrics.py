"""Spotify lyrics (V2 phase P5): the sanitiser, the frames, the bridge request and the service action."""
from __future__ import annotations

import json
import os
import tempfile
import unittest
from pathlib import Path

import spotify_support as support
from spotify_support import FakeBridge, FakeClock, Sink, make_state

from test_now_playing import FakeFetcher

from espdesktop_companion import lyrics
from espdesktop_companion.local_ws import LocalWebSocketServer  # noqa: E402
from espdesktop_companion.now_playing import FEATURE, NowPlayingService, parse_session_features  # noqa: E402
from espdesktop_companion.protocol import MAXIMUM_TEXT_FRAME_BYTES, Protocol, utf8_length  # noqa: E402
from espdesktop_companion.spotify_bridge import (  # noqa: E402
    LyricsReply,
    LyricsReplyLine,
    MessageError,
    SpotifyBridge,
    parse_lyrics,
    read_token,
)

PROTOCOL = Protocol.load()
ROOT = Path(__file__).resolve().parents[2]
# A separate firmware checkout to compare with (optional); defaults to this one.
FIRMWARE = Path(os.environ.get("ESPDESKTOP_FIRMWARE_TREE") or ROOT)
TRACK_A = "spotify:track:aaaaaaaaaaaaaaaaaaaaaa"
TRACK_B = "spotify:track:bbbbbbbbbbbbbbbbbbbbbb"
L = lyrics.LyricsLine


def glyph_file_strings(path: Path) -> tuple[str, ...]:
    out = []
    for row in path.read_text(encoding="utf-8").splitlines():
        row = row.strip()
        if row.startswith("- "):
            out.append(json.loads(row[2:]))
    return tuple(out)


def reassemble(frames: list[dict]) -> list[dict]:
    lines: list[dict] = []
    for frame in frames:
        assert frame["offset"] == len(lines), (frame["offset"], len(lines))
        lines.extend(frame["lines"])
    assert all(frame["total"] == len(lines) for frame in frames)
    return lines


class GlyphTests(unittest.TestCase):
    def test_mirror_matches_the_fonts_glyph_list(self) -> None:
        checked = 0
        for root in (ROOT, FIRMWARE):
            path = root / "common" / "assets" / "text_glyphs.yaml"
            if path.is_file():
                self.assertEqual(glyph_file_strings(path), lyrics.TEXT_GLYPHS, path)
                checked += 1
        self.assertGreaterEqual(checked, 1)

    def test_both_lyric_fonts_use_that_list(self) -> None:
        fonts = FIRMWARE / "devices" / "guition-esp32-s3-4848s040" / "device" / "fonts.yaml"
        if not fonts.is_file():
            self.skipTest("firmware worktree not present")
        text = fonts.read_text(encoding="utf-8")
        for font_id in ("font_text_body", "font_text_title"):
            block = text.split(f"id: {font_id}", 1)[1].split("- file:", 1)[0]
            self.assertIn("glyphs: !include ../../../common/assets/text_glyphs.yaml", block, font_id)


class SanitiserTests(unittest.TestCase):
    def test_table(self) -> None:
        table = [
            ("Don’t stop", "Don't stop"),
            ("“Quoted” ‘words’", "\"Quoted\" 'words'"),
            ("Wait — now – then", "Wait - now - then"),
            ("And then…", "And then..."),
            ("tabs\tand\nnewlines\x00here", "tabs and newlines here"),
            ("  many    spaces  here  ", "many spaces here"),
            ("Ça va, señor? Füße, Łódź", "Ça va, señor? Füße, Łódź"),
            ("Café", "Café"),                     # decomposed accent made whole
            ("Привет, мир", "Привет, мир"),             # Cyrillic is in the fonts
            ("Γειά σου", "Γειά σου"),                   # Greek too
            ("Love 愛 you", "Love you"),                 # what the fonts lack goes
            ("♪", "..."),                                # nothing drawable left
            ("", "..."),
            ("愛してる", "..."),
            ("Oh! ♪", "Oh!"),
            ("?!", "?!"),
            ("Ðð", "..."),                               # the two letters the fonts lack
        ]
        for given, wanted in table:
            self.assertEqual(lyrics.clean_line(given), wanted, given)

    def test_long_lines_are_cut_on_a_word_with_an_ellipsis(self) -> None:
        line = " ".join(["word"] * 40)  # 199 bytes
        cut = lyrics.clean_line(line)
        self.assertLessEqual(utf8_length(cut), 96)
        self.assertTrue(cut.endswith("…"))
        self.assertTrue(cut[:-1].endswith("word"))
        accents = "é" * 80  # one 160-byte word: cut inside it, never inside a letter
        cut = lyrics.clean_line(accents)
        self.assertLessEqual(utf8_length(cut), 96)
        self.assertTrue(cut.endswith("…"))
        exactly = "x" * 96
        self.assertEqual(lyrics.clean_line(exactly), exactly)

    def test_prepare_synced_sorts_and_keeps_gaps(self) -> None:
        prepared = lyrics.prepare([L(9000, "third"), L(1000, "first"), L(5000, "♪"), L(5000, "second"),
                                   L(20000, "")], True)
        self.assertEqual(prepared.state, "ok")
        self.assertTrue(prepared.synced)
        self.assertEqual([(line.t, line.text) for line in prepared.lines],
                         [(1000, "first"), (5000, "..."), (5000, "second"), (9000, "third")])

    def test_prepare_unsynced_drops_blank_lines(self) -> None:
        prepared = lyrics.prepare([L(None, "Verse one"), L(None, ""), L(None, "Verse two")], False)
        self.assertEqual(prepared.state, "ok")
        self.assertFalse(prepared.synced)
        self.assertEqual([line.text for line in prepared.lines], ["Verse one", "Verse two"])
        self.assertTrue(all(line.t is None for line in prepared.lines))
        # Synced without any time is plain text.
        self.assertFalse(lyrics.prepare([L(None, "a line")], True).synced)

    def test_unsupported_and_none(self) -> None:
        japanese = [L(i * 1000, "君の名は") for i in range(8)] + [L(9000, "Yeah"), L(10000, "Oh")]
        self.assertEqual(lyrics.prepare(japanese, True).state, "unsupported")
        half = [L(i * 1000, "君の名は") for i in range(5)] + [L(6000 + i, f"Line {i}") for i in range(5)]
        self.assertEqual(lyrics.prepare(half, True).state, "ok")
        self.assertEqual(lyrics.prepare([L(0, "♪"), L(1000, "")], True).state, "none")
        self.assertEqual(lyrics.prepare([], True).state, "none")

    def test_at_most_400_lines(self) -> None:
        prepared = lyrics.prepare([L(i, f"Line {i}") for i in range(450)], True)
        self.assertEqual(len(prepared.lines), 400)

    def test_lrc(self) -> None:
        parsed = lyrics.parse_lrc("[ar: x]\n[00:01.50] One\n[00:10.00][01:00.25]Two\nnot a line\n[00:05] Three")
        self.assertEqual([(line.t, line.text) for line in parsed],
                         [(1500, "One"), (5000, "Three"), (10000, "Two"), (60250, "Two")])


class FrameTests(unittest.TestCase):
    def valid(self, fields: dict) -> bool:
        message = PROTOCOL.message(lyrics.MESSAGE_TYPE, **fields)
        return PROTOCOL.validate(message, "mac_to_panel", "connected") and PROTOCOL.encoded_length_ok(message)

    def test_worst_case_400_lines_of_96_bytes(self) -> None:
        # Every byte a quote or a backslash: 192 bytes once escaped.
        text = '"\\' * 48
        prepared = lyrics.Prepared("ok", True, tuple(L(86_400_000 - 400 + i, text) for i in range(400)))
        frames = lyrics.frames(4294967295, prepared)
        self.assertGreaterEqual(len(frames), 7)
        for frame in frames:
            self.assertLessEqual(len(frame["lines"]), 64)
            self.assertLessEqual(lyrics.encoded_size(frame), MAXIMUM_TEXT_FRAME_BYTES)
            self.assertTrue(self.valid(frame))
        lines = reassemble(frames)
        self.assertEqual(len(lines), 400)
        self.assertTrue(all(line["text"] == text for line in lines))
        # The panel keeps 400 x 97 bytes: the whole song fits.
        self.assertLessEqual(sum(utf8_length(line["text"]) + 1 for line in lines), 400 * 97)

    def test_small_song_is_one_frame(self) -> None:
        prepared = lyrics.prepare([L(1000, "One"), L(2000, "Two")], True)
        frames = lyrics.frames(7, prepared)
        self.assertEqual(frames, [{"generation": 7, "state": "ok", "synced": True, "total": 2, "offset": 0,
                                   "lines": [{"t": 1000, "text": "One"}, {"t": 2000, "text": "Two"}]}])
        self.assertTrue(self.valid(frames[0]))
        unsynced = lyrics.frames(7, lyrics.prepare([L(None, "One")], False))
        self.assertEqual(unsynced[0]["lines"], [{"text": "One"}])
        self.assertTrue(self.valid(unsynced[0]))

    def test_answers_without_lines(self) -> None:
        for state in ("none", "unsupported"):
            frames = lyrics.frames(3, lyrics.Prepared(state, False, ()))
            self.assertEqual(frames, [lyrics.answer(3, state)])
            self.assertTrue(self.valid(frames[0]))
        self.assertTrue(self.valid(lyrics.answer(3, "loading")))


class ParseTests(unittest.TestCase):
    def test_lyrics_message(self) -> None:
        reply = parse_lyrics({"type": "lyrics", "id": 4, "uri": TRACK_A, "source": "spotify", "synced": True,
                              "lines": [{"t": 1000, "text": "One"}, {"t": 2500.7, "text": "Two\x01"}]})
        self.assertEqual(reply, LyricsReply(4, TRACK_A, "spotify", True,
                                            (LyricsReplyLine(1000, "One"), LyricsReplyLine(2500, "Two"))))
        none = parse_lyrics({"type": "lyrics", "id": 5, "uri": TRACK_A, "source": "none", "synced": False,
                             "lines": []})
        self.assertEqual(none.lines, ())
        bad = [
            {"type": "lyrics", "id": 0, "uri": TRACK_A, "source": "spotify", "synced": True, "lines": []},
            {"type": "lyrics", "id": 1, "uri": "https://x", "source": "spotify", "synced": True, "lines": []},
            {"type": "lyrics", "id": 1, "uri": TRACK_A, "source": "genius", "synced": True, "lines": []},
            {"type": "lyrics", "id": 1, "uri": TRACK_A, "source": "lrclib", "synced": "yes", "lines": []},
            {"type": "lyrics", "id": 1, "uri": TRACK_A, "source": "lrclib", "synced": True, "lines": {}},
            {"type": "lyrics", "id": 1, "uri": TRACK_A, "source": "lrclib", "synced": True,
             "lines": [{"t": -1, "text": "x"}]},
            {"type": "lyrics", "id": 1, "uri": TRACK_A, "source": "lrclib", "synced": True,
             "lines": [{"t": 1, "text": "x" * 1025}]},
            {"type": "lyrics", "id": 1, "uri": TRACK_A, "source": "lrclib", "synced": True,
             "lines": [{"t": 1, "text": "x"}] * 2001},
        ]
        for message in bad:
            with self.assertRaises(MessageError):
                parse_lyrics(message)


class BridgeLyricsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.app = support.application()

    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.token_file = Path(self.directory.name) / "spotify-token"
        self.logs: list[str] = []
        server = LocalWebSocketServer(port=0, logger=self.logs.append, close_timeout_ms=300)
        self.bridge = SpotifyBridge(self.token_file, server=server, hello_timeout_ms=300, command_timeout_ms=300,
                                    unavailable_grace_ms=150, logger=self.logs.append)
        self.assertTrue(self.bridge.start())
        self.client = support.RawClient(self.bridge.server.port)
        self.assertEqual(self.client.handshake()[0], 101)
        self.client.send_json({"type": "hello", "token": read_token(self.token_file), "version": 1})
        self.assertEqual(self.client.next_json(), {"type": "welcome", "version": 1})

    def tearDown(self) -> None:
        self.client.close()
        self.bridge.stop()
        support.spin(0.02)
        self.bridge.deleteLater()

    def test_request_reply_cache_and_one_request_per_track(self) -> None:
        answers: list = []
        self.assertTrue(self.bridge.request_lyrics(TRACK_A, lambda reply, error: answers.append((reply, error)),
                                                   title="Song", artist="Artist", album="Album", duration_ms=200000))
        # A second ask for the same track while the first runs sends nothing new.
        self.assertTrue(self.bridge.request_lyrics(TRACK_A, lambda reply, error: answers.append((reply, error))))
        command = self.client.next_json()
        self.assertEqual(command, {"type": "command", "id": command["id"], "action": "lyrics", "uri": TRACK_A,
                                   "title": "Song", "artist": "Artist", "album": "Album", "durationMs": 200000})
        self.assertIsNone(self.client.next_json(timeout=0.1))
        self.client.send_json({"type": "lyrics", "id": command["id"], "uri": TRACK_A, "source": "lrclib",
                               "synced": True, "lines": [{"t": 0, "text": "Hello"}]})
        self.client.send_json({"type": "result", "id": command["id"], "ok": True})
        self.assertTrue(support.wait_until(lambda: len(answers) == 2))
        self.assertEqual(answers[0][0].lines, (LyricsReplyLine(0, "Hello"),))
        self.assertEqual(answers[0], answers[1])
        # Cached: answered at once, nothing sent.
        cached: list = []
        self.assertTrue(self.bridge.request_lyrics(TRACK_A, lambda reply, error: cached.append(reply)))
        self.assertEqual(cached, [answers[0][0]])
        self.assertIsNone(self.client.next_json(timeout=0.1))

    def test_old_extension_and_timeout(self) -> None:
        answers: list = []
        self.bridge.request_lyrics(TRACK_B, lambda reply, error: answers.append((reply, error)), timeout_ms=5000)
        command = self.client.next_json()
        self.client.send_json({"type": "result", "id": command["id"], "ok": False, "error": "unknown_action"})
        self.assertTrue(support.wait_until(lambda: answers))
        self.assertEqual(answers, [(None, "unknown_action")])
        self.assertIsNone(self.bridge.cached_lyrics(TRACK_B))
        self.bridge.request_lyrics(TRACK_A, lambda reply, error: answers.append((reply, error)), timeout_ms=200)
        self.client.next_json()
        self.assertTrue(support.wait_until(lambda: len(answers) == 2, timeout=2.0))
        self.assertEqual(answers[1], (None, "timeout"))
        # A reply for another track's command is not taken for this one.
        self.bridge.request_lyrics(TRACK_B, lambda reply, error: answers.append((reply, error)), timeout_ms=5000)
        command = self.client.next_json()
        self.client.send_json({"type": "lyrics", "id": command["id"], "uri": TRACK_A, "source": "spotify",
                               "synced": False, "lines": [{"text": "x"}]})
        self.client.send_json({"type": "result", "id": command["id"], "ok": True})
        self.assertTrue(support.wait_until(lambda: len(answers) == 3))
        self.assertIsNone(answers[2][0])


class LyricsBridge(FakeBridge):
    def __init__(self) -> None:
        super().__init__()
        self.lyrics_requests: list[tuple[str, dict, object]] = []

    def request_lyrics(self, uri, done, **track) -> bool:
        if not self.connected:
            return False
        self.lyrics_requests.append((uri, track, done))
        return True


class ServiceLyricsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.app = support.application()

    def setUp(self) -> None:
        self.clock = FakeClock()
        self.bridge = LyricsBridge()
        self.sink = Sink()
        self.logs: list[str] = []
        self.service = NowPlayingService(self.bridge, self.sink.send_message, self.sink.send_binary,
                                         fetcher=FakeFetcher(), monotonic=self.clock.monotonic,
                                         logger=self.logs.append, resync_interval_ms=60_000)
        self.results: list[tuple[str, str]] = []

    def tearDown(self) -> None:
        self.service.end_session()
        self.service.deleteLater()
        support.spin(0.01)

    def start(self, features=(FEATURE, lyrics.FEATURE)) -> None:
        self.service.start_session(list(features), 480, 262144)
        self.bridge.push_state(make_state(TRACK_A, clock=self.clock))
        support.spin(0.01)

    def ask(self, generation: int | None = None) -> None:
        generation = self.service.generation if generation is None else generation
        self.assertTrue(self.service.invoke_action(f"spotify.lyrics.{generation}",
                                                   lambda status, detail: self.results.append((status, detail))))

    def frames(self) -> list[dict]:
        return self.sink.of_type(lyrics.MESSAGE_TYPE)

    def test_feature_parsing(self) -> None:
        self.assertTrue(parse_session_features({"features": [FEATURE, lyrics.FEATURE]}).lyrics)
        self.assertFalse(parse_session_features({"features": [lyrics.FEATURE]}).lyrics)
        self.assertFalse(parse_session_features({"features": [FEATURE]}).lyrics)

    def test_without_the_feature_nothing_is_sent(self) -> None:
        self.start(features=(FEATURE,))
        self.ask()
        self.assertEqual(self.results, [("not_allowed", "This display did not ask for lyrics.")])
        self.assertEqual(self.frames(), [])
        self.assertEqual(self.bridge.lyrics_requests, [])

    def test_request_reply_frames(self) -> None:
        self.start()
        generation = self.service.generation
        self.ask()
        self.assertEqual(self.results, [("performed", "")])
        self.assertEqual(self.frames(), [])  # nothing until the extension answers
        uri, track, done = self.bridge.lyrics_requests[0]
        self.assertEqual(uri, TRACK_A)
        self.assertEqual(track, {"title": "Song A", "artist": "Artist A", "album": "Album A", "duration_ms": 200000})
        done(LyricsReply(1, TRACK_A, "spotify", True,
                         (LyricsReplyLine(1000, "Hello — world"), LyricsReplyLine(4000, "Bye…"))), "")
        frames = self.frames()
        self.assertEqual(frames, [{"generation": generation, "state": "ok", "synced": True, "total": 2, "offset": 0,
                                   "lines": [{"t": 1000, "text": "Hello - world"}, {"t": 4000, "text": "Bye..."}]}])
        for frame in frames:
            message = PROTOCOL.message(lyrics.MESSAGE_TYPE, **frame)
            self.assertTrue(PROTOCOL.validate(message, "mac_to_panel", "connected"))

    def test_no_lyrics_unknown_song_and_stale_reply(self) -> None:
        self.start()
        generation = self.service.generation
        self.ask(generation + 5)
        self.assertEqual(self.results[-1][0], "not_found")
        self.ask()
        _, _, done = self.bridge.lyrics_requests[0]
        done(None, "timeout")
        self.assertEqual(self.frames()[-1], lyrics.answer(generation, "none"))
        # The song changes before the answer: nothing is sent for the old one.
        self.ask()
        _, _, done = self.bridge.lyrics_requests[1]
        self.bridge.push_state(make_state(TRACK_B, clock=self.clock))
        support.spin(0.01)
        count = len(self.frames())
        done(LyricsReply(2, TRACK_A, "spotify", True, (LyricsReplyLine(0, "old"),)), "")
        self.assertEqual(len(self.frames()), count)

    def test_podcasts_local_files_and_no_extension(self) -> None:
        self.start()
        self.bridge.push_state(make_state("spotify:episode:cccccccccccccccccccccc", media_type="episode",
                                          clock=self.clock))
        support.spin(0.01)
        self.ask()
        self.assertEqual(self.frames()[-1], lyrics.answer(self.service.generation, "none"))
        self.assertEqual(self.bridge.lyrics_requests, [])
        self.bridge.push_state(make_state(TRACK_B, clock=self.clock))
        support.spin(0.01)
        self.bridge.connected = False
        self.ask()
        self.assertEqual(self.frames()[-1], lyrics.answer(self.service.generation, "none"))

    def test_unsupported_script(self) -> None:
        self.start()
        self.ask()
        _, _, done = self.bridge.lyrics_requests[0]
        done(LyricsReply(1, TRACK_A, "lrclib", True, tuple(LyricsReplyLine(i, "君の名は") for i in range(6))), "")
        self.assertEqual(self.frames()[-1], lyrics.answer(self.service.generation, "unsupported"))


if __name__ == "__main__":
    unittest.main()
