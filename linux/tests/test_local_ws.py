"""Loopback WebSocket server: pure framing rules and live socket behaviour."""
from __future__ import annotations

import base64
import os
import random
import shutil
import struct
import subprocess
import unittest

import spotify_support as support

from PyQt6.QtNetwork import QHostAddress, QTcpServer  # noqa: E402

from espdesktop_companion.local_ws import (  # noqa: E402
    CLOSE_GOING_AWAY,
    CLOSE_INVALID_PAYLOAD,
    CLOSE_MESSAGE_TOO_BIG,
    CLOSE_NO_STATUS,
    CLOSE_NORMAL,
    CLOSE_PROTOCOL_ERROR,
    CLOSE_UNSUPPORTED_DATA,
    OP_BINARY,
    OP_CLOSE,
    OP_CONTINUATION,
    OP_PING,
    OP_PONG,
    OP_TEXT,
    SPOTIFY_ORIGIN,
    FrameParser,
    HandshakeError,
    LocalWebSocketServer,
    accept_key,
    apply_mask,
    close_payload,
    encode_frame,
    parse_handshake,
    valid_client_key,
)

KEY = "dGhlIHNhbXBsZSBub25jZQ=="


def masked(opcode: int, payload: bytes, fin: bool = True) -> bytes:
    return encode_frame(opcode, payload, fin=fin, mask_key=b"\x01\x02\x03\x04")


def request(**changes: str | None) -> bytes:
    headers = {
        "Host": "127.0.0.1:24848",
        "Upgrade": "websocket",
        "Connection": "Upgrade",
        "Sec-WebSocket-Key": KEY,
        "Sec-WebSocket-Version": "13",
        "Origin": SPOTIFY_ORIGIN,
    }
    line = changes.pop("request_line", None) or "GET /spotify HTTP/1.1"
    for name, value in changes.items():
        name = name.replace("_", "-")
        if value is None:
            headers.pop(name, None)
        else:
            headers[name] = value
    return "\r\n".join([line, *(f"{name}: {value}" for name, value in headers.items())]).encode("ascii")


class HelperTests(unittest.TestCase):
    def test_accept_key_matches_rfc_example(self) -> None:
        self.assertEqual(accept_key(KEY), "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=")

    def test_client_key_must_be_16_bytes_of_base64(self) -> None:
        self.assertTrue(valid_client_key(KEY))
        self.assertTrue(valid_client_key(base64.b64encode(os.urandom(16)).decode()))
        for key in ("", "abc", base64.b64encode(os.urandom(15)).decode(), "!" * 24, "é" * 24,
                    base64.b64encode(os.urandom(17)).decode()):
            with self.subTest(key=key):
                self.assertFalse(valid_client_key(key))

    def test_mask_round_trip(self) -> None:
        payload = os.urandom(1001)
        key = os.urandom(4)
        self.assertNotEqual(apply_mask(payload, key), payload)
        self.assertEqual(apply_mask(apply_mask(payload, key), key), payload)
        self.assertEqual(apply_mask(b"", key), b"")

    def test_encode_frame_length_forms(self) -> None:
        for length, header in ((0, 2), (125, 2), (126, 4), (65535, 4), (65536, 10)):
            with self.subTest(length=length):
                frame = encode_frame(OP_TEXT, b"x" * length)
                self.assertEqual(len(frame), header + length)
                self.assertEqual(frame[0], 0x81)
                self.assertFalse(frame[1] & 0x80, "server frames are unmasked")
        self.assertEqual(encode_frame(OP_TEXT, b"x", fin=False)[0], 0x01)
        self.assertTrue(encode_frame(OP_TEXT, b"x", mask_key=b"abcd")[1] & 0x80)

    def test_close_payload_fits_a_control_frame(self) -> None:
        self.assertEqual(close_payload(1000), b"\x03\xe8")
        self.assertEqual(close_payload(4001, "bad"), b"\x0f\xa1bad")
        long = close_payload(1000, "é" * 200)
        self.assertLessEqual(len(long), 125)
        long[2:].decode("utf-8")  # not split inside a character


