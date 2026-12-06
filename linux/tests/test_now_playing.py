"""Spotify pop-up: now_playing building, generations, actions, album art and its transfer."""
from __future__ import annotations

import hashlib
import json
import os
import struct
import tempfile
import threading
import time
import unittest
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import spotify_support as support
from spotify_support import FakeBridge, FakeClock, Sink, make_queue, make_state

from PyQt6.QtCore import QBuffer, QByteArray, QIODevice, QObject, pyqtSignal  # noqa: E402
from PyQt6.QtGui import QColor, QImage, QImageReader, QPainter  # noqa: E402

from espdesktop_companion.now_playing import (  # noqa: E402
    ARTWORK_MAGIC,
    FEATURE,
    Artwork,
    ArtworkError,
    ArtworkFetcher,
    ArtworkSender,
    BinaryTransferSlot,
    FetchResult,
    NowPlayingService,
    artwork_url_allowed,
    build_now_playing,
    clean_text,
    contract_artwork_chunk_bytes,
    current_position_ms,
    encode_jpeg,
    parse_session_features,
    process_artwork,
    up_next_entries,
    validate_extension_fields,
)
from espdesktop_companion.protocol import Protocol, default_contract_path, utf8_length  # noqa: E402
from espdesktop_companion.spotify_bridge import QueueItem, SpotifyQueue  # noqa: E402

PROTOCOL = Protocol.load()
TRACK_A = "spotify:track:aaaaaaaaaaaaaaaaaaaaaa"
TRACK_B = "spotify:track:bbbbbbbbbbbbbbbbbbbbbb"
COVER_A = "https://i.scdn.co/image/ab67616d00001e02aaaaaaaaaaaaaaaaaaaaaaaa"
COVER_B = "https://i.scdn.co/image/ab67616d00001e02bbbbbbbbbbbbbbbbbbbbbbbb"


def extended_protocol(directory: Path) -> Protocol:
    """The companion contract plus the optional fields the firmware fork appends."""
    data = json.loads(default_contract_path().read_text(encoding="utf-8"))
    for message in data["protocol"]["messages"]:
        if message["id"] == "now_playing":
            message["fields"].update({
                "liked": {"type": "boolean", "optional": True},
                "upNext": {"type": "array", "optional": True, "maxItems": 10, "items": {"type": "object", "fields": {
                    "id": {"type": "string", "minLength": 1, "maxLength": 32},
                    "title": {"type": "string", "minLength": 0, "maxLength": 128},
                    "artist": {"type": "string", "minLength": 0, "maxLength": 128},
                    "durationMs": {"type": "number", "minimum": 0, "maximum": 86400000, "optional": True},
                }}},
                "upNextTotal": {"type": "integer", "minimum": 0, "maximum": 100000, "optional": True},
            })
        elif message["id"] == "auth.accepted":
            message["fields"].update({
                "features": {"type": "array", "optional": True, "maxItems": 16,
                             "items": {"type": "string", "minLength": 1, "maxLength": 32}},
                "artworkSide": {"type": "integer", "minimum": 64, "maximum": 480, "optional": True},
            })
    path = directory / "companion_capabilities.json"
    path.write_text(json.dumps(data), encoding="utf-8")
    return Protocol.load(path)


def valid_everywhere(test: unittest.TestCase, protocol: Protocol, message_type: str, fields: dict) -> None:
    """Valid for the companion's contract and for the fork's extended one."""
    for contract in (PROTOCOL, protocol):
        message = contract.message(message_type, **fields)
        test.assertTrue(contract.validate(message, "mac_to_panel", "connected"), (message_type, fields))
        test.assertTrue(contract.encoded_length_ok(message))
    if message_type == "now_playing":
        test.assertTrue(validate_extension_fields(fields))


def image_bytes(image: QImage, image_format: str = "PNG") -> bytes:
    array = QByteArray()
    buffer = QBuffer(array)
    buffer.open(QIODevice.OpenModeFlag.WriteOnly)
    image.save(buffer, image_format)
    buffer.close()
    return bytes(array)


def noise_image(side: int, seed: int) -> QImage:
    data = hashlib.shake_256(seed.to_bytes(4, "big")).digest(side * side * 3)
    return QImage(data, side, side, side * 3, QImage.Format.Format_RGB888).copy()


def noise_artwork(seed: int, side: int = 220) -> Artwork:
    return process_artwork(image_bytes(noise_image(side, seed)), side, 262144)


def jpeg_markers(data: bytes) -> list[int]:
    markers = []
    index = 2
    while index + 4 <= len(data):
        assert data[index] == 0xFF, "malformed JPEG"
        marker = data[index + 1]
        markers.append(marker)
        if marker == 0xDA:
            break
        index += 2 + struct.unpack(">H", data[index + 2:index + 4])[0]
    return markers


def png_header_only(width: int, height: int) -> bytes:
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    chunk = b"IHDR" + ihdr
    return b"\x89PNG\r\n\x1a\n" + struct.pack(">I", len(ihdr)) + chunk + struct.pack(">I", zlib.crc32(chunk))


class FakeFetcher(QObject):
    finished = pyqtSignal(object)

    def __init__(self) -> None:
        super().__init__()
        self.requests: list[tuple[int, str, int, int]] = []
        self.cancels = 0

    def allowed(self, url: object) -> bool:
        return artwork_url_allowed(url)

    def fetch(self, url: str, side: int, maximum_bytes: int) -> int:
        self.requests.append((len(self.requests) + 1, url, side, maximum_bytes))
        return len(self.requests)

    def cancel(self) -> None:
        self.cancels += 1

    def complete(self, artwork: Artwork | None, error: str = "", index: int = -1) -> None:
        token, url, side, _ = self.requests[index]
        self.finished.emit(FetchResult(token, url, side, artwork, error))


class OrderedSink(Sink):
    """Also keeps JSON and binary frames in one ordered list, like the socket."""

    def __init__(self) -> None:
        super().__init__()
        self.events: list[tuple] = []
        self.binary_accept = True

    def send_message(self, message_type: str, fields: dict) -> bool:
        self.events.append(("json", message_type, json.loads(json.dumps(fields))))
        return super().send_message(message_type, fields)

    def send_binary(self, frame: bytes) -> bool:
        self.events.append(("binary", bytes(frame)))
        self.frames.append(bytes(frame))
        return self.binary_accept


