"""Shared helpers for the Spotify pop-up tests (offscreen Qt, raw WebSocket client)."""
from __future__ import annotations

import base64
import json
import os
import socket
import struct
import sys
import time
from pathlib import Path
from typing import Callable

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from PyQt6.QtCore import QEventLoop, QObject, QTimer, pyqtSignal  # noqa: E402
from PyQt6.QtGui import QGuiApplication  # noqa: E402

from espdesktop_companion.local_ws import (  # noqa: E402
    OP_CLOSE,
    OP_TEXT,
    SPOTIFY_ORIGIN,
    encode_frame,
)
from espdesktop_companion.spotify_bridge import QueueItem, SpotifyQueue, SpotifyState  # noqa: E402


def application() -> QGuiApplication:
    return QGuiApplication.instance() or QGuiApplication([])


def wait_until(predicate: Callable[[], bool], timeout: float = 3.0, pump: Callable[[], None] | None = None) -> bool:
    """Run a real Qt event loop (so deleteLater and timers behave) until ``predicate``."""
    loop = QEventLoop()
    deadline = time.monotonic() + timeout
    outcome: dict = {"ok": False, "error": None}

    def check() -> None:
        try:
            if pump is not None:
                pump()
            if predicate():
                outcome["ok"] = True
                loop.quit()
            elif time.monotonic() > deadline:
                loop.quit()
        except Exception as error:  # noqa: BLE001 - re-raised after the loop
            outcome["error"] = error
            loop.quit()

    timer = QTimer()
    timer.setInterval(2)
    timer.timeout.connect(check)
    timer.start()
    QTimer.singleShot(0, check)
    loop.exec()
    timer.stop()
    if outcome["error"] is not None:
        raise outcome["error"]
    return outcome["ok"]


def spin(seconds: float) -> None:
    """Let the event loop run for a while."""
    end = time.monotonic() + seconds
    wait_until(lambda: time.monotonic() >= end, timeout=seconds + 1.0)


class RawClient:
    """A minimal blocking-free WebSocket client driven from the Qt thread."""

    def __init__(self, port: int) -> None:
        self.port = port
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=2.0)
        self.sock.setblocking(False)
        self.buffer = bytearray()
        self.eof = False

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass

    def pump(self) -> None:
        while True:
            try:
                chunk = self.sock.recv(65536)
            except BlockingIOError:
                return
            except OSError:
                self.eof = True
                return
            if not chunk:
                self.eof = True
                return
            self.buffer.extend(chunk)

    def send(self, data: bytes) -> None:
        self.sock.setblocking(True)
        try:
            self.sock.sendall(data)
        finally:
            self.sock.setblocking(False)

    def request(self, origin: str | None = SPOTIFY_ORIGIN, path: str = "/spotify", host: str | None = None,
                extra: str = "", key: str | None = None, version: str = "13") -> bytes:
        key = key or base64.b64encode(os.urandom(16)).decode("ascii")
        lines = [
            f"GET {path} HTTP/1.1",
            f"Host: {host or f'127.0.0.1:{self.port}'}",
            "Upgrade: websocket",
            "Connection: Upgrade",
            f"Sec-WebSocket-Key: {key}",
            f"Sec-WebSocket-Version: {version}",
        ]
        if origin is not None:
            lines.append(f"Origin: {origin}")
        return ("\r\n".join(lines) + "\r\n" + extra + "\r\n").encode("ascii")

    def handshake(self, **kwargs) -> tuple[int, dict[str, str]]:
        self.send(self.request(**kwargs))
        if not wait_until(lambda: b"\r\n\r\n" in self.buffer or self.eof, pump=self.pump):
            raise AssertionError("no handshake response")
        head, _, rest = bytes(self.buffer).partition(b"\r\n\r\n")
        self.buffer = bytearray(rest)
        lines = head.decode("ascii").split("\r\n")
        status = int(lines[0].split(" ")[1])
        headers = {}
        for line in lines[1:]:
            name, _, value = line.partition(":")
            headers[name.strip().lower()] = value.strip()
        return status, headers

    def send_frame(self, opcode: int, payload: bytes, fin: bool = True, mask: bool = True) -> None:
        self.send(encode_frame(opcode, payload, fin=fin, mask_key=os.urandom(4) if mask else None))

    def send_text(self, text: str) -> None:
        self.send_frame(OP_TEXT, text.encode("utf-8"))

    def send_json(self, value: dict) -> None:
        self.send_text(json.dumps(value))

    def _parse(self) -> tuple[int, bytes] | None:
        buffer = self.buffer
        if len(buffer) < 2:
            return None
        opcode = buffer[0] & 0x0F
        if buffer[1] & 0x80:
            raise AssertionError("server frames must not be masked")
        length = buffer[1] & 0x7F
        offset = 2
        if length == 126:
            if len(buffer) < 4:
                return None
            length = struct.unpack_from(">H", buffer, 2)[0]
            offset = 4
        elif length == 127:
            if len(buffer) < 10:
                return None
            length = struct.unpack_from(">Q", buffer, 2)[0]
            offset = 10
        if len(buffer) < offset + length:
            return None
        payload = bytes(buffer[offset:offset + length])
        del buffer[:offset + length]
        return opcode, payload

    def next_frame(self, timeout: float = 2.0) -> tuple[int, bytes] | None:
        found: list = []

        def ready() -> bool:
            frame = self._parse()
            if frame is not None:
                found.append(frame)
                return True
            return self.eof and len(self.buffer) == 0

        wait_until(ready, timeout=timeout, pump=self.pump)
        return found[0] if found else None

    def next_json(self, timeout: float = 2.0) -> dict | None:
        frame = self.next_frame(timeout)
        if frame is None or frame[0] != OP_TEXT:
            return None
        return json.loads(frame[1].decode("utf-8"))

    def expect_close(self, timeout: float = 2.0) -> int | None:
        """Read frames until a close frame; return its code (1005 for an empty body)."""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            frame = self.next_frame(max(0.05, end - time.monotonic()))
            if frame is None:
                return None
            opcode, payload = frame
            if opcode == OP_CLOSE:
                return struct.unpack(">H", payload[:2])[0] if len(payload) >= 2 else 1005
        return None

    def wait_eof(self, timeout: float = 2.0) -> bool:
        return wait_until(lambda: self.eof, timeout=timeout, pump=self.pump)


