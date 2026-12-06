"""Loopback-only RFC 6455 WebSocket server for the Spicetify extension link.

PyQt6 on this distribution does not ship QtWebSockets, so this is a small
dependency-free server on QTcpServer, the counterpart of the client in
websocket.py. It listens on 127.0.0.1 only and accepts a connection only when
the request path and the browser Origin are exactly the ones it was given. It
takes masked text frames from the client and nothing else, with hard limits on
the handshake, frame and message sizes. Server frames are never masked.

The framing helpers at the top are pure functions so the protocol rules can be
unit-tested without sockets. Authentication (the extension's hello token) is
the caller's job; see spotify_bridge.py.
"""
from __future__ import annotations

import base64
import binascii
import codecs
import hashlib
import struct
import sys
import time
from dataclasses import dataclass
from typing import Callable, Iterable

from PyQt6.QtCore import QObject, QTimer, pyqtSignal
from PyQt6.QtNetwork import QAbstractSocket, QHostAddress, QTcpServer, QTcpSocket

GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
DEFAULT_PORT = 24848
DEFAULT_PATH = "/spotify"
SPOTIFY_ORIGIN = "https://xpui.app.spotify.com"
MAX_PEERS = 2
MAX_HANDSHAKE_BYTES = 8192
MAX_FRAME_BYTES = 65536
MAX_MESSAGE_BYTES = 65536
MAX_CONTROL_PAYLOAD = 125
MAX_OUTGOING_MESSAGE_BYTES = 262144
MAX_PENDING_WRITE_BYTES = 1 << 20
HANDSHAKE_TIMEOUT_MS = 5000
PING_INTERVAL_MS = 20000
IDLE_TIMEOUT_MS = 60000
CLOSE_TIMEOUT_MS = 2000

OP_CONTINUATION = 0x0
OP_TEXT = 0x1
OP_BINARY = 0x2
OP_CLOSE = 0x8
OP_PING = 0x9
OP_PONG = 0xA
_KNOWN_OPCODES = frozenset((OP_CONTINUATION, OP_TEXT, OP_BINARY, OP_CLOSE, OP_PING, OP_PONG))

# Close codes, RFC 6455 section 7.4.
CLOSE_NORMAL = 1000
CLOSE_GOING_AWAY = 1001
CLOSE_PROTOCOL_ERROR = 1002
CLOSE_UNSUPPORTED_DATA = 1003
CLOSE_NO_STATUS = 1005
CLOSE_ABNORMAL = 1006
CLOSE_INVALID_PAYLOAD = 1007
CLOSE_POLICY_VIOLATION = 1008
CLOSE_MESSAGE_TOO_BIG = 1009
CLOSE_INTERNAL_ERROR = 1011

# Headers that must appear at most once; a repeated one could smuggle a second
# Origin or key past a check that only reads the first.
_SINGLE_HEADERS = frozenset(
    ("host", "origin", "upgrade", "sec-websocket-key", "sec-websocket-version", "content-length")
)
_TOKEN_CHARS = frozenset("!#$%&'*+-.^_`|~0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ")
_LOOPBACK_HOSTS = frozenset(("127.0.0.1", "localhost", "[::1]"))


def _default_log(message: str) -> None:
    print(f"espdesktop: {message}", file=sys.stderr, flush=True)


# -- pure framing helpers ------------------------------------------------------


def accept_key(key: str) -> str:
    """Sec-WebSocket-Accept for a client's Sec-WebSocket-Key (RFC 6455 4.2.2)."""
    digest = hashlib.sha1((key + GUID).encode("ascii")).digest()
    return base64.b64encode(digest).decode("ascii")


def valid_client_key(key: str) -> bool:
    """A Sec-WebSocket-Key must be base64 of exactly 16 bytes."""
    if len(key) != 24:
        return False
    try:
        raw = base64.b64decode(key.encode("ascii"), validate=True)
    except (binascii.Error, ValueError, UnicodeEncodeError):
        return False
    return len(raw) == 16


def valid_close_code(code: int) -> bool:
    """Codes a peer may put on the wire (RFC 6455 7.4.1 and the IANA registry)."""
    return 1000 <= code <= 1003 or 1007 <= code <= 1014 or 3000 <= code <= 4999