class FakePanel:
    """The pre-#350 firmware receive path (companion.cpp at 3c1595693^) with the ARTW tag.

    It consumes what the companion sent, in order, and answers through
    ``handle_panel_message`` like the real panel. It also enforces stop-and-wait.
    """

    CHUNK = 12288

    def __init__(self, service: NowPlayingService, sink: OrderedSink, ack: bool = True) -> None:
        self.service = service
        self.sink = sink
        self.ack = ack
        self.cursor = 0
        self.generation = 0
        self.follows = False
        self.transfer: dict | None = None
        self.delivered: list[tuple[int, bytes]] = []
        self.errors: list[str] = []
        self.aborts_sent: list[int] = []
        self.unacked_frames = 0
        self.now_playing: list[dict] = []

    def reply(self, message_type: str, **fields) -> None:
        self.service.handle_panel_message({"protocol": 4, "type": message_type, **fields})

    def reset(self, notify: bool) -> None:
        if self.transfer is not None and notify:
            self.aborts_sent.append(self.transfer["generation"])
            generation = self.transfer["generation"]
            self.transfer = None
            self.reply("artwork.abort", generation=generation)
        self.transfer = None

    def run(self, limit: int = 1000) -> None:
        for _ in range(limit):
            if self.cursor >= len(self.sink.events):
                return
            event = self.sink.events[self.cursor]
            self.cursor += 1
            if event[0] == "json":
                self.json(event[1], event[2])
            else:
                self.binary(event[1])
        raise AssertionError("the transfer did not settle")

    def json(self, message_type: str, fields: dict) -> None:
        generation = fields.get("generation", 0)
        if message_type == "now_playing":
            self.now_playing.append(fields)
            if generation < self.generation:
                return
            if generation != self.generation:
                self.reset(False)
            elif not fields["hasArtwork"]:
                self.reset(True)
            self.generation = generation
            self.follows = fields["hasArtwork"]
        elif message_type == "artwork.begin":
            length = fields["byteLength"]
            if not (generation == self.generation and self.follows and 12 <= length <= 262144
                    and fields["mimeType"] == "image/jpeg" and len(fields["sha256"]) == 64):
                self.errors.append("invalid_message")
                return
            self.transfer = {"generation": generation, "length": length, "sha256": fields["sha256"],
                             "data": bytearray()}
            self.unacked_frames = 0
            if self.ack:
                self.reply("artwork.ack", generation=generation, nextOffset=0)
        elif message_type == "artwork.end":
            transfer = self.transfer
            if transfer is None or generation != transfer["generation"] or len(transfer["data"]) != transfer["length"]:
                self.errors.append("invalid_message")
                return
            data = bytes(transfer["data"])
            if data[:2] != b"\xff\xd8" or data[-2:] != b"\xff\xd9" or \
                    hashlib.sha256(data).hexdigest() != transfer["sha256"]:
                self.reset(True)
                return
            self.delivered.append((generation, data))
            self.transfer = None
        elif message_type == "artwork.abort":
            if self.transfer is not None and generation == self.transfer["generation"]:
                self.transfer = None

    def binary(self, frame: bytes) -> None:
        self.unacked_frames += 1
        if self.unacked_frames > 1:
            self.errors.append("chunk sent before artwork.ack")
        transfer = self.transfer
        if transfer is None or len(frame) < 13 or len(frame) > self.CHUNK + 12 or frame[:4] != b"ARTW":
            self.errors.append("unexpected binary frame")
            self.reset(True)
            return
        generation, offset = struct.unpack(">II", frame[4:12])
        chunk = frame[12:]
        if generation != transfer["generation"] or offset != len(transfer["data"]) or \
                len(transfer["data"]) + len(chunk) > transfer["length"]:
            self.errors.append("invalid generation or offset")
            self.reset(True)
            return
        transfer["data"].extend(chunk)
        self.unacked_frames = 0
        if self.ack:
            self.reply("artwork.ack", generation=generation, nextOffset=len(transfer["data"]))


# -- pure helpers ---------------------------------------------------------------------


class HelperTests(unittest.TestCase):
    def test_session_features(self) -> None:
        parsed = parse_session_features({"features": ["now_playing_popup", "stats.v2"], "artworkSide": 220})
        self.assertEqual(parsed.features, frozenset({"now_playing_popup", "stats.v2"}))
        self.assertEqual(parsed.artwork_side, 220)
        self.assertTrue(parsed.popup)
        stock = parse_session_features({"capabilityVersion": 24})
        self.assertEqual((stock.features, stock.artwork_side, stock.popup), (frozenset(), None, False))
        messy = parse_session_features({"features": ["now_playing_popup", "", "UPPER", 5, "x" * 40, None],
                                        "artworkSide": True})
        self.assertEqual(messy.features, frozenset({"now_playing_popup"}))
        self.assertIsNone(messy.artwork_side)
        self.assertEqual(parse_session_features({"features": ["now_playing_popup"] * 17}).features, frozenset())
        self.assertEqual(parse_session_features({"features": "now_playing_popup"}).features, frozenset())
        for side in (63, 481, 220.0, "220"):
            self.assertIsNone(parse_session_features({"artworkSide": side}).artwork_side)

    def test_auth_accepted_with_features_passes_the_companion_contract(self) -> None:
        message = {"protocol": 4, "type": "auth.accepted", "capabilityVersion": 24,
                   "features": ["now_playing_popup"], "artworkSide": 220}
        self.assertTrue(PROTOCOL.validate(message, "panel_to_mac", "authenticating"))
        with tempfile.TemporaryDirectory() as directory:
            self.assertTrue(extended_protocol(Path(directory)).validate(message, "panel_to_mac", "authenticating"))
        for message_type, fields in (("artwork.ack", {"generation": 3, "nextOffset": 12288}),
                                     ("artwork.abort", {"generation": 3}), ("artwork.request", {"generation": 3})):
            self.assertTrue(PROTOCOL.validate({"protocol": 4, "type": message_type, **fields},
                                              "panel_to_mac", "connected"))

    def test_contract_chunk_size(self) -> None:
        self.assertEqual(contract_artwork_chunk_bytes(), 12288)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "contract.json"
            self.assertEqual(contract_artwork_chunk_bytes(path), 12288)  # missing file
            path.write_text(json.dumps({"protocol": {"artworkChunkBytes": True}}))
            self.assertEqual(contract_artwork_chunk_bytes(path), 12288)
            path.write_text(json.dumps({"protocol": {"artworkChunkBytes": 8192}}))
            self.assertEqual(contract_artwork_chunk_bytes(path), 8192)

    def test_clean_text_cuts_on_code_points(self) -> None:
        self.assertEqual(clean_text("é" * 200, 128), "é" * 64)
        self.assertEqual(clean_text("a" + "é" * 100, 128), "a" + "é" * 63)
        self.assertEqual(clean_text("€" * 50, 128), "€" * 42)  # 3 bytes each: 126
        self.assertEqual(clean_text("😀" * 40, 128), "😀" * 32)
        self.assertEqual(clean_text("ab" + "😀", 5), "ab")
        self.assertEqual(clean_text("  a\tb\n\x00c\x7f  d ", 64), "a b c d")
        self.assertEqual(clean_text("x\udc80y", 64), "x�y")
        self.assertEqual(clean_text("abc ", 3), "abc")
        for text in ("é" * 200, "😀" * 40, "a€😀" * 30):
            self.assertLessEqual(utf8_length(clean_text(text, 128)), 128)

    def test_up_next_entries(self) -> None:
        items = [QueueItem(uri=f"spotify:track:{index:022d}", uid=f"u{index}", title="é" * 200,
                           artist="😀" * 40, duration_ms=1e12 if index == 0 else None) for index in range(12)]
        entries = up_next_entries(items)
        self.assertEqual(len(entries), 10)
        self.assertEqual(entries[0]["title"], "é" * 64)
        self.assertEqual(entries[0]["artist"], "😀" * 32)
        self.assertEqual(entries[0]["durationMs"], 86_400_000)
        self.assertNotIn("durationMs", entries[1])
        self.assertEqual(len({entry["id"] for entry in entries}), 10)
        self.assertTrue(all(1 <= utf8_length(entry["id"]) <= 32 for entry in entries))
        duplicate = [items[0], items[0]]
        self.assertNotEqual(up_next_entries(duplicate)[0]["id"], up_next_entries(duplicate)[1]["id"])
        self.assertTrue(validate_extension_fields({"upNext": entries, "upNextTotal": 12}))

    def test_validate_extension_fields(self) -> None:
        good = {"id": "a", "title": "t", "artist": "a", "durationMs": 1}
        self.assertTrue(validate_extension_fields({"liked": True, "upNext": [good], "upNextTotal": 0}))
        bad = [
            {"liked": 1}, {"liked": None}, {"upNextTotal": -1}, {"upNextTotal": 100001}, {"upNextTotal": True},
            {"upNextTotal": 1.5}, {"upNext": [good] * 11}, {"upNext": "x"}, {"upNext": [{**good, "extra": 1}]},
            {"upNext": [{**good, "id": ""}]}, {"upNext": [{**good, "id": "x" * 33}]},
            {"upNext": [{**good, "title": "x" * 129}]}, {"upNext": [{**good, "artist": "a\x00b"}]},
            {"upNext": [{**good, "durationMs": -1}]}, {"upNext": [{**good, "durationMs": "1"}]},
            {"upNext": [{"id": "a", "title": "t"}]}, {"upNext": [None]},
        ]
        for fields in bad:
            with self.subTest(fields=fields):
                self.assertFalse(validate_extension_fields(fields))

    def test_position_interpolation(self) -> None:
        clock = FakeClock()
        state = make_state(position_ms=10_000, duration_ms=200_000, clock=clock)
        state = state.__class__(**{**state.__dict__, "sampled_at_ms": clock.wall - 250})
        self.assertEqual(current_position_ms(state, clock.now), 10_250)
        self.assertEqual(current_position_ms(state, clock.now + 2.0), 12_250)
        self.assertEqual(current_position_ms(state, clock.now + 1000.0), 200_000)  # clamped to the duration
        paused = make_state(position_ms=10_000, playing=False, clock=clock)
        self.assertEqual(current_position_ms(paused, clock.now + 5.0), 10_000)
        future = state.__class__(**{**state.__dict__, "sampled_at_ms": clock.wall + 60_000})
        self.assertEqual(current_position_ms(future, clock.now), 10_000)  # ignore a ts from the future