class FakeClock:
    """Shared monotonic (seconds) and wall (epoch ms) clocks for deterministic positions."""

    def __init__(self, monotonic: float = 1000.0, wall_ms: float = 1_700_000_000_000.0) -> None:
        self.now = monotonic
        self.wall = wall_ms

    def monotonic(self) -> float:
        return self.now

    def wall_ms(self) -> float:
        return self.wall

    def advance(self, seconds: float) -> None:
        self.now += seconds
        self.wall += seconds * 1000.0


def make_state(
    uri: str = "spotify:track:aaaaaaaaaaaaaaaaaaaaaa",
    *,
    title: str = "Song A",
    artist: str = "Artist A",
    album: str = "Album A",
    duration_ms: float = 200_000,
    position_ms: float = 1_000,
    playing: bool = True,
    liked: bool | None = False,
    image_url: str | None = None,
    media_type: str = "track",
    local: bool = False,
    clock: FakeClock | None = None,
) -> SpotifyState:
    clock = clock or FakeClock()
    return SpotifyState(
        uri=uri, title=title, artist=artist, album=album, duration_ms=duration_ms, position_ms=position_ms,
        is_playing=playing, liked=liked, image_url=image_url, media_type=media_type, is_local=local,
        sampled_at_ms=clock.wall, received_wall_ms=clock.wall, received=clock.now,
    )


def make_queue(uri: str = "spotify:track:aaaaaaaaaaaaaaaaaaaaaa", count: int = 3, total: int | None = None,
               title: str = "Next") -> SpotifyQueue:
    items = tuple(
        QueueItem(uri=f"spotify:track:{index:022d}", uid=f"uid-{index}", title=f"{title} {index}",
                  artist=f"Artist {index}", duration_ms=180_000 + index)
        for index in range(count)
    )
    return SpotifyQueue(uri=uri, items=items, total=count if total is None else total)


def state_message(**overrides) -> dict:
    """A valid extension ``state`` message."""
    message = {
        "type": "state",
        "uri": "spotify:track:aaaaaaaaaaaaaaaaaaaaaa",
        "title": "Song A",
        "artist": "Artist A",
        "album": "Album A",
        "durationMs": 200000,
        "positionMs": 1000,
        "isPlaying": True,
        "liked": False,
        "imageUrl": "https://i.scdn.co/image/ab67616d00001e02aaaaaaaaaaaaaaaaaaaaaaaa",
        "mediaType": "track",
        "isLocal": False,
        "ts": 1_700_000_000_000,
    }
    message.update(overrides)
    return message


def queue_message(count: int = 2, **overrides) -> dict:
    message = {
        "type": "queue",
        "uri": "spotify:track:aaaaaaaaaaaaaaaaaaaaaa",
        "items": [
            {"uri": f"spotify:track:{index:022d}", "uid": f"uid-{index}", "title": f"Song {index}",
             "artist": f"Artist {index}", "durationMs": 180000}
            for index in range(count)
        ],
        "total": count,
    }
    message.update(overrides)
    return message


class FakeBridge(QObject):
    """Stands in for SpotifyBridge in NowPlayingService tests."""

    stateChanged = pyqtSignal(object)
    queueChanged = pyqtSignal(object)
    connectionChanged = pyqtSignal(bool)

    def __init__(self) -> None:
        super().__init__()
        self.state: SpotifyState | None = None
        self.queue: SpotifyQueue | None = None
        self.connected = True
        self.commands: list[tuple[str, dict, Callable[[bool, str], None] | None]] = []
        self.transports: list[str] = []
        self.requests = 0

    def is_connected(self) -> bool:
        return self.connected

    def request_state(self) -> bool:
        self.requests += 1
        return self.connected

    def send_command(self, action: str, done=None, **fields) -> int | None:
        if not self.connected:
            return None
        self.commands.append((action, fields, done))
        return len(self.commands)

    def transport(self, action: str, done) -> None:
        self.transports.append(action)
        done("performed", f"Spotify: {action}")

    def push_state(self, state: SpotifyState | None) -> None:
        self.state = state
        self.stateChanged.emit(state)

    def push_queue(self, queue: SpotifyQueue | None) -> None:
        self.queue = queue
        self.queueChanged.emit(queue)


class Sink:
    """Collects what the service sends to the panel."""

    def __init__(self) -> None:
        self.messages: list[tuple[str, dict]] = []
        self.frames: list[bytes] = []
        self.accept = True

    def send_message(self, message_type: str, fields: dict) -> bool:
        self.messages.append((message_type, json.loads(json.dumps(fields))))
        return self.accept

    def send_binary(self, frame: bytes) -> bool:
        self.frames.append(bytes(frame))
        return self.accept

    def of_type(self, message_type: str) -> list[dict]:
        return [fields for kind, fields in self.messages if kind == message_type]

    def types(self) -> list[str]:
        return [kind for kind, _ in self.messages]

    def clear(self) -> None:
        self.messages.clear()
        self.frames.clear()