class HandshakeTests(unittest.TestCase):
    def parse(self, head: bytes, **kwargs) -> object:
        return parse_handshake(head, path="/spotify", allowed_origins=(SPOTIFY_ORIGIN,), port=24848, **kwargs)

    def assertRefused(self, head: bytes, status: int) -> HandshakeError:
        with self.assertRaises(HandshakeError) as caught:
            self.parse(head)
        self.assertEqual(caught.exception.status, status)
        return caught.exception

    def test_valid_request(self) -> None:
        parsed = self.parse(request())
        self.assertEqual(parsed.origin, SPOTIFY_ORIGIN)
        self.assertEqual(parsed.key, KEY)
        self.assertEqual(parsed.path, "/spotify")

    def test_browser_variants_are_accepted(self) -> None:
        self.parse(request(Connection="keep-alive, Upgrade", Upgrade="WebSocket"))
        self.parse(request(Host="localhost:24848"))
        self.parse(request(Host="[::1]:24848"))
        self.parse(request(Host="127.0.0.1"))
        self.parse(request(**{"Sec-WebSocket-Extensions": "permessage-deflate; client_max_window_bits"}))

    def test_origin_must_match_exactly(self) -> None:
        for origin in ("https://evil.example", "http://xpui.app.spotify.com", "https://xpui.app.spotify.com.evil",
                       "https://XPUI.app.spotify.com", "null", ""):
            with self.subTest(origin=origin):
                self.assertRefused(request(Origin=origin), 403)
        self.assertRefused(request(Origin=None), 403)

    def test_repeated_security_headers_are_refused(self) -> None:
        head = request() + f"\r\nOrigin: {SPOTIFY_ORIGIN}".encode()
        self.assertRefused(head, 400)
        self.assertRefused(request() + f"\r\nSec-WebSocket-Key: {KEY}".encode(), 400)
        self.assertRefused(request() + b"\r\nHost: 127.0.0.1:24848", 400)

    def test_other_refusals(self) -> None:
        self.assertRefused(request(request_line="GET /other HTTP/1.1"), 404)
        self.assertRefused(request(request_line="GET /spotify?x=1 HTTP/1.1"), 404)
        self.assertRefused(request(request_line="POST /spotify HTTP/1.1"), 405)
        self.assertRefused(request(request_line="GET /spotify HTTP/1.0"), 400)
        self.assertRefused(request(request_line="GET  /spotify HTTP/1.1"), 400)
        self.assertRefused(request(Upgrade="h2c"), 400)
        self.assertRefused(request(Connection="keep-alive"), 400)
        self.assertRefused(request(**{"Sec-WebSocket-Key": "short"}), 400)
        self.assertRefused(request(**{"Sec-WebSocket-Key": None}), 400)
        self.assertRefused(request(Host="evil.example:24848"), 400)
        self.assertRefused(request(Host="127.0.0.1:9999"), 400)
        self.assertRefused(request(Host=None), 400)
        self.assertRefused(request(**{"Content-Length": "5"}), 400)
        self.assertRefused(request() + b"\r\n folded", 400)
        self.assertRefused(request() + b"\r\nBad Header: x", 400)
        self.assertRefused("GET /spotify HTTP/1.1\r\nHost: é".encode("utf-8"), 400)
        refused = self.assertRefused(request(**{"Sec-WebSocket-Version": "8"}), 426)
        self.assertIn("Sec-WebSocket-Version: 13", refused.headers)