def apply_mask(payload: bytes, key: bytes) -> bytes:
    """XOR ``payload`` with the 4-byte masking key (masking and unmasking are the same)."""
    if not payload:
        return b""
    count = len(payload)
    repeated = (key * (count // 4 + 1))[:count]
    return (int.from_bytes(payload, "big") ^ int.from_bytes(repeated, "big")).to_bytes(count, "big")


def encode_frame(opcode: int, payload: bytes = b"", fin: bool = True, mask_key: bytes | None = None) -> bytes:
    """Build one frame. The server never masks; ``mask_key`` exists for test clients."""
    header = bytearray([(0x80 if fin else 0) | (opcode & 0x0F)])
    length = len(payload)
    mask_bit = 0x80 if mask_key is not None else 0
    if length < 126:
        header.append(mask_bit | length)
    elif length <= 0xFFFF:
        header.append(mask_bit | 126)
        header.extend(struct.pack(">H", length))
    else:
        header.append(mask_bit | 127)
        header.extend(struct.pack(">Q", length))
    if mask_key is not None:
        if len(mask_key) != 4:
            raise ValueError("A masking key has 4 bytes.")
        header.extend(mask_key)
        payload = apply_mask(payload, mask_key)
    return bytes(header) + payload


def close_payload(code: int, reason: str = "") -> bytes:
    """Close frame body: the code plus a UTF-8 reason cut to fit 125 bytes."""
    encoded = b""
    for char in reason:
        piece = char.encode("utf-8", "replace")
        if len(encoded) + len(piece) > MAX_CONTROL_PAYLOAD - 2:
            break
        encoded += piece
    return struct.pack(">H", code) + encoded


@dataclass(frozen=True)
class HandshakeRequest:
    path: str
    origin: str
    key: str
    host: str
    headers: dict[str, str]


class HandshakeError(Exception):
    """The upgrade request is refused with this HTTP status."""

    def __init__(self, status: int, reason: str, detail: str = "", headers: tuple[str, ...] = ()) -> None:
        super().__init__(detail or reason)
        self.status = status
        self.reason = reason
        self.detail = detail or reason
        self.headers = headers


def _header_tokens(value: str) -> set[str]:
    return {item.strip().lower() for item in value.split(",") if item.strip()}


def _host_allowed(host: str, port: int | None) -> bool:
    value = host.strip().lower()
    if value.startswith("["):
        end = value.find("]")
        if end < 0:
            return False
        name, rest = value[:end + 1], value[end + 1:]
    else:
        name, separator, port_text = value.partition(":")
        rest = f":{port_text}" if separator else ""
    if name not in _LOOPBACK_HOSTS:
        return False
    if not rest:
        return True
    if not rest.startswith(":") or not rest[1:].isdigit() or len(rest) > 6:
        return False
    return port is None or int(rest[1:]) == port


def parse_handshake(
    head: bytes,
    *,
    path: str = DEFAULT_PATH,
    allowed_origins: Iterable[str] = (SPOTIFY_ORIGIN,),
    port: int | None = None,
) -> HandshakeRequest:
    """Check an HTTP upgrade request; ``head`` excludes the final blank line.

    Raises HandshakeError with the HTTP status to answer. Only a GET for the
    exact ``path`` from a loopback Host with an allowed Origin passes.
    """
    try:
        text = head.decode("ascii")
    except UnicodeDecodeError as error:
        raise HandshakeError(400, "Bad Request", "non-ASCII request header") from error
    lines = text.split("\r\n")
    request = lines[0].split(" ")
    if len(request) != 3:
        raise HandshakeError(400, "Bad Request", "malformed request line")
    method, target, version = request
    if version != "HTTP/1.1":
        raise HandshakeError(400, "Bad Request", "HTTP/1.1 required")
    headers: dict[str, str] = {}
    for line in lines[1:]:
        if not line or line[0] in " \t":
            raise HandshakeError(400, "Bad Request", "malformed header line")
        name, separator, value = line.partition(":")
        if not separator or not name or any(char not in _TOKEN_CHARS for char in name):
            raise HandshakeError(400, "Bad Request", "malformed header name")
        key = name.lower()
        value = value.strip()
        if key in headers:
            if key in _SINGLE_HEADERS:
                raise HandshakeError(400, "Bad Request", f"repeated {name} header")
            headers[key] = f"{headers[key]}, {value}"
        else:
            headers[key] = value
    if method != "GET":
        raise HandshakeError(405, "Method Not Allowed", f"method {method}", ("Allow: GET",))
    if target != path:
        raise HandshakeError(404, "Not Found", "unknown path")
    if not _host_allowed(headers.get("host", ""), port):
        raise HandshakeError(400, "Bad Request", "Host is not a loopback address")
    if "websocket" not in _header_tokens(headers.get("upgrade", "")):
        raise HandshakeError(400, "Bad Request", "not a WebSocket upgrade")
    if "upgrade" not in _header_tokens(headers.get("connection", "")):
        raise HandshakeError(400, "Bad Request", "Connection header lacks upgrade")
    if headers.get("sec-websocket-version") != "13":
        raise HandshakeError(426, "Upgrade Required", "WebSocket version 13 required", ("Sec-WebSocket-Version: 13",))
    key = headers.get("sec-websocket-key", "")
    if not valid_client_key(key):
        raise HandshakeError(400, "Bad Request", "invalid Sec-WebSocket-Key")
    origin = headers.get("origin", "")
    if origin not in set(allowed_origins):
        raise HandshakeError(403, "Forbidden", f"origin {origin[:80]!r} is not allowed")
    if headers.get("content-length", "0") not in ("", "0") or "transfer-encoding" in headers:
        raise HandshakeError(400, "Bad Request", "a WebSocket upgrade has no body")
    return HandshakeRequest(path=target, origin=origin, key=key, host=headers.get("host", ""), headers=headers)


def handshake_response(key: str) -> bytes:
    """The 101 answer. No subprotocol or extension is ever selected."""
    return (
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        f"Sec-WebSocket-Accept: {accept_key(key)}\r\n"
        "\r\n"
    ).encode("ascii")


def http_error_response(status: int, reason: str, headers: Iterable[str] = ()) -> bytes:
    lines = [f"HTTP/1.1 {status} {reason}", "Content-Length: 0", "Connection: close", *headers]
    return ("\r\n".join(lines) + "\r\n\r\n").encode("ascii")


@dataclass(frozen=True)
class FrameEvent:
    """One parsed item: ``text``, ``ping``, ``pong``, ``close`` or ``violation``.

    For ``close`` and ``violation``, ``code`` and ``reason`` are set; a violation
    means the connection must be closed with that code.
    """

    kind: str
    text: str = ""
    data: bytes = b""
    code: int = 0
    reason: str = ""


class _Violation(Exception):
    def __init__(self, code: int, reason: str) -> None:
        super().__init__(reason)
        self.code = code
        self.reason = reason


class FrameParser:
    """Incremental parser for client-to-server frames.

    Feed it raw bytes; it returns events in order. After a close frame or a
    violation it ignores everything else. Text may be fragmented; binary
    messages are refused (1003) because the link only carries JSON.
    """

    def __init__(
        self,
        max_frame_bytes: int = MAX_FRAME_BYTES,
        max_message_bytes: int = MAX_MESSAGE_BYTES,
        require_mask: bool = True,
    ) -> None:
        self.max_frame_bytes = max_frame_bytes
        self.max_message_bytes = max_message_bytes
        self.require_mask = require_mask
        self._buffer = bytearray()
        self._fragments: bytearray | None = None
        self._decoder: codecs.IncrementalDecoder | None = None
        self._text_parts: list[str] = []
        self.finished = False

    @property
    def buffered(self) -> int:
        return len(self._buffer)

    def feed(self, data: bytes) -> list[FrameEvent]:
        if self.finished:
            return []
        self._buffer.extend(data)
        events: list[FrameEvent] = []
        try:
            while not self.finished:
                frame = self._next_frame()
                if frame is None:
                    break
                event = self._handle(*frame)
                if event is not None:
                    events.append(event)
                    if event.kind == "close":
                        self._stop()
        except _Violation as violation:
            events.append(FrameEvent("violation", code=violation.code, reason=violation.reason))
            self._stop()
        return events

    def _stop(self) -> None:
        self.finished = True
        self._buffer.clear()
        self._fragments = None
        self._decoder = None
        self._text_parts = []

    def _next_frame(self) -> tuple[bool, int, bytes] | None:
        buffer = self._buffer
        if len(buffer) < 2:
            return None
        first, second = buffer[0], buffer[1]
        fin = bool(first & 0x80)
        opcode = first & 0x0F
        masked = bool(second & 0x80)
        length = second & 0x7F
        if first & 0x70:
            raise _Violation(CLOSE_PROTOCOL_ERROR, "reserved bits are set")
        if opcode not in _KNOWN_OPCODES:
            raise _Violation(CLOSE_PROTOCOL_ERROR, f"unknown opcode 0x{opcode:x}")
        if opcode >= OP_CLOSE:
            if not fin:
                raise _Violation(CLOSE_PROTOCOL_ERROR, "fragmented control frame")
            if length > MAX_CONTROL_PAYLOAD:
                raise _Violation(CLOSE_PROTOCOL_ERROR, "control frame too long")
        if self.require_mask and not masked:
            raise _Violation(CLOSE_PROTOCOL_ERROR, "client frames must be masked")
        offset = 2
        if length == 126:
            if len(buffer) < 4:
                return None
            length = struct.unpack_from(">H", buffer, 2)[0]
            offset = 4
            if length < 126:
                raise _Violation(CLOSE_PROTOCOL_ERROR, "length is not minimally encoded")
        elif length == 127:
            if len(buffer) < 10:
                return None
            length = struct.unpack_from(">Q", buffer, 2)[0]
            offset = 10
            if length >> 63:
                raise _Violation(CLOSE_PROTOCOL_ERROR, "invalid frame length")
            if length <= 0xFFFF:
                raise _Violation(CLOSE_PROTOCOL_ERROR, "length is not minimally encoded")
        if length > self.max_frame_bytes:
            raise _Violation(CLOSE_MESSAGE_TOO_BIG, "frame too large")
        key = b""
        if masked:
            if len(buffer) < offset + 4:
                return None
            key = bytes(buffer[offset:offset + 4])
            offset += 4
        if len(buffer) < offset + length:
            return None
        payload = bytes(buffer[offset:offset + length])
        del buffer[:offset + length]
        if masked:
            payload = apply_mask(payload, key)
        return fin, opcode, payload

    def _handle(self, fin: bool, opcode: int, payload: bytes) -> FrameEvent | None:
        if opcode == OP_PING:
            return FrameEvent("ping", data=payload)
        if opcode == OP_PONG:
            return FrameEvent("pong", data=payload)
        if opcode == OP_CLOSE:
            return self._close(payload)
        if opcode == OP_BINARY:
            if self._fragments is not None:
                raise _Violation(CLOSE_PROTOCOL_ERROR, "new message before the last one ended")
            raise _Violation(CLOSE_UNSUPPORTED_DATA, "binary messages are not accepted")
        if opcode == OP_TEXT:
            if self._fragments is not None:
                raise _Violation(CLOSE_PROTOCOL_ERROR, "new message before the last one ended")
            self._fragments = bytearray()
            self._decoder = codecs.getincrementaldecoder("utf-8")("strict")
            self._text_parts = []
        elif self._fragments is None:
            raise _Violation(CLOSE_PROTOCOL_ERROR, "continuation frame without a message")
        assert self._fragments is not None and self._decoder is not None
        if len(self._fragments) + len(payload) > self.max_message_bytes:
            raise _Violation(CLOSE_MESSAGE_TOO_BIG, "message too large")
        self._fragments.extend(payload)
        try:
            # Decoding as fragments arrive rejects invalid UTF-8 early (RFC 6455 8.1).
            self._text_parts.append(self._decoder.decode(payload, final=fin))
        except UnicodeDecodeError as error:
            raise _Violation(CLOSE_INVALID_PAYLOAD, "text is not valid UTF-8") from error
        if not fin:
            return None
        text = "".join(self._text_parts)
        self._fragments = None
        self._decoder = None
        self._text_parts = []
        return FrameEvent("text", text=text)

    @staticmethod
    def _close(payload: bytes) -> FrameEvent:
        if not payload:
            return FrameEvent("close", code=CLOSE_NO_STATUS)
        if len(payload) == 1:
            raise _Violation(CLOSE_PROTOCOL_ERROR, "close frame with a 1-byte body")
        code = struct.unpack(">H", payload[:2])[0]
        if not valid_close_code(code):
            raise _Violation(CLOSE_PROTOCOL_ERROR, f"invalid close code {code}")
        try:
            reason = payload[2:].decode("utf-8")
        except UnicodeDecodeError as error:
            raise _Violation(CLOSE_INVALID_PAYLOAD, "close reason is not valid UTF-8") from error
        return FrameEvent("close", code=code, reason=reason)


# -- Qt server -----------------------------------------------------------------


class LocalPeer(QObject):
    """One accepted connection, from the HTTP upgrade to the closing handshake.

    ``state`` is ``handshake``, ``open``, ``closing`` or ``closed``. The server
    signals report only peers that completed the upgrade.
    """

    def __init__(self, server: "LocalWebSocketServer", socket: QTcpSocket, identifier: int) -> None:
        super().__init__(server)
        self._server = server
        self._socket = socket
        self.identifier = identifier
        self.origin = ""
        self.state = "handshake"
        self.close_code = CLOSE_ABNORMAL
        self.close_reason = ""
        self._opened = False
        self._head = bytearray()
        self._parser = FrameParser(server.max_frame_bytes, server.max_message_bytes)
        self._last_seen = server.monotonic()
        self._handshake_timer = QTimer(self)
        self._handshake_timer.setSingleShot(True)
        self._handshake_timer.setInterval(server.handshake_timeout_ms)
        self._handshake_timer.timeout.connect(self._handshake_timeout)
        self._ping_timer = QTimer(self)
        self._ping_timer.setInterval(server.ping_interval_ms)
        self._ping_timer.timeout.connect(self._ping)
        self._close_timer = QTimer(self)
        self._close_timer.setSingleShot(True)
        self._close_timer.setInterval(server.close_timeout_ms)
        self._close_timer.timeout.connect(self.abort)
        socket.setSocketOption(QAbstractSocket.SocketOption.LowDelayOption, 1)
        # Bound what Qt buffers between reads; the kernel holds the rest.
        socket.setReadBufferSize(server.max_frame_bytes + MAX_HANDSHAKE_BYTES)
        socket.readyRead.connect(self._on_ready_read)
        socket.disconnected.connect(self._finish)
        self._handshake_timer.start()

    @property
    def is_open(self) -> bool:
        return self.state == "open"

    def send_text(self, text: str) -> bool:
        """Queue one text message; False when the peer is not open or it cannot be sent."""
        if self.state != "open":
            return False
        try:
            payload = text.encode("utf-8")
        except UnicodeEncodeError:
            return False
        if len(payload) > MAX_OUTGOING_MESSAGE_BYTES:
            return False
        return self._send_frame(OP_TEXT, payload)

    def close(self, code: int = CLOSE_NORMAL, reason: str = "") -> None:
        """Start the closing handshake; the TCP connection drops if the client stalls."""
        if self.state in ("closing", "closed"):
            return
        if self.state == "handshake":
            self.abort()
            return
        self.close_code = code
        self.close_reason = reason
        self.state = "closing"
        self._ping_timer.stop()
        self._send_frame(OP_CLOSE, close_payload(code, reason))
        self._close_timer.start()

    def abort(self) -> None:
        if self.state == "closed":
            return
        try:
            self._socket.abort()
        except RuntimeError:  # the socket is already gone (server torn down)
            pass
        self._finish()

    def shutdown(self, code: int = CLOSE_GOING_AWAY, reason: str = "") -> None:
        """Send a close frame if possible, then drop the connection at once (app exit)."""
        if self.state == "open":
            self.close(code, reason)
            self._socket.flush()
        self.abort()

    # -- socket events ---------------------------------------------------------

    def _on_ready_read(self) -> None:
        try:
            data = bytes(self._socket.readAll())
            if not data or self.state == "closed":
                return
            self._last_seen = self._server.monotonic()
            if self.state == "handshake":
                self._handshake_data(data)
            elif self._opened:
                self._frame_data(data)
        except Exception as error:  # noqa: BLE001 - PyQt aborts on exceptions escaping a slot
            self._server.log(f"Spotify link: dropped a connection after an internal error: {error!r}")
            self.abort()

    def _handshake_data(self, data: bytes) -> None:
        self._head.extend(data)
        end = self._head.find(b"\r\n\r\n")
        if end < 0:
            if len(self._head) > MAX_HANDSHAKE_BYTES:
                self._reject(HandshakeError(431, "Request Header Fields Too Large", "handshake too large"))
            return
        if end > MAX_HANDSHAKE_BYTES:
            self._reject(HandshakeError(431, "Request Header Fields Too Large", "handshake too large"))
            return
        head = bytes(self._head[:end])
        rest = bytes(self._head[end + 4:])
        self._head = bytearray()
        try:
            request = parse_handshake(
                head,
                path=self._server.path,
                allowed_origins=self._server.allowed_origins,
                port=self._server.port,
            )
        except HandshakeError as error:
            self._reject(error)
            return
        self.origin = request.origin
        self._socket.write(handshake_response(request.key))
        self.state = "open"
        self._opened = True
        self._handshake_timer.stop()
        self._ping_timer.start()
        self._server._peer_opened(self)
        if rest and self.state in ("open", "closing"):
            self._frame_data(rest)

    def _frame_data(self, data: bytes) -> None:
        for event in self._parser.feed(data):
            if self.state == "closed":
                return
            if event.kind == "violation":
                self._server.log(f"Spotify link: closing connection {self.identifier}: {event.reason}")
                self.close(event.code, event.reason)
                return
            if event.kind == "close":
                self._peer_closed(event.code, event.reason)
                return
            if self.state != "open":
                continue
            if event.kind == "text":
                self._server._peer_text(self, event.text)
            elif event.kind == "ping":
                self._send_frame(OP_PONG, event.data)

    def _peer_closed(self, code: int, reason: str) -> None:
        if self.state == "open":
            # Answer with the same code, then let the server drop TCP first (RFC 6455 7.1.1).
            self.close_code = code
            self.close_reason = reason
            self.state = "closing"
            self._ping_timer.stop()
            self._send_frame(OP_CLOSE, b"" if code == CLOSE_NO_STATUS else struct.pack(">H", code))
        self._socket.disconnectFromHost()
        if self.state != "closed":
            self._close_timer.start()

    def _reject(self, error: HandshakeError) -> None:
        self._server.log(f"Spotify link: refused a connection ({error.status} {error.detail})")
        self._handshake_timer.stop()
        self.state = "closing"
        self._socket.write(http_error_response(error.status, error.reason, error.headers))
        self._socket.disconnectFromHost()
        if self.state != "closed":
            self._close_timer.start()

    def _handshake_timeout(self) -> None:
        if self.state == "handshake":
            self._server.log("Spotify link: dropped a connection that never finished the handshake")
            self.abort()

    def _ping(self) -> None:
        try:
            if self.state != "open":
                return
            if self._server.monotonic() - self._last_seen > self._server.idle_timeout_ms / 1000.0:
                self._server.log(f"Spotify link: connection {self.identifier} stopped answering pings")
                self.abort()
                return
            self._send_frame(OP_PING, b"espdesktop")
        except Exception as error:  # noqa: BLE001
            self._server.log(f"Spotify link: ping failed: {error!r}")

    def _send_frame(self, opcode: int, payload: bytes) -> bool:
        if self._socket.state() != QAbstractSocket.SocketState.ConnectedState:
            return False
        if self._socket.bytesToWrite() > MAX_PENDING_WRITE_BYTES:
            # The client stopped reading; do not buffer without bound.
            self._server.log(f"Spotify link: connection {self.identifier} is not reading; dropping it")
            self.abort()
            return False
        frame = encode_frame(opcode, payload)
        return self._socket.write(frame) == len(frame)

    def _finish(self) -> None:
        if self.state == "closed":
            return
        self.state = "closed"
        try:
            self._handshake_timer.stop()
            self._ping_timer.stop()
            self._close_timer.stop()
            self._server._peer_finished(self, self._opened)
            self._socket.deleteLater()
            self.deleteLater()
        except Exception as error:  # noqa: BLE001 - also runs as a slot for disconnected()
            self._server.log(f"Spotify link: cleanup failed: {error!r}")


class LocalWebSocketServer(QObject):
    """QTcpServer on 127.0.0.1 that upgrades matching requests to WebSocket peers."""

    opened = pyqtSignal(object)  # LocalPeer
    textReceived = pyqtSignal(object, str)  # LocalPeer, text
    closed = pyqtSignal(object, int, str)  # LocalPeer, close code, reason

    def __init__(
        self,
        port: int = DEFAULT_PORT,
        path: str = DEFAULT_PATH,
        allowed_origins: Iterable[str] = (SPOTIFY_ORIGIN,),
        *,
        max_peers: int = MAX_PEERS,
        max_frame_bytes: int = MAX_FRAME_BYTES,
        max_message_bytes: int = MAX_MESSAGE_BYTES,
        handshake_timeout_ms: int = HANDSHAKE_TIMEOUT_MS,
        ping_interval_ms: int = PING_INTERVAL_MS,
        idle_timeout_ms: int = IDLE_TIMEOUT_MS,
        close_timeout_ms: int = CLOSE_TIMEOUT_MS,
        logger: Callable[[str], None] | None = None,
        monotonic: Callable[[], float] | None = None,
        parent: QObject | None = None,
    ) -> None:
        super().__init__(parent)
        self.path = path
        self.allowed_origins = frozenset(allowed_origins)
        self.max_peers = max_peers
        self.max_frame_bytes = max_frame_bytes
        self.max_message_bytes = max_message_bytes
        self.handshake_timeout_ms = handshake_timeout_ms
        self.ping_interval_ms = ping_interval_ms
        self.idle_timeout_ms = idle_timeout_ms
        self.close_timeout_ms = close_timeout_ms
        self.monotonic = monotonic or time.monotonic
        self._log = logger or _default_log
        self._requested_port = port
        self._server = QTcpServer(self)
        self._server.setMaxPendingConnections(8)
        self._server.newConnection.connect(self._accept)
        self._peers: list[LocalPeer] = []
        self._next_identifier = 0

    @property
    def port(self) -> int:
        return self._server.serverPort() if self._server.isListening() else self._requested_port

    def is_listening(self) -> bool:
        return self._server.isListening()

    def error_string(self) -> str:
        return self._server.errorString()

    def listen(self) -> bool:
        """Bind 127.0.0.1 only. Returns False (and logs) if the port is taken."""
        if self._server.isListening():
            return True
        if not self._server.listen(QHostAddress(QHostAddress.SpecialAddress.LocalHost), self._requested_port):
            self.log(f"Spotify link: could not listen on 127.0.0.1:{self._requested_port}: "
                     f"{self._server.errorString()}")
            return False
        return True

    def close(self) -> None:
        """Stop listening and drop every connection."""
        self._server.close()
        for peer in list(self._peers):
            peer.shutdown(CLOSE_GOING_AWAY, "companion stopping")

    def peers(self) -> list[LocalPeer]:
        """Peers that completed the upgrade and are still open."""
        return [peer for peer in self._peers if peer.state == "open"]

    def connection_count(self) -> int:
        return len(self._peers)

    def log(self, message: str) -> None:
        try:
            self._log(message)
        except Exception:  # noqa: BLE001 - logging must never break the link
            pass

    def _accept(self) -> None:
        try:
            while self._server.hasPendingConnections():
                socket = self._server.nextPendingConnection()
                if socket is None:
                    break
                if not socket.peerAddress().isLoopback():
                    socket.abort()
                    socket.deleteLater()
                    continue
                if len(self._peers) >= self.max_peers:
                    self.log("Spotify link: refused a connection (too many connections)")
                    socket.write(http_error_response(503, "Service Unavailable"))
                    socket.disconnectFromHost()
                    if socket.state() == QAbstractSocket.SocketState.UnconnectedState:
                        socket.deleteLater()
                    else:
                        socket.disconnected.connect(socket.deleteLater)
                        # Parented to the socket, so it dies with it.
                        stall = QTimer(socket)
                        stall.setSingleShot(True)
                        stall.timeout.connect(socket.abort)
                        stall.start(self.close_timeout_ms)
                    continue
                self._next_identifier += 1
                self._peers.append(LocalPeer(self, socket, self._next_identifier))
        except Exception as error:  # noqa: BLE001 - PyQt aborts on exceptions escaping a slot
            self.log(f"Spotify link: accept failed: {error!r}")

    def _peer_opened(self, peer: LocalPeer) -> None:
        self.opened.emit(peer)

    def _peer_text(self, peer: LocalPeer, text: str) -> None:
        self.textReceived.emit(peer, text)

    def _peer_finished(self, peer: LocalPeer, opened: bool) -> None:
        if peer in self._peers:
            self._peers.remove(peer)
        if opened:
            self.closed.emit(peer, peer.close_code, peer.close_reason)