class BuildTests(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.extended = extended_protocol(Path(self.directory.name))
        self.clock = FakeClock()

    def build(self, state, queue=None, art=False, generation=7) -> dict:
        fields = build_now_playing(state, queue, generation, has_artwork=art, now=self.clock.now)
        valid_everywhere(self, self.extended, "now_playing", fields)
        return fields

    def test_unavailable_and_stopped(self) -> None:
        fields = self.build(None)
        self.assertEqual(fields, {
            "generation": 7, "applicationIdentifier": "spotify", "applicationName": "Spotify",
            "contentIdentifier": "", "title": "", "artist": "", "album": "", "state": "unavailable",
            "durationMs": 0, "positionMs": 0, "playbackRate": 0, "hasArtwork": False,
        })
        stopped = self.build(make_state(uri="", clock=self.clock))
        self.assertEqual(stopped["state"], "stopped")
        self.assertEqual(stopped["contentIdentifier"], "")

    def test_playing_track(self) -> None:
        fields = self.build(make_state(liked=True, position_ms=5000, clock=self.clock), art=True)
        self.assertEqual(fields["state"], "playing")
        self.assertEqual(fields["playbackRate"], 1)
        self.assertEqual(fields["contentIdentifier"], TRACK_A)
        self.assertEqual((fields["title"], fields["artist"], fields["album"]), ("Song A", "Artist A", "Album A"))
        self.assertEqual((fields["durationMs"], fields["positionMs"]), (200000, 5000))
        self.assertIs(fields["liked"], True)
        self.assertTrue(fields["hasArtwork"])
        self.assertNotIn("upNext", fields)
        paused = self.build(make_state(playing=False, liked=None, clock=self.clock))
        self.assertEqual((paused["state"], paused["playbackRate"]), ("paused", 0))
        self.assertNotIn("liked", paused)

    def test_podcasts_ads_and_local_files(self) -> None:
        episode = self.build(make_state(uri="spotify:episode:eeeeeeeeeeeeeeeeeeeeee", title="Episode 1",
                                        artist="Some Podcast", album="Some Podcast", media_type="episode",
                                        liked=True, clock=self.clock))
        self.assertEqual((episode["artist"], episode["album"]), ("Some Podcast", ""))
        self.assertNotIn("liked", episode)
        ad = self.build(make_state(uri="spotify:ad:000000000000000000000000", title="", artist="", album="",
                                   media_type="ad", liked=False, clock=self.clock))
        self.assertEqual(ad["title"], "Advertisement")
        self.assertNotIn("liked", ad)
        local = self.build(make_state(uri="spotify:local:Artist:Album:" + "T" * 400 + ":210", local=True,
                                      liked=False, clock=self.clock))
        self.assertNotIn("liked", local)
        self.assertEqual(utf8_length(local["contentIdentifier"]), 256)

    def test_up_next_only_for_the_current_track(self) -> None:
        state = make_state(clock=self.clock)
        fields = self.build(state, make_queue(TRACK_A, count=10, total=250))
        self.assertEqual(len(fields["upNext"]), 10)
        self.assertEqual(fields["upNextTotal"], 250)
        self.assertEqual(fields["upNext"][0]["title"], "Next 0")
        self.assertNotIn("upNext", self.build(state, make_queue(TRACK_B)))
        empty = self.build(state, make_queue(TRACK_A, count=0, total=0))
        self.assertEqual((empty["upNext"], empty["upNextTotal"]), ([], 0))

    def test_worst_case_fits_one_text_frame(self) -> None:
        quotes = '"\\' * 200
        state = make_state(title=quotes, artist=quotes, album="é" * 300, clock=self.clock)
        items = tuple(QueueItem(uri=f"spotify:track:{index:022d}", uid="u" * 200, title=quotes, artist=quotes,
                                duration_ms=1.0) for index in range(10))
        fields = self.build(state, SpotifyQueue(TRACK_A, items, 100000), art=True)
        self.assertEqual(len(fields["upNext"]), 10)
        self.assertLess(len(json.dumps(PROTOCOL.message("now_playing", **fields), ensure_ascii=False).encode()), 16384)


# -- album art --------------------------------------------------------------------------


class ArtworkProcessingTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.app = support.application()

    def test_centre_crop_scale_and_baseline_jpeg(self) -> None:
        image = QImage(300, 100, QImage.Format.Format_RGB32)
        painter = QPainter(image)
        painter.fillRect(0, 0, 100, 100, QColor(255, 0, 0))
        painter.fillRect(100, 0, 100, 100, QColor(0, 0, 255))
        painter.fillRect(200, 0, 100, 100, QColor(0, 255, 0))
        painter.end()
        artwork = process_artwork(image_bytes(image), 220, 262144)
        self.assertEqual(artwork.side, 220)
        self.assertEqual(artwork.sha256, hashlib.sha256(artwork.jpeg).hexdigest())
        self.assertEqual(artwork.jpeg[:2], b"\xff\xd8")
        self.assertEqual(artwork.jpeg[-2:], b"\xff\xd9")
        markers = jpeg_markers(artwork.jpeg)
        self.assertIn(0xC0, markers, "baseline SOF0")
        self.assertNotIn(0xC2, markers, "not progressive")
        decoded = QImage.fromData(artwork.jpeg, "JPEG")
        self.assertEqual((decoded.width(), decoded.height()), (220, 220))
        for x, y in ((5, 5), (110, 110), (214, 214), (5, 214)):
            colour = decoded.pixelColor(x, y)
            self.assertLess(colour.red(), 40)
            self.assertGreater(colour.blue(), 200)  # only the middle (blue) third survives

    def test_other_inputs(self) -> None:
        photo = noise_image(640, 1)
        self.assertEqual(process_artwork(encode_jpeg(photo, 90), 220, 262144).side, 220)
        if b"webp" in {bytes(item) for item in QImageReader.supportedImageFormats()}:
            self.assertEqual(process_artwork(image_bytes(photo, "WEBP"), 300, 262144).side, 300)
        transparent = QImage(64, 64, QImage.Format.Format_ARGB32)
        transparent.fill(QColor(255, 255, 255, 0))
        artwork = process_artwork(image_bytes(transparent), 64, 262144)
        colour = QImage.fromData(artwork.jpeg, "JPEG").pixelColor(32, 32)
        self.assertLess(colour.red() + colour.green() + colour.blue(), 30)  # composited on black

    def test_quality_steps_down_to_fit(self) -> None:
        data = image_bytes(noise_image(480, 2))
        full = process_artwork(data, 480, 262144)
        small = process_artwork(data, 480, len(full.jpeg) // 2)
        self.assertLessEqual(len(small.jpeg), len(full.jpeg) // 2)
        with self.assertRaises(ArtworkError):
            process_artwork(data, 480, 100)

    def test_full_screen_cover_for_the_sheet(self) -> None:
        """The display's sheet shows the cover 480 x 480: the busiest picture must
        still fit the transfer limit as a baseline JPEG, and a wide picture is
        cropped to its middle."""
        busy = noise_image(480, 7)  # pure noise, not scaled: the worst case for JPEG
        artwork = process_artwork(image_bytes(busy), 480, 262144)
        self.assertEqual(artwork.side, 480)
        # Even this fits at the first quality step (about 175 KB), so real
        # covers are never degraded to fit; the steps below it stay as a guard.
        self.assertLessEqual(len(artwork.jpeg), 262144)
        self.assertEqual(artwork.jpeg, encode_jpeg(busy, 85))
        markers = jpeg_markers(artwork.jpeg)
        self.assertIn(0xC0, markers, "baseline SOF0")
        self.assertNotIn(0xC2, markers, "not progressive")
        decoded = QImage.fromData(artwork.jpeg, "JPEG")
        self.assertEqual((decoded.width(), decoded.height()), (480, 480))
        # A tighter limit makes it step down and still fit.
        tight = process_artwork(image_bytes(busy), 480, 131072)
        self.assertLessEqual(len(tight.jpeg), 131072)
        self.assertLess(len(tight.jpeg), len(artwork.jpeg))

        wide = QImage(960, 320, QImage.Format.Format_RGB32)
        painter = QPainter(wide)
        painter.fillRect(0, 0, 320, 320, QColor(255, 0, 0))
        painter.fillRect(320, 0, 320, 320, QColor(0, 0, 255))
        painter.fillRect(640, 0, 320, 320, QColor(0, 255, 0))
        painter.end()
        cropped = QImage.fromData(process_artwork(image_bytes(wide), 480, 262144).jpeg, "JPEG")
        self.assertEqual((cropped.width(), cropped.height()), (480, 480))
        for x, y in ((6, 6), (240, 240), (473, 473), (6, 473)):
            colour = cropped.pixelColor(x, y)
            self.assertLess(colour.red(), 40)
            self.assertGreater(colour.blue(), 200)

    def test_refusals(self) -> None:
        good = image_bytes(noise_image(64, 3))
        cases = {
            "empty": b"",
            "garbage": b"hello world" * 10,
            "gif": b"GIF89a" + b"\x00" * 100,
            "bmp": image_bytes(noise_image(64, 3), "BMP"),
            "svg": b"<svg xmlns='http://www.w3.org/2000/svg'/>",
            "too big": b"\xff\xd8\xff" + b"\x00" * (2 * 1024 * 1024),
            "huge dimensions": png_header_only(9000, 9000),
            "truncated png": good[:40],
        }
        for name, data in cases.items():
            with self.subTest(name):
                with self.assertRaises(ArtworkError):
                    process_artwork(data, 220, 262144)
        for side in (63, 481):
            with self.assertRaises(ArtworkError):
                process_artwork(good, side, 262144)

    def test_url_allowlist(self) -> None:
        self.assertTrue(artwork_url_allowed(COVER_A))
        self.assertTrue(artwork_url_allowed("https://i.scdn.co:443/image/x"))
        for url in ("http://i.scdn.co/image/x", "https://i.scdn.co.evil.example/image/x",
                    "https://evil.example/i.scdn.co/image/x", "https://user@i.scdn.co/image/x",
                    "https://user:pw@i.scdn.co/image/x", "https://i.scdn.co:8443/image/x", "https://i.scdn.co/",
                    "https://i.scdn.co", "https://i.scdn.co/a b", "https://i.scdn.co/é", "spotify:image:abc",
                    "https://i.scdn.co/" + "a" * 3000, "https://i.scdn.co:99999/x", "//i.scdn.co/x", None, 5, ""):
            with self.subTest(url=url):
                self.assertFalse(artwork_url_allowed(url))


class _Handler(BaseHTTPRequestHandler):
    jpeg = b""

    def log_message(self, *args) -> None:
        pass

    def handle_one_request(self) -> None:
        try:
            super().handle_one_request()
        except (BrokenPipeError, ConnectionResetError):
            pass

    def send_body(self, body: bytes, content_type: str = "image/jpeg", status: int = 200) -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self) -> None:
        port = self.server.server_address[1]
        if self.path == "/ok.jpg":
            self.send_body(self.jpeg)
        elif self.path == "/redirect-same":
            self.send_response(302)
            self.send_header("Location", "/ok.jpg")
            self.send_header("Content-Length", "0")
            self.end_headers()
        elif self.path == "/redirect-other":
            self.send_response(302)
            self.send_header("Location", f"http://localhost:{port}/ok.jpg")
            self.send_header("Content-Length", "0")
            self.end_headers()
        elif self.path == "/big":
            self.send_response(200)
            self.send_header("Content-Type", "image/jpeg")
            self.send_header("Content-Length", str(3 * 1024 * 1024))
            self.end_headers()
            self.wfile.write(b"\xff\xd8\xff" + b"\x00" * 65536)
        elif self.path == "/stream":
            self.send_response(200)
            self.send_header("Content-Type", "image/jpeg")
            self.send_header("Connection", "close")
            self.end_headers()
            for _ in range(48):
                self.wfile.write(b"\x00" * 65536)
        elif self.path == "/slow":
            for _ in range(30):
                time.sleep(0.05)
            self.send_body(self.jpeg)
        elif self.path == "/text":
            self.send_body(b"<html>not an image</html>", "text/html")
        else:
            self.send_body(b"missing", "text/plain", 404)


class FetcherTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.app = support.application()
        _Handler.jpeg = encode_jpeg(noise_image(640, 4), 85)
        cls.server = ThreadingHTTPServer(("127.0.0.1", 0), _Handler)
        cls.server.daemon_threads = True
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()
        cls.port = cls.server.server_address[1]

    @classmethod
    def tearDownClass(cls) -> None:
        cls.server.shutdown()
        cls.server.server_close()

    def setUp(self) -> None:
        self.logs: list[str] = []
        self.fetcher = ArtworkFetcher(allowed_scheme="http", allowed_host="127.0.0.1", allowed_port=self.port,
                                      timeout_ms=1000, logger=self.logs.append)
        self.addCleanup(self.fetcher.deleteLater)
        self.results: list[FetchResult] = []
        self.fetcher.finished.connect(self.results.append)

    def fetch(self, path: str) -> FetchResult:
        count = len(self.results)
        token = self.fetcher.fetch(f"http://127.0.0.1:{self.port}{path}", 220, 262144)
        self.assertIsNotNone(token)
        self.assertTrue(support.wait_until(lambda: len(self.results) > count, timeout=6.0))
        self.assertEqual(self.results[-1].token, token)
        return self.results[-1]

    def test_download_and_process(self) -> None:
        result = self.fetch("/ok.jpg")
        self.assertEqual(result.error, "")
        self.assertEqual(result.artwork.side, 220)
        self.assertEqual(QImage.fromData(result.artwork.jpeg, "JPEG").width(), 220)
        self.assertIsNotNone(self.fetch("/redirect-same").artwork)

    def test_failures(self) -> None:
        for path, expected in (("/redirect-other", ""), ("/big", "2 MB"), ("/stream", "2 MB"),
                               ("/slow", "timed out"), ("/missing", "404"), ("/text", "not a JPEG")):
            with self.subTest(path=path):
                self.results.clear()
                result = self.fetch(path)
                self.assertIsNone(result.artwork)
                self.assertIn(expected, result.error)

    def test_refused_url_and_newest_wins(self) -> None:
        self.assertIsNone(self.fetcher.fetch("https://evil.example/x.jpg", 220, 262144))
        self.assertIsNone(self.fetcher.fetch(f"http://localhost:{self.port}/ok.jpg", 220, 262144))
        first = self.fetcher.fetch(f"http://127.0.0.1:{self.port}/slow", 220, 262144)
        second = self.fetcher.fetch(f"http://127.0.0.1:{self.port}/ok.jpg", 220, 262144)
        self.assertTrue(support.wait_until(lambda: self.results, timeout=6.0))
        support.spin(0.2)
        self.assertEqual([result.token for result in self.results], [second])
        self.assertNotEqual(first, second)


# -- the service --------------------------------------------------------------------------


class ServiceTestCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.app = support.application()
        cls.contract_directory = tempfile.TemporaryDirectory()
        cls.extended = extended_protocol(Path(cls.contract_directory.name))

    @classmethod
    def tearDownClass(cls) -> None:
        cls.contract_directory.cleanup()

    def setUp(self) -> None:
        self.clock = FakeClock()
        self.bridge = FakeBridge()
        self.sink = OrderedSink()
        self.fetcher = FakeFetcher()
        self.logs: list[str] = []
        self.service = self.make_service()

    def tearDown(self) -> None:
        self.service.end_session()
        self.service.deleteLater()
        support.spin(0.01)

    def make_service(self, **kwargs) -> NowPlayingService:
        options = dict(fetcher=self.fetcher, monotonic=self.clock.monotonic, logger=self.logs.append,
                       resync_interval_ms=60_000, artwork_timeout_ms=60_000)
        options.update(kwargs)
        return NowPlayingService(self.bridge, self.sink.send_message, self.sink.send_binary, **options)

    def flush(self) -> None:
        support.spin(0.01)

    def start(self, side: int | None = 220) -> None:
        self.service.start_session([FEATURE], side, 262144)
        self.flush()

    def push(self, state=None, queue=None) -> None:
        if state is not None:
            self.bridge.push_state(state)
        if queue is not None:
            self.bridge.push_queue(queue)
        self.flush()

    def now_playing(self) -> list[dict]:
        return self.sink.of_type("now_playing")


class GenerationTests(ServiceTestCase):
    def test_disabled_without_the_feature(self) -> None:
        self.service.start_session(["something_else"], 220, 262144)
        self.push(make_state(clock=self.clock))
        self.assertEqual(self.sink.messages, [])
        self.assertFalse(self.service.enabled)
        self.service.end_session()
        self.service.start_session([], None, None)
        self.push(make_state(uri=TRACK_B, clock=self.clock))
        self.assertEqual(self.sink.messages, [])

    def test_generation_follows_the_uri(self) -> None:
        self.start()
        self.assertEqual(self.now_playing()[-1]["state"], "unavailable")
        self.assertEqual(self.now_playing()[-1]["generation"], 1)
        self.push(make_state(clock=self.clock))
        self.assertEqual(self.now_playing()[-1]["generation"], 2)
        self.assertEqual(self.now_playing()[-1]["state"], "playing")
        sent = len(self.now_playing())
        # Same song, position moving as expected: nothing new to send.
        self.clock.advance(3)
        self.push(make_state(position_ms=4000, clock=self.clock))
        self.assertEqual(len(self.now_playing()), sent)
        # Pause, seek and like all keep the generation.
        self.push(make_state(position_ms=4000, playing=False, clock=self.clock))
        self.assertEqual(self.now_playing()[-1]["state"], "paused")
        self.push(make_state(position_ms=60_000, playing=False, clock=self.clock))
        self.assertEqual(self.now_playing()[-1]["positionMs"], 60_000)
        self.push(make_state(position_ms=60_000, playing=False, liked=True, clock=self.clock))
        self.assertIs(self.now_playing()[-1]["liked"], True)
        self.assertEqual({fields["generation"] for fields in self.now_playing()[1:]}, {2})
        self.push(make_state(uri=TRACK_B, clock=self.clock))
        self.assertEqual(self.now_playing()[-1]["generation"], 3)
        self.push(None)
        self.bridge.push_state(None)
        self.flush()
        self.assertEqual(self.now_playing()[-1]["state"], "unavailable")
        self.assertEqual(self.now_playing()[-1]["generation"], 4)
        self.assertEqual(sum(1 for fields in self.now_playing() if fields["generation"] == 4), 1)
        self.push(make_state(uri="", clock=self.clock))
        self.assertEqual((self.now_playing()[-1]["state"], self.now_playing()[-1]["generation"]), ("stopped", 5))

    def test_seek_detection(self) -> None:
        self.start()
        self.push(make_state(position_ms=10_000, clock=self.clock))
        sent = len(self.now_playing())
        self.clock.advance(1)
        self.push(make_state(position_ms=11_900, clock=self.clock))  # 900 ms off: not a seek
        self.assertEqual(len(self.now_playing()), sent)
        self.push(make_state(position_ms=50_000, clock=self.clock))
        self.assertEqual(len(self.now_playing()), sent + 1)

    def test_last_five_generations_are_kept(self) -> None:
        self.start()
        for index in range(7):
            self.push(make_state(uri=f"spotify:track:{index:022d}", clock=self.clock))
        self.assertEqual(self.service.generations(), [4, 5, 6, 7, 8])
        self.assertEqual(self.service.record(8).uri, "spotify:track:0000000000000000000006")
        self.assertIsNone(self.service.record(3))

    def test_generations_survive_a_reconnect(self) -> None:
        self.start()
        self.push(make_state(clock=self.clock))
        generation = self.service.generation
        self.service.end_session()
        self.sink.clear()
        requests = self.bridge.requests
        self.start()
        self.assertEqual(self.now_playing()[-1]["generation"], generation)
        self.assertEqual(self.bridge.requests, requests + 1)

    def test_state_and_queue_in_one_pass_send_one_message(self) -> None:
        self.start()
        self.sink.clear()
        self.bridge.push_state(make_state(clock=self.clock))
        self.bridge.push_queue(make_queue(TRACK_A, count=3))
        self.flush()
        self.assertEqual(len(self.now_playing()), 1)
        self.assertEqual(len(self.now_playing()[0]["upNext"]), 3)

    def test_queue_follows_its_track(self) -> None:
        self.start()
        self.push(make_state(clock=self.clock), make_queue(TRACK_A, count=2, total=40))
        self.assertEqual(self.now_playing()[-1]["upNextTotal"], 40)
        self.push(make_state(uri=TRACK_B, clock=self.clock))
        self.assertNotIn("upNext", self.now_playing()[-1])  # the old queue belongs to TRACK_A
        self.push(queue=make_queue(TRACK_B, count=1))
        self.assertEqual(len(self.now_playing()[-1]["upNext"]), 1)

    def test_resync_while_playing_only(self) -> None:
        service = self.make_service(resync_interval_ms=40)
        service.start_session([FEATURE], 220, 262144)
        self.bridge.push_state(make_state(clock=self.clock))
        self.flush()
        count = len(self.now_playing())
        self.assertTrue(support.wait_until(lambda: len(self.now_playing()) >= count + 2, timeout=2.0))
        self.assertEqual(self.now_playing()[-1]["generation"], service.generation)
        self.bridge.push_state(make_state(playing=False, clock=self.clock))
        self.flush()
        count = len(self.now_playing())
        support.spin(0.2)
        self.assertEqual(len(self.now_playing()), count)
        service.end_session()
        service.deleteLater()

    def test_messages_validate_and_large_queues_are_fitted(self) -> None:
        service = self.make_service(maximum_text_bytes=2000)
        service.start_session([FEATURE], 220, 262144)
        items = tuple(QueueItem(uri=f"spotify:track:{index:022d}", uid=f"u{index}", title="t" * 128,
                                artist="a" * 128, duration_ms=1.0) for index in range(10))
        self.bridge.push_state(make_state(clock=self.clock))
        self.bridge.push_queue(SpotifyQueue(TRACK_A, items, 10))
        self.flush()
        fields = self.now_playing()[-1]
        self.assertLess(len(fields["upNext"]), 10)
        self.assertLessEqual(len(json.dumps(PROTOCOL.message("now_playing", **fields), ensure_ascii=False,
                                            separators=(",", ":")).encode()), 2000)
        self.assertEqual(len(service.record(service.generation).up_next), len(fields["upNext"]))
        valid_everywhere(self, self.extended, "now_playing", fields)
        service.end_session()
        service.deleteLater()

    def test_send_failures_are_contained(self) -> None:
        def broken(message_type: str, fields: dict) -> bool:
            raise RuntimeError("socket gone")

        service = NowPlayingService(self.bridge, broken, self.sink.send_binary, fetcher=self.fetcher,
                                    logger=self.logs.append)
        service.start_session([FEATURE], 220, 262144)
        self.bridge.push_state(make_state(clock=self.clock))
        self.flush()
        self.assertTrue(any("could not send now_playing" in line for line in self.logs))
        service.end_session()
        service.deleteLater()


class ActionTests(ServiceTestCase):
    def invoke(self, action_id: str) -> list[tuple[str, str]]:
        results: list[tuple[str, str]] = []
        handled = self.service.invoke_action(action_id, lambda status, detail: results.append((status, detail)))
        self.assertTrue(handled)
        return results

    def answer(self, ok: bool = True, error: str = "") -> None:
        self.bridge.commands[-1][2](ok, error)

    def test_not_ours(self) -> None:
        called = []
        for action_id in ("linux.media.next", "shortcut.control+t", "", "spotify"):
            self.assertFalse(self.service.invoke_action(action_id, lambda *args: called.append(args)))
        self.assertEqual(called, [])

    def test_transport(self) -> None:
        for name in ("play_pause", "next", "previous"):
            self.assertEqual(self.invoke(f"spotify.{name}")[0][0], "performed")
        self.assertEqual(self.bridge.transports, ["play_pause", "next", "previous"])

    def test_like_uses_the_song_the_user_saw(self) -> None:
        self.start()
        self.push(make_state(clock=self.clock))
        seen = self.service.generation
        self.push(make_state(uri=TRACK_B, clock=self.clock))
        results = self.invoke(f"spotify.like.{seen}")
        action, fields, _ = self.bridge.commands[-1]
        self.assertEqual((action, fields), ("like", {"uri": TRACK_A}))
        self.answer(True)
        self.assertEqual(results[0][0], "performed")
        results = self.invoke(f"spotify.unlike.{self.service.generation}")
        self.assertEqual(self.bridge.commands[-1][:2], ("unlike", {"uri": TRACK_B}))
        self.answer(False, "stale_uri")
        self.assertEqual(results[0][0], "not_found")

    def test_like_refusals(self) -> None:
        self.start()
        for index in range(7):
            self.push(make_state(uri=f"spotify:track:{index:022d}", clock=self.clock))
        self.assertEqual(self.invoke("spotify.like.2")[0][0], "not_found")  # evicted
        self.assertEqual(self.invoke("spotify.like.4294967295")[0][0], "not_found")
        self.push(make_state(uri="spotify:episode:eeeeeeeeeeeeeeeeeeeeee", media_type="episode", clock=self.clock))
        self.assertEqual(self.invoke(f"spotify.like.{self.service.generation}")[0][0], "not_allowed")
        self.push(make_state(uri="spotify:local:a:b:c:1", local=True, clock=self.clock))
        self.assertEqual(self.invoke(f"spotify.like.{self.service.generation}")[0][0], "not_allowed")
        self.push(make_state(uri=TRACK_A, clock=self.clock))
        self.bridge.connected = False
        self.assertEqual(self.invoke(f"spotify.like.{self.service.generation}")[0][0], "not_found")
        self.assertEqual(self.bridge.commands, [])

    def test_queue_rows(self) -> None:
        self.start()
        self.push(make_state(clock=self.clock), make_queue(TRACK_A, count=3))
        generation = self.service.generation
        results = self.invoke(f"spotify.queue.{generation}.1")
        action, fields, _ = self.bridge.commands[-1]
        self.assertEqual(action, "play_queue_item")
        self.assertEqual(fields, {"item_uri": "spotify:track:0000000000000000000001", "uid": "uid-1", "index": 1})
        self.answer(True)
        self.assertEqual(results[0][0], "performed")
        self.assertEqual(self.invoke(f"spotify.queue.{generation}.3")[0][0], "not_found")
        self.assertEqual(self.invoke(f"spotify.queue.{generation}.10")[0][0], "not_found")
        self.push(make_state(uri=TRACK_B, clock=self.clock))
        self.assertEqual(self.invoke(f"spotify.queue.{generation}.0")[0][0], "not_found")  # song changed
        self.assertEqual(len(self.bridge.commands), 1)

    def test_seek(self) -> None:
        self.start()
        self.push(make_state(duration_ms=200_000, clock=self.clock))
        generation = self.service.generation
        results = self.invoke(f"spotify.seek.{generation}.150000")
        action, fields, _ = self.bridge.commands[-1]
        self.assertEqual((action, fields), ("seek", {"position_ms": 150000}))
        self.assertEqual(results, [])  # answered when the extension answers
        self.answer(True)
        self.assertEqual(results[0][0], "performed")
        # The start and the very end of the song are positions too.
        for position in (0, 200_000):
            self.invoke(f"spotify.seek.{generation}.{position}")
            self.assertEqual(self.bridge.commands[-1][:2], ("seek", {"position_ms": position}))
        self.assertEqual(len(self.bridge.commands), 3)
        # Past the end, for another song, or with nothing to seek in: refused here.
        self.assertEqual(self.invoke(f"spotify.seek.{generation}.200001")[0][0], "not_allowed")
        self.assertEqual(self.invoke(f"spotify.seek.{generation + 1}.1000")[0][0], "not_found")
        self.push(make_state(uri=TRACK_B, duration_ms=180_000, clock=self.clock))
        self.assertEqual(self.invoke(f"spotify.seek.{generation}.1000")[0][0], "not_found")  # song changed
        self.push(make_state(uri=TRACK_A, duration_ms=0, clock=self.clock))
        self.assertEqual(self.invoke(f"spotify.seek.{self.service.generation}.0")[0][0], "not_found")
        self.assertEqual(len(self.bridge.commands), 3)
        # The extension's refusals and silence reach the display.
        self.push(make_state(uri=TRACK_B, duration_ms=180_000, clock=self.clock))
        results = self.invoke(f"spotify.seek.{self.service.generation}.90000")
        self.answer(False, "unknown_action")  # an extension from before "seek"
        self.assertEqual(results[0][0], "not_allowed")
        results = self.invoke(f"spotify.seek.{self.service.generation}.90000")
        self.answer(False, "timeout")
        self.assertEqual(results[0][0], "failed")
        self.bridge.connected = False
        self.assertEqual(self.invoke(f"spotify.seek.{self.service.generation}.90000")[0][0], "not_found")
        self.assertEqual(len(self.bridge.commands), 5)

    def test_malformed_ids(self) -> None:
        for action_id in ("spotify.", "spotify.play", "spotify.like", "spotify.like.0", "spotify.like.01",
                          "spotify.like.x", "spotify.like.12345678901", "spotify.queue.1", "spotify.queue.1.01",
                          "spotify.queue.0.1", "spotify.queue.1.100", "spotify.next.1", "spotify.like.1.2",
                          "spotify.NEXT", "spotify.next\n", "spotify.seek", "spotify.seek.1", "spotify.seek.0.5",
                          "spotify.seek.1.-5", "spotify.seek.1.05", "spotify.seek.1.1.5", "spotify.seek.1.123456789",
                          "spotify.seek.1.1.2", "spotify.seek.x.1", "spotify.seek.1.1e3"):
            with self.subTest(action_id=action_id):
                self.assertEqual(self.invoke(action_id)[0][0], "not_allowed")

    def test_done_runs_once(self) -> None:
        self.start()
        self.push(make_state(clock=self.clock))
        results = self.invoke(f"spotify.like.{self.service.generation}")
        self.answer(True)
        self.answer(False, "timeout")
        self.assertEqual(len(results), 1)


class ArtworkFlowTests(ServiceTestCase):
    @classmethod
    def setUpClass(cls) -> None:
        super().setUpClass()
        cls.art_a = noise_artwork(10)
        cls.art_b = noise_artwork(11)

    def start_with_art(self, ack: bool = True) -> FakePanel:
        panel = FakePanel(self.service, self.sink, ack=ack)
        self.start()
        self.push(make_state(image_url=COVER_A, clock=self.clock))
        self.assertEqual(self.fetcher.requests[-1][1:], (COVER_A, 220, 262144))
        return panel

    def test_exact_transfer(self) -> None:
        self.assertGreater(len(self.art_a.jpeg), 2 * 12288, "the test needs a multi-chunk image")
        panel = self.start_with_art()
        self.fetcher.complete(self.art_a)
        self.flush()
        panel.run()
        generation = self.service.generation
        self.assertEqual(panel.errors, [])
        self.assertEqual(panel.delivered, [(generation, self.art_a.jpeg)])
        announced = [fields for fields in panel.now_playing if fields.get("artworkSHA256")]
        self.assertEqual(announced[-1]["artworkSHA256"], self.art_a.sha256)
        self.assertTrue(announced[-1]["hasArtwork"])
        begin = self.sink.of_type("artwork.begin")
        self.assertEqual(begin, [{"generation": generation, "byteLength": len(self.art_a.jpeg),
                                  "sha256": self.art_a.sha256, "mimeType": "image/jpeg"}])
        offset = 0
        for frame in self.sink.frames:
            self.assertEqual(frame[:4], ARTWORK_MAGIC)
            self.assertEqual(struct.unpack(">II", frame[4:12]), (generation, offset))
            self.assertLessEqual(len(frame), 12 + 12288)
            self.assertEqual(frame[12:], self.art_a.jpeg[offset:offset + len(frame) - 12])
            offset += len(frame) - 12
        self.assertEqual(offset, len(self.art_a.jpeg))
        self.assertEqual(len(self.sink.frames), -(-len(self.art_a.jpeg) // 12288))
        # artwork.end comes only after the last chunk was acknowledged.
        kinds = [event[1] if event[0] == "json" else "binary" for event in self.sink.events]
        self.assertEqual(kinds[-2:], ["binary", "artwork.end"])
        self.assertEqual(self.sink.of_type("artwork.end"), [{"generation": generation}])
        self.assertIsNone(self.service.slot.owner)
        for message_type, fields in self.sink.messages:
            valid_everywhere(self, self.extended, message_type, fields)

    def test_stop_and_wait(self) -> None:
        self.start_with_art(ack=False)
        self.fetcher.complete(self.art_a)
        self.flush()
        generation = self.service.generation
        self.assertEqual(self.sink.frames, [])  # nothing before artwork.ack
        self.service.handle_panel_message({"type": "artwork.ack", "generation": generation, "nextOffset": 0})
        self.assertEqual(len(self.sink.frames), 1)
        for stale in ({"generation": generation, "nextOffset": 0}, {"generation": generation + 1, "nextOffset": 12288},
                      {"generation": generation, "nextOffset": 24576}):
            self.service.handle_panel_message({"type": "artwork.ack", **stale})
        self.assertEqual(len(self.sink.frames), 1)
        self.service.handle_panel_message({"type": "artwork.ack", "generation": generation, "nextOffset": 12288})
        self.assertEqual(len(self.sink.frames), 2)

    def test_art_arrives_after_the_song_starts(self) -> None:
        panel = self.start_with_art()
        panel.run()
        self.assertFalse(panel.now_playing[-1]["hasArtwork"])
        self.fetcher.complete(self.art_a)
        self.flush()
        panel.run()
        self.assertEqual(panel.delivered, [(self.service.generation, self.art_a.jpeg)])

    def test_new_song_aborts_the_old_transfer(self) -> None:
        panel = self.start_with_art(ack=False)
        self.fetcher.complete(self.art_a)
        self.flush()
        old = self.service.generation
        self.service.handle_panel_message({"type": "artwork.ack", "generation": old, "nextOffset": 0})
        self.push(make_state(uri=TRACK_B, image_url=COVER_B, clock=self.clock))
        self.assertEqual(self.sink.of_type("artwork.abort"), [{"generation": old}])
        types = self.sink.types()
        self.assertLess(types.index("artwork.abort"), len(types) - 1 - types[::-1].index("now_playing"))
        self.fetcher.complete(self.art_a, index=0)  # a late result for the old song is ignored
        self.flush()
        self.fetcher.complete(self.art_b)
        self.flush()
        panel.ack = True
        panel.run()
        self.service.handle_panel_message({"type": "artwork.ack", "generation": self.service.generation,
                                           "nextOffset": 0})
        panel.run()
        self.assertEqual(panel.delivered, [(self.service.generation, self.art_b.jpeg)])

    def test_cached_art_is_reused_for_the_next_song_of_an_album(self) -> None:
        panel = self.start_with_art()
        self.fetcher.complete(self.art_a)
        self.flush()
        panel.run()
        requests = len(self.fetcher.requests)
        self.push(make_state(uri=TRACK_B, image_url=COVER_A, clock=self.clock))
        panel.run()
        self.assertEqual(len(self.fetcher.requests), requests)
        self.assertEqual([generation for generation, _ in panel.delivered], [2, 3])

    def test_panel_abort_allows_one_automatic_resend(self) -> None:
        panel = self.start_with_art(ack=False)
        self.fetcher.complete(self.art_a)
        self.flush()
        generation = self.service.generation
        self.service.handle_panel_message({"type": "artwork.abort", "generation": generation})
        self.assertIsNone(self.service.slot.owner)
        self.service.publish(forced=True)
        self.assertEqual(len(self.sink.of_type("artwork.begin")), 2)
        self.service.handle_panel_message({"type": "artwork.abort", "generation": generation})
        self.service.publish(forced=True)
        self.assertEqual(len(self.sink.of_type("artwork.begin")), 2)
        self.service.handle_panel_message({"type": "artwork.request", "generation": generation})
        self.flush()
        self.assertEqual(len(self.sink.of_type("artwork.begin")), 3)
        self.service.handle_panel_message({"type": "artwork.request", "generation": generation + 5})
        self.flush()
        self.assertEqual(len(self.sink.of_type("artwork.begin")), 3)
        panel.ack = True
        self.service.handle_panel_message({"type": "artwork.ack", "generation": generation, "nextOffset": 0})
        panel.cursor = len(self.sink.events) - 1
        panel.transfer = {"generation": generation, "length": len(self.art_a.jpeg), "sha256": self.art_a.sha256,
                          "data": bytearray()}
        panel.generation, panel.follows = generation, True
        panel.run()
        self.assertEqual(panel.delivered, [(generation, self.art_a.jpeg)])

    def test_request_refetches_failed_art(self) -> None:
        self.start_with_art()
        self.fetcher.complete(None, "the download failed")
        self.flush()
        requests = len(self.fetcher.requests)
        generation = self.service.generation
        self.service.handle_panel_message({"type": "artwork.request", "generation": generation})
        self.assertEqual(len(self.fetcher.requests), requests)  # failed moments ago
        self.clock.advance(11)
        self.service.handle_panel_message({"type": "artwork.request", "generation": generation})
        self.assertEqual(len(self.fetcher.requests), requests + 1)

    def test_timeout_aborts_and_frees_the_slot(self) -> None:
        service = self.make_service(artwork_timeout_ms=60)
        service.start_session([FEATURE], 220, 262144)
        self.bridge.push_state(make_state(image_url=COVER_A, clock=self.clock))
        self.flush()
        self.fetcher.complete(self.art_a)
        self.flush()
        self.assertEqual(service.slot.owner, BinaryTransferSlot.ARTWORK)
        self.assertTrue(support.wait_until(lambda: self.sink.of_type("artwork.abort"), timeout=2.0))
        self.assertIsNone(service.slot.owner)
        self.assertTrue(any("stopped acknowledging" in line for line in self.logs))
        service.end_session()
        service.deleteLater()

    def test_end_session_forgets_the_transfer(self) -> None:
        self.start_with_art(ack=False)
        self.fetcher.complete(self.art_a)
        self.flush()
        generation = self.service.generation
        self.service.end_session()
        self.assertIsNone(self.service.slot.owner)
        self.sink.clear()
        self.service.handle_panel_message({"type": "artwork.ack", "generation": generation, "nextOffset": 0})
        self.assertEqual((self.sink.messages, self.sink.frames), ([], []))

    def test_binary_send_failure_drops_the_transfer(self) -> None:
        self.start_with_art(ack=False)
        self.fetcher.complete(self.art_a)
        self.flush()
        self.sink.binary_accept = False
        self.service.handle_panel_message({"type": "artwork.ack", "generation": self.service.generation,
                                           "nextOffset": 0})
        self.assertIsNone(self.service.slot.owner)
        self.assertFalse(self.service.artwork.in_flight)


class SlotSharingTests(ServiceTestCase):
    @classmethod
    def setUpClass(cls) -> None:
        super().setUpClass()
        cls.art = noise_artwork(20)

    def test_art_waits_for_an_icon_transfer(self) -> None:
        slot = self.service.slot
        self.assertTrue(slot.try_acquire(BinaryTransferSlot.ICON))
        self.start()
        self.push(make_state(image_url=COVER_A, clock=self.clock))
        self.fetcher.complete(self.art)
        self.flush()
        self.assertEqual(self.sink.of_type("artwork.begin"), [])
        self.assertEqual(self.service.artwork.deferred_generation, self.service.generation)
        slot.release(BinaryTransferSlot.ICON)
        self.assertEqual(len(self.sink.of_type("artwork.begin")), 1)
        self.assertEqual(slot.owner, BinaryTransferSlot.ARTWORK)

    def test_icon_request_pre_empts_art_which_restarts_later(self) -> None:
        slot = self.service.slot
        self.start()
        self.push(make_state(image_url=COVER_A, clock=self.clock))
        self.fetcher.complete(self.art)
        self.flush()
        generation = self.service.generation
        self.service.handle_panel_message({"type": "artwork.ack", "generation": generation, "nextOffset": 0})
        self.assertEqual(len(self.sink.frames), 1)
        self.service.artwork.yield_to_icons()
        self.assertEqual(self.sink.of_type("artwork.abort"), [{"generation": generation}])
        self.assertIsNone(slot.owner)
        self.assertTrue(slot.try_acquire(BinaryTransferSlot.ICON))  # the client starts the icon
        self.assertEqual(len(self.sink.of_type("artwork.begin")), 1)
        slot.release(BinaryTransferSlot.ICON)
        self.assertEqual(len(self.sink.of_type("artwork.begin")), 2)
        self.service.handle_panel_message({"type": "artwork.ack", "generation": generation, "nextOffset": 0})
        self.assertEqual(struct.unpack(">II", self.sink.frames[-1][4:12]), (generation, 0))

    def test_icons_go_first_when_the_slot_frees(self) -> None:
        slot = self.service.slot
        queued_icons = ["firefox"]
        started: list[str] = []

        def next_icon() -> None:
            if queued_icons and slot.try_acquire(BinaryTransferSlot.ICON):
                started.append(queued_icons.pop(0))

        slot.add_waiter(0, next_icon)
        self.assertTrue(slot.try_acquire(BinaryTransferSlot.ICON))
        self.start()
        self.push(make_state(image_url=COVER_A, clock=self.clock))
        self.fetcher.complete(self.art)
        self.flush()
        slot.release(BinaryTransferSlot.ICON)
        self.assertEqual(started, ["firefox"])
        self.assertEqual(self.sink.of_type("artwork.begin"), [])
        slot.release(BinaryTransferSlot.ICON)
        self.assertEqual(len(self.sink.of_type("artwork.begin")), 1)

    def test_icons_pending_callback_defers_art(self) -> None:
        pending = [True]
        service = self.make_service(icons_pending=lambda: pending[0])
        service.start_session([FEATURE], 220, 262144)
        self.bridge.push_state(make_state(image_url=COVER_A, clock=self.clock))
        self.flush()
        self.fetcher.complete(self.art)
        self.flush()
        self.assertEqual(self.sink.of_type("artwork.begin"), [])
        pending[0] = False
        service.slot.wake()
        self.assertEqual(len(self.sink.of_type("artwork.begin")), 1)
        service.end_session()
        service.deleteLater()

    def test_slot_rules(self) -> None:
        slot = BinaryTransferSlot()
        calls: list[str] = []
        slot.add_waiter(1, lambda: calls.append("art"))
        slot.add_waiter(0, lambda: calls.append("icon"))
        self.assertTrue(slot.try_acquire("icon"))
        self.assertTrue(slot.try_acquire("icon"))
        self.assertFalse(slot.try_acquire("artwork"))
        slot.release("artwork")  # not the owner: ignored
        self.assertEqual(slot.owner, "icon")
        slot.release("icon", wake=False)
        self.assertEqual(calls, [])
        slot.wake()
        self.assertEqual(calls, ["icon", "art"])
        slot.try_acquire("artwork")
        slot.reset()
        self.assertFalse(slot.busy)


class SenderUnitTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.app = support.application()

    def test_rejects_bad_chunk_size(self) -> None:
        with self.assertRaises(ValueError):
            ArtworkSender(lambda *a: True, lambda b: True, BinaryTransferSlot(), chunk_bytes=0)

    def test_small_chunk_size_and_unchanged_art(self) -> None:
        sink = Sink()
        slot = BinaryTransferSlot()
        sender = ArtworkSender(sink.send_message, sink.send_binary, slot, chunk_bytes=1000)
        art = Artwork(jpeg=b"\xff\xd8" + b"x" * 2500 + b"\xff\xd9", sha256="a" * 64, side=220)
        self.assertTrue(sender.before_now_playing(5, art, False))
        sender.after_now_playing(5, art, True)
        for offset in (0, 1000, 2000, 2504):
            sender.on_ack(5, offset)
        self.assertEqual([len(frame) for frame in sink.frames], [1012, 1012, 516])
        self.assertEqual(sink.types(), ["artwork.begin", "artwork.end"])
        self.assertFalse(sender.before_now_playing(5, art, False))  # same generation and hash
        self.assertTrue(sender.before_now_playing(5, art, True))  # forced
        self.assertTrue(sender.before_now_playing(6, art, False))  # new generation
        self.assertFalse(sender.before_now_playing(6, None, True))
        sender.deleteLater()


if __name__ == "__main__":
    unittest.main()