class FrameParserTests(unittest.TestCase):
    def violation(self, data: bytes, parser: FrameParser | None = None) -> int:
        events = (parser or FrameParser()).feed(data)
        self.assertEqual(events[-1].kind, "violation", events)
        return events[-1].code

    def test_masked_text(self) -> None:
        events = FrameParser().feed(masked(OP_TEXT, "héllo".encode()))
        self.assertEqual([(event.kind, event.text) for event in events], [("text", "héllo")])

    def test_byte_by_byte_feeding(self) -> None:
        parser = FrameParser()
        data = masked(OP_TEXT, b"x" * 300) + masked(OP_PING, b"p")
        events = []
        for index in range(len(data)):
            events.extend(parser.feed(data[index:index + 1]))
        self.assertEqual([event.kind for event in events], ["text", "ping"])
        self.assertEqual(events[0].text, "x" * 300)

    def test_fragments_with_interleaved_ping_and_split_character(self) -> None:
        encoded = "añb".encode("utf-8")  # ñ is two bytes; split it across frames
        data = (masked(OP_TEXT, encoded[:2], fin=False) + masked(OP_PING, b"hi")
                + masked(OP_CONTINUATION, encoded[2:3], fin=False) + masked(OP_CONTINUATION, encoded[3:]))
        events = FrameParser().feed(data)
        self.assertEqual([event.kind for event in events], ["ping", "text"])
        self.assertEqual(events[0].data, b"hi")
        self.assertEqual(events[1].text, "añb")

    def test_protocol_violations(self) -> None:
        cases = {
            "unmasked": (encode_frame(OP_TEXT, b"x"), CLOSE_PROTOCOL_ERROR),
            "binary": (masked(OP_BINARY, b"\x00"), CLOSE_UNSUPPORTED_DATA),
            "bad utf-8": (masked(OP_TEXT, b"\xff\xfe"), CLOSE_INVALID_PAYLOAD),
            "encoded surrogate": (masked(OP_TEXT, b"\xed\xa0\x80"), CLOSE_INVALID_PAYLOAD),
            "lone continuation": (masked(OP_CONTINUATION, b"x"), CLOSE_PROTOCOL_ERROR),
            "text inside fragments": (masked(OP_TEXT, b"a", fin=False) + masked(OP_TEXT, b"b"), CLOSE_PROTOCOL_ERROR),
            "binary inside fragments": (masked(OP_TEXT, b"a", fin=False) + masked(OP_BINARY, b"b"),
                                        CLOSE_PROTOCOL_ERROR),
            "reserved bits": (bytes([0xC1]) + masked(OP_TEXT, b"x")[1:], CLOSE_PROTOCOL_ERROR),
            "unknown opcode": (masked(0x3, b"x"), CLOSE_PROTOCOL_ERROR),
            "long control": (masked(OP_PING, b"x" * 126), CLOSE_PROTOCOL_ERROR),
            "fragmented control": (masked(OP_PING, b"x", fin=False), CLOSE_PROTOCOL_ERROR),
            "non-minimal 16-bit length": (bytes([0x81, 0xFE, 0x00, 0x05]) + b"\0" * 9, CLOSE_PROTOCOL_ERROR),
            "non-minimal 64-bit length": (bytes([0x81, 0xFF]) + struct.pack(">Q", 200) + b"\0" * 204,
                                          CLOSE_PROTOCOL_ERROR),
            "64-bit length with the top bit": (bytes([0x81, 0xFF]) + struct.pack(">Q", 1 << 63),
                                               CLOSE_PROTOCOL_ERROR),
        }
        for name, (data, code) in cases.items():
            with self.subTest(name):
                self.assertEqual(self.violation(data), code)

    def test_size_limits(self) -> None:
        # Refused from the header alone, before the payload arrives.
        header = bytes([0x81, 0xFF]) + struct.pack(">Q", 70000) + b"\x00\x00\x00\x00"
        self.assertEqual(self.violation(header), CLOSE_MESSAGE_TOO_BIG)
        parser = FrameParser(max_frame_bytes=100, max_message_bytes=150)
        self.assertEqual(self.violation(masked(OP_TEXT, b"x" * 101), parser), CLOSE_MESSAGE_TOO_BIG)
        parser = FrameParser(max_frame_bytes=100, max_message_bytes=150)
        data = masked(OP_TEXT, b"x" * 100, fin=False) + masked(OP_CONTINUATION, b"x" * 51)
        self.assertEqual(self.violation(data, parser), CLOSE_MESSAGE_TOO_BIG)

    def test_close_frames(self) -> None:
        event = FrameParser().feed(masked(OP_CLOSE, b""))[0]
        self.assertEqual((event.kind, event.code), ("close", CLOSE_NO_STATUS))
        event = FrameParser().feed(masked(OP_CLOSE, close_payload(1000, "bye")))[0]
        self.assertEqual((event.kind, event.code, event.reason), ("close", 1000, "bye"))
        event = FrameParser().feed(masked(OP_CLOSE, close_payload(4001)))[0]
        self.assertEqual(event.code, 4001)
        self.assertEqual(self.violation(masked(OP_CLOSE, b"\x03")), CLOSE_PROTOCOL_ERROR)
        for code in (999, 1004, 1005, 1006, 1015, 2999, 5000):
            with self.subTest(code=code):
                self.assertEqual(self.violation(masked(OP_CLOSE, struct.pack(">H", code))), CLOSE_PROTOCOL_ERROR)
        self.assertEqual(self.violation(masked(OP_CLOSE, b"\x03\xe8\xff")), CLOSE_INVALID_PAYLOAD)

    def test_nothing_is_read_after_close_or_violation(self) -> None:
        parser = FrameParser()
        events = parser.feed(masked(OP_TEXT, b"a") + masked(OP_CLOSE, close_payload(1000)) + masked(OP_TEXT, b"b"))
        self.assertEqual([event.kind for event in events], ["text", "close"])
        self.assertEqual(parser.feed(masked(OP_TEXT, b"c")), [])
        parser = FrameParser()
        events = parser.feed(masked(OP_TEXT, b"ok") + b"\x00\x00garbage")
        self.assertEqual([event.kind for event in events], ["text", "violation"])
        self.assertEqual(parser.feed(masked(OP_TEXT, b"later")), [])

    def test_random_garbage_never_raises(self) -> None:
        for seed in range(200):
            data = os.urandom(seed % 64 + 1)
            FrameParser().feed(data)


class LiveServerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.app = support.application()

    def setUp(self) -> None:
        self.logs: list[str] = []
        self.server = self.make_server()
        self.opened: list = []
        self.texts: list[tuple[object, str]] = []
        self.closed: list[tuple[object, int, str]] = []
        self.server.opened.connect(self.opened.append)
        self.server.textReceived.connect(lambda peer, text: self.texts.append((peer, text)))
        self.server.closed.connect(lambda peer, code, reason: self.closed.append((peer, code, reason)))
        self.assertTrue(self.server.listen())
        self.clients: list[support.RawClient] = []

    def tearDown(self) -> None:
        for client in self.clients:
            client.close()
        self.server.close()
        support.spin(0.02)
        self.server.deleteLater()

    def make_server(self, **kwargs) -> LocalWebSocketServer:
        options = dict(port=0, handshake_timeout_ms=400, ping_interval_ms=20000, close_timeout_ms=300,
                       logger=self.logs.append)
        options.update(kwargs)
        return LocalWebSocketServer(**options)

    def client(self) -> support.RawClient:
        client = support.RawClient(self.server.port)
        self.clients.append(client)
        return client

    def open_client(self) -> support.RawClient:
        client = self.client()
        status, headers = client.handshake()
        self.assertEqual(status, 101)
        self.assertTrue(support.wait_until(lambda: len(self.opened) >= 1))
        return client

    def test_binds_loopback_only(self) -> None:
        self.assertGreater(self.server.port, 0)
        self.assertEqual(self.server._server.serverAddress(), QHostAddress(QHostAddress.SpecialAddress.LocalHost))

    def test_handshake_text_and_reply(self) -> None:
        client = self.client()
        key = base64.b64encode(os.urandom(16)).decode()
        status, headers = client.handshake(key=key)
        self.assertEqual(status, 101)
        self.assertEqual(headers["sec-websocket-accept"], accept_key(key))
        self.assertNotIn("sec-websocket-extensions", headers)
        self.assertTrue(support.wait_until(lambda: self.opened))
        peer = self.opened[0]
        self.assertEqual(peer.origin, SPOTIFY_ORIGIN)
        client.send_text("ping?")
        self.assertTrue(support.wait_until(lambda: self.texts))
        self.assertEqual(self.texts[0], (peer, "ping?"))
        self.assertTrue(peer.send_text('{"type":"welcome"}'))
        self.assertEqual(client.next_frame(), (OP_TEXT, b'{"type":"welcome"}'))
        self.assertEqual(self.server.peers(), [peer])

    def test_first_frame_in_the_handshake_packet(self) -> None:
        client = self.client()
        client.send(client.request() + masked(OP_TEXT, b"early"))
        self.assertTrue(support.wait_until(lambda: self.texts))
        self.assertEqual(self.texts[0][1], "early")

    def test_fragmented_message_arrives_once(self) -> None:
        client = self.open_client()
        client.send(masked(OP_TEXT, b"ab", fin=False) + masked(OP_CONTINUATION, b"cd"))
        self.assertTrue(support.wait_until(lambda: self.texts))
        self.assertEqual([text for _, text in self.texts], ["abcd"])

    def test_wrong_origin_gets_403_and_no_peer(self) -> None:
        client = self.client()
        status, _ = client.handshake(origin="https://evil.example")
        self.assertEqual(status, 403)
        self.assertTrue(client.wait_eof())
        self.assertEqual(self.opened, [])
        self.assertTrue(any("refused" in line for line in self.logs))

    def test_garbage_handshake_and_oversized_header(self) -> None:
        client = self.client()
        client.send(b"\x16\x03\x01\x02\x00garbage\r\n\r\n")
        self.assertTrue(client.wait_eof())
        self.assertTrue(bytes(client.buffer).startswith(b"HTTP/1.1 400"))
        client = self.client()
        client.send(b"GET /spotify HTTP/1.1\r\nX: " + b"a" * 9000)
        self.assertTrue(client.wait_eof())
        self.assertTrue(bytes(client.buffer).startswith(b"HTTP/1.1 431"))
        self.assertEqual(self.opened, [])

    def test_ping_gets_matching_pong(self) -> None:
        client = self.open_client()
        client.send(masked(OP_PING, b"abc"))
        self.assertEqual(client.next_frame(), (OP_PONG, b"abc"))

    def test_client_close_is_echoed_and_reported(self) -> None:
        client = self.open_client()
        client.send(masked(OP_CLOSE, close_payload(CLOSE_NORMAL, "done")))
        self.assertEqual(client.expect_close(), CLOSE_NORMAL)
        self.assertTrue(client.wait_eof())
        self.assertTrue(support.wait_until(lambda: self.closed))
        self.assertEqual(self.closed[0][1:], (CLOSE_NORMAL, "done"))
        self.assertEqual(self.server.peers(), [])

    def test_server_close_waits_for_the_client_then_drops(self) -> None:
        client = self.open_client()
        peer = self.opened[0]
        peer.close(4001, "invalid token")
        self.assertEqual(client.expect_close(), 4001)
        client.send(masked(OP_CLOSE, close_payload(4001)))
        self.assertTrue(client.wait_eof())
        self.assertTrue(support.wait_until(lambda: self.closed))
        self.assertEqual(self.closed[0][1], 4001)
        self.assertFalse(peer.send_text("late"))

    def test_server_close_drops_a_silent_client(self) -> None:
        client = self.open_client()
        self.opened[0].close(CLOSE_NORMAL)
        self.assertEqual(client.expect_close(), CLOSE_NORMAL)
        self.assertTrue(client.wait_eof(timeout=2.0))  # close_timeout_ms is 300

    def test_protocol_error_closes_with_1002(self) -> None:
        client = self.open_client()
        client.send(encode_frame(OP_TEXT, b"unmasked"))
        self.assertEqual(client.expect_close(), CLOSE_PROTOCOL_ERROR)
        self.assertEqual(self.texts, [])

    def test_garbage_after_handshake(self) -> None:
        # The first byte sets reserved bits, so each connection must be refused.
        generator = random.Random(7)
        for _ in range(4):
            client = self.open_client()
            client.send(b"\xf3" + generator.randbytes(199))
            self.assertEqual(client.expect_close(), CLOSE_PROTOCOL_ERROR)
            self.assertTrue(client.wait_eof(timeout=2.0))
        self.assertTrue(support.wait_until(lambda: self.server.connection_count() == 0))

    def test_only_two_connections(self) -> None:
        first = self.open_client()
        second = self.client()
        self.assertEqual(second.handshake()[0], 101)
        third = self.client()
        third.send(third.request())
        self.assertTrue(third.wait_eof())
        self.assertTrue(bytes(third.buffer).startswith(b"HTTP/1.1 503"))
        first.send(masked(OP_CLOSE, close_payload(CLOSE_NORMAL)))
        self.assertTrue(first.wait_eof())
        self.assertTrue(support.wait_until(lambda: self.server.connection_count() == 1))
        fourth = self.client()
        self.assertEqual(fourth.handshake()[0], 101)

    def test_handshake_timeout(self) -> None:
        client = self.client()
        client.send(b"GET /spotify HTTP/1.1\r\n")
        self.assertTrue(client.wait_eof(timeout=2.0))  # handshake_timeout_ms is 400
        self.assertEqual(self.opened, [])

    def test_server_pings_and_drops_an_unresponsive_client(self) -> None:
        self.server.close()
        self.server = self.make_server(ping_interval_ms=60, idle_timeout_ms=200)
        self.server.closed.connect(lambda peer, code, reason: self.closed.append((peer, code, reason)))
        self.server.opened.connect(self.opened.append)
        self.assertTrue(self.server.listen())
        client = self.open_client()
        self.assertEqual(client.next_frame(), (OP_PING, b"espdesktop"))
        self.assertTrue(client.wait_eof(timeout=2.0))
        self.assertTrue(support.wait_until(lambda: self.closed))
        self.assertEqual(self.closed[0][1], 1006)

    def test_stopping_sends_going_away(self) -> None:
        client = self.open_client()
        self.server.close()
        self.assertEqual(client.expect_close(), CLOSE_GOING_AWAY)
        self.assertFalse(self.server.is_listening())

    def test_port_in_use_is_reported_not_raised(self) -> None:
        blocker = QTcpServer()
        self.assertTrue(blocker.listen(QHostAddress(QHostAddress.SpecialAddress.LocalHost), 0))
        busy = LocalWebSocketServer(port=blocker.serverPort(), logger=self.logs.append)
        self.assertFalse(busy.listen())
        self.assertTrue(any("could not listen" in line for line in self.logs))
        blocker.close()


@unittest.skipUnless(shutil.which("node"), "node is needed for the WHATWG client check")
class NodeClientTests(unittest.TestCase):
    """Interop with a real WHATWG WebSocket client (Node's undici, like Chromium's API)."""

    SCRIPT = r"""
const [port] = process.argv.slice(1);
const ws = new WebSocket(`ws://127.0.0.1:${port}/spotify`, { headers: { Origin: "https://xpui.app.spotify.com" } });
ws.onopen = () => ws.send(JSON.stringify({ big: "é".repeat(20000) }));
ws.onmessage = (event) => { console.log("got " + event.data); ws.close(1000, "bye"); };
ws.onclose = (event) => { console.log("closed " + event.code); process.exit(0); };
ws.onerror = () => console.log("error");
setTimeout(() => process.exit(3), 8000);
"""

    @classmethod
    def setUpClass(cls) -> None:
        cls.app = support.application()

    def test_node_round_trip(self) -> None:
        server = LocalWebSocketServer(port=0, logger=lambda line: None)
        texts: list[str] = []
        closed: list[int] = []
        server.textReceived.connect(lambda peer, text: (texts.append(text), peer.send_text("echo")))
        server.closed.connect(lambda peer, code, reason: closed.append(code))
        self.assertTrue(server.listen())
        process = subprocess.Popen(["node", "-e", self.SCRIPT, str(server.port)], stdout=subprocess.PIPE,
                                   stderr=subprocess.STDOUT, text=True)
        try:
            self.assertTrue(support.wait_until(lambda: process.poll() is not None, timeout=10.0))
        finally:
            if process.poll() is None:
                process.kill()
            output, _ = process.communicate(timeout=5)
        self.assertIn("got echo", output)
        self.assertIn("closed 1000", output)
        self.assertEqual(len(texts), 1)
        self.assertIn("é" * 20000, texts[0])  # a 40 KB message in one masked frame
        self.assertTrue(support.wait_until(lambda: closed))
        self.assertEqual(closed, [1000])
        server.close()


if __name__ == "__main__":
    unittest.main()
