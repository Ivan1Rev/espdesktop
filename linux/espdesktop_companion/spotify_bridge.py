"""Spotify pop-up, Spicetify side: the shared token, the local link and commands.

The Spicetify extension inside Spotify connects to ws://127.0.0.1:24848/spotify
(local_ws.py checks the Origin). Its first message, within 5 s, must be a
``hello`` carrying the token stored in ~/.config/espdesktop-companion/
spotify-token; the installer writes the same token into the extension. After
the ``welcome`` the extension streams ``state`` and ``queue`` messages and runs
the commands the companion sends (play/pause, next, previous, like, unlike,
play a queued song, seek, lyrics), answering each with a ``result``. A
``lyrics`` command is answered with a ``lyrics`` message (same id) before its
``result``; the bridge keeps the last 20 answers per track.

Nothing the extension sends is executed or used as a path: every message is
parsed strictly into the dataclasses below and bounded in size. When no
extension is connected, play/pause, next and previous fall back to
``playerctl -p spotify``.
"""
from __future__ import annotations

import hmac
import json
import math
import os
import re
import secrets
import shutil
import stat
import sys
import tempfile
import time
from collections import OrderedDict
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

from PyQt6.QtCore import QObject, QProcess, QProcessEnvironment, QTimer, pyqtSignal

from .config import config_directory
from .local_ws import (
    CLOSE_POLICY_VIOLATION,
    DEFAULT_PATH,
    DEFAULT_PORT,
    SPOTIFY_ORIGIN,
    LocalPeer,
    LocalWebSocketServer,
)
from .protocol import utf8_length

TOKEN_FILENAME = "spotify-token"
LINK_VERSION = 1
HELLO_TIMEOUT_MS = 5000
COMMAND_TIMEOUT_MS = 3000
# Spotify's lyrics (up to 6 s) and then LRCLIB (up to 6 s) in the extension.
LYRICS_TIMEOUT_MS = 15000
LYRICS_CACHE_ENTRIES = 20
MAX_LYRICS_LINES = 2000
MAX_LYRICS_TEXT_CHARS = 1024
LYRICS_SOURCES = frozenset(("spotify", "lrclib", "none"))
UNAVAILABLE_GRACE_MS = 5000
LISTEN_RETRY_MS = 30000
PLAYERCTL_TIMEOUT_MS = 2000
CLOSE_UNAUTHORIZED = 4001
MAX_INVALID_MESSAGES = 20

MAX_TOKEN_CHARS = 256
MAX_URI_BYTES = 1024
MAX_TEXT_BYTES = 4096
MAX_URL_BYTES = 2048
MAX_UID_BYTES = 256
MAX_ERROR_BYTES = 512
MAX_VERSION_BYTES = 128
MAX_MEDIA_TYPE_BYTES = 32
MAX_QUEUE_ITEMS = 10
MAX_QUEUE_TOTAL = 100000
MAX_DURATION_MS = 86_400_000
MAX_COMMAND_ID = 0x7FFFFFFF

MEDIA_TYPES = frozenset(("track", "episode", "ad", "unknown"))
COMMAND_ACTIONS = frozenset(("play_pause", "next", "previous", "like", "unlike", "play_queue_item", "seek", "lyrics"))
# action -> (playerctl verb, label)
TRANSPORT_ACTIONS: dict[str, tuple[str, str]] = {
    "play_pause": ("play-pause", "play/pause"),
    "next": ("next", "next track"),
    "previous": ("previous", "previous track"),
}
NOT_FOUND_ERRORS = frozenset(("stale_uri", "not_found", "not_in_queue", "no_track"))
# "unknown_action" is what the extension answers to a command it does not know
# (an extension older than the companion, for example before it learnt "seek").
NOT_ALLOWED_ERRORS = frozenset(
    ("not_likeable", "not_allowed", "restricted", "premium_required", "unknown_command", "unknown_action", "bad_uri")
)

_TOKEN = re.compile(r"[0-9a-f]{64}")
_SURROGATES = re.compile("[\ud800-\udfff]")
_CONTROL = re.compile("[\x00-\x1f\x7f-\x9f]")
_URI = re.compile(r"spotify:[^\s\x00-\x1f\x7f-\x9f]+")
_PRINTABLE_ASCII = re.compile(r"[\x21-\x7e]*")


def _default_log(message: str) -> None:
    print(f"espdesktop: {message}", file=sys.stderr, flush=True)


# -- token -----------------------------------------------------------------------


def token_path() -> Path:
    return config_directory() / TOKEN_FILENAME


def valid_token(value: object) -> bool:
    return isinstance(value, str) and _TOKEN.fullmatch(value) is not None


def read_token(path: str | os.PathLike[str] | None = None) -> str | None:
    """The saved token, or None when the file is missing or not 64 lowercase hex digits."""
    target = Path(path) if path is not None else token_path()
    raw = _read_regular_file(target, MAX_TOKEN_CHARS + 1)
    if raw is None:
        return None
    try:
        value = raw.decode("ascii").strip()
    except UnicodeDecodeError:
        return None
    return value if valid_token(value) else None


def _secure_directory(path: Path) -> None:
    path.mkdir(parents=True, exist_ok=True)
    try:
        path.chmod(0o700)
    except OSError:
        pass


_OPEN_FLAGS = os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0) | getattr(os, "O_NONBLOCK", 0) | getattr(os, "O_CLOEXEC", 0)


def _read_regular_file(path: Path, limit: int) -> bytes | None:
    """Read at most ``limit`` bytes from a regular file, never following a final
    symlink and never blocking on a FIFO or device. None when that fails."""
    try:
        descriptor = os.open(path, _OPEN_FLAGS)
    except OSError:
        return None
    try:
        if not stat.S_ISREG(os.fstat(descriptor).st_mode):
            return None
        return os.read(descriptor, limit)
    except OSError:
        return None
    finally:
        os.close(descriptor)


def _make_private(path: Path) -> None:
    """Tighten an existing token file to 0600 through its descriptor (no symlinks)."""
    try:
        descriptor = os.open(path, _OPEN_FLAGS)
    except OSError:
        return
    try:
        info = os.fstat(descriptor)
        if stat.S_ISREG(info.st_mode) and stat.S_IMODE(info.st_mode) & 0o077:
            os.fchmod(descriptor, 0o600)
    except OSError:
        pass
    finally:
        os.close(descriptor)


def load_or_create_token(path: str | os.PathLike[str] | None = None) -> str:
    """Read the token, creating it (32 random bytes as hex, mode 0600) on first use.

    A corrupt file is replaced. Two processes creating it at once agree on one
    token because the new file is linked into place only if none exists yet.
    """
    target = Path(path) if path is not None else token_path()
    existing = read_token(target)
    if existing is not None:
        _make_private(target)
        return existing
    _secure_directory(target.parent)
    corrupt = os.path.lexists(target)
    token = secrets.token_hex(32)
    descriptor, temporary = tempfile.mkstemp(prefix=".spotify-token-", dir=target.parent)
    try:
        with os.fdopen(descriptor, "w", encoding="ascii") as handle:
            handle.write(token + "\n")
            handle.flush()
            os.fsync(handle.fileno())
        os.chmod(temporary, 0o600)
        if corrupt:
            os.replace(temporary, target)
        else:
            try:
                os.link(temporary, target)
            except FileExistsError:
                winner = read_token(target)
                if winner is not None:
                    return winner
                os.replace(temporary, target)
            except OSError:
                os.replace(temporary, target)  # filesystems without hard links
    finally:
        try:
            os.unlink(temporary)
        except FileNotFoundError:
            pass
    return token


# -- message parsing ---------------------------------------------------------------


class MessageError(ValueError):
    """An extension message that does not match the link schema."""


@dataclass(frozen=True)
class Hello:
    token: str
    version: int
    spotify_version: str


@dataclass(frozen=True)
class SpotifyState:
    """One ``state`` message. ``uri`` is empty when Spotify has nothing loaded."""

    uri: str
    title: str
    artist: str
    album: str
    duration_ms: float
    position_ms: float
    is_playing: bool
    liked: bool | None
    image_url: str | None
    media_type: str
    is_local: bool
    sampled_at_ms: float  # the extension's ``ts``: epoch ms when position_ms was read
    received_wall_ms: float  # companion wall clock (epoch ms) when the message arrived
    received: float  # companion monotonic seconds when the message arrived


@dataclass(frozen=True)
class QueueItem:
    uri: str
    uid: str
    title: str
    artist: str
    duration_ms: float | None


@dataclass(frozen=True)
class SpotifyQueue:
    uri: str  # the track the queue follows
    items: tuple[QueueItem, ...]
    total: int


def _strict_object(pairs: list[tuple[str, object]]) -> dict:
    result: dict = {}
    for key, value in pairs:
        if key in result:
            raise MessageError(f"duplicate key {key!r}")
        result[key] = value
    return result


def _reject_constant(name: str) -> object:
    raise MessageError(f"non-finite number {name}")


def decode_message(text: str) -> dict:
    """Parse one message: a JSON object with a string ``type``, no duplicate keys, no NaN."""
    try:
        value = json.loads(text, object_pairs_hook=_strict_object, parse_constant=_reject_constant)
    except MessageError:
        raise
    except (ValueError, RecursionError) as error:
        raise MessageError("not valid JSON") from error
    if not isinstance(value, dict):
        raise MessageError("not a JSON object")
    if not isinstance(value.get("type"), str):
        raise MessageError("missing message type")
    return value


def clean_text(value: str) -> str:
    """Replace lone surrogates and control characters, then trim."""
    value = _SURROGATES.sub("�", value)
    value = _CONTROL.sub(" ", value)
    return value.strip()


def _require(message: dict, key: str) -> object:
    if key not in message:
        raise MessageError(f"missing {key}")
    return message[key]


def _string(message: dict, key: str, limit: int) -> str:
    value = _require(message, key)
    if not isinstance(value, str):
        raise MessageError(f"{key} must be a string")
    if len(value) > limit:
        raise MessageError(f"{key} is too long")
    cleaned = clean_text(value)
    if utf8_length(cleaned) > limit:
        raise MessageError(f"{key} is too long")
    return cleaned


def valid_uri(value: object) -> bool:
    return (
        isinstance(value, str)
        and len(value) <= MAX_URI_BYTES
        and _SURROGATES.search(value) is None
        and _URI.fullmatch(value) is not None
        and utf8_length(value) <= MAX_URI_BYTES
    )


def _uri(message: dict, key: str, allow_empty: bool) -> str:
    value = _require(message, key)
    if allow_empty and value in (None, ""):
        return ""
    if not valid_uri(value):
        raise MessageError(f"{key} must be a spotify: URI")
    assert isinstance(value, str)
    return value


def _number(message: dict, key: str, maximum: float | None = None, optional: bool = False) -> float | None:
    if optional and message.get(key) is None:
        return None
    value = _require(message, key)
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise MessageError(f"{key} must be a number")
    try:
        number = float(value)
    except OverflowError as error:
        raise MessageError(f"{key} is out of range") from error
    if not math.isfinite(number) or number < 0:
        raise MessageError(f"{key} is out of range")
    return min(number, maximum) if maximum is not None else number


def _boolean(message: dict, key: str, allow_none: bool = False) -> bool | None:
    value = _require(message, key)
    if value is None and allow_none:
        return None
    if not isinstance(value, bool):
        raise MessageError(f"{key} must be true or false")
    return value


def parse_hello(message: dict) -> Hello:
    if message.get("type") != "hello":
        raise MessageError("the first message must be hello")
    token = _require(message, "token")
    if not isinstance(token, str) or len(token) > MAX_TOKEN_CHARS or not _PRINTABLE_ASCII.fullmatch(token):
        raise MessageError("hello token is malformed")
    version = _require(message, "version")
    if isinstance(version, bool) or not isinstance(version, int):
        raise MessageError("hello version must be an integer")
    spotify_version = ""
    if message.get("spotifyVersion") is not None:
        spotify_version = _string(message, "spotifyVersion", MAX_VERSION_BYTES)
    return Hello(token=token, version=version, spotify_version=spotify_version)


def parse_state(message: dict, received_wall_ms: float, received: float) -> SpotifyState:
    if message.get("type") != "state":
        raise MessageError("not a state message")
    uri = _uri(message, "uri", allow_empty=True)
    image_url = _require(message, "imageUrl")
    if image_url is not None:
        image_url = _string(message, "imageUrl", MAX_URL_BYTES) or None
    media_type = _string(message, "mediaType", MAX_MEDIA_TYPE_BYTES)
    duration = _number(message, "durationMs", MAX_DURATION_MS)
    position = _number(message, "positionMs", MAX_DURATION_MS)
    sampled = _number(message, "ts")
    assert duration is not None and position is not None and sampled is not None
    playing = _boolean(message, "isPlaying")
    local = _boolean(message, "isLocal")
    assert playing is not None and local is not None
    return SpotifyState(
        uri=uri,
        title=_string(message, "title", MAX_TEXT_BYTES),
        artist=_string(message, "artist", MAX_TEXT_BYTES),
        album=_string(message, "album", MAX_TEXT_BYTES),
        duration_ms=duration,
        position_ms=position,
        is_playing=playing,
        liked=_boolean(message, "liked", allow_none=True),
        image_url=image_url,
        media_type=media_type if media_type in MEDIA_TYPES else "unknown",
        is_local=local,
        sampled_at_ms=sampled,
        received_wall_ms=received_wall_ms,
        received=received,
    )


def parse_queue(message: dict) -> SpotifyQueue:
    if message.get("type") != "queue":
        raise MessageError("not a queue message")
    uri = _uri(message, "uri", allow_empty=True)
    raw_items = _require(message, "items")
    if not isinstance(raw_items, list):
        raise MessageError("items must be a list")
    if len(raw_items) > MAX_QUEUE_ITEMS:
        raise MessageError(f"more than {MAX_QUEUE_ITEMS} queue items")
    items: list[QueueItem] = []
    for raw in raw_items:
        if not isinstance(raw, dict):
            raise MessageError("queue items must be objects")
        uid = _require(raw, "uid")
        if uid is None:
            uid = ""
        elif not isinstance(uid, str) or len(uid) > MAX_UID_BYTES or not _PRINTABLE_ASCII.fullmatch(uid):
            raise MessageError("queue item uid is malformed")
        items.append(
            QueueItem(
                uri=_uri(raw, "uri", allow_empty=False),
                uid=uid,
                title=_string(raw, "title", MAX_TEXT_BYTES),
                artist=_string(raw, "artist", MAX_TEXT_BYTES),
                duration_ms=_number(raw, "durationMs", MAX_DURATION_MS, optional=True),
            )
        )
    total = _require(message, "total")
    if isinstance(total, bool) or not isinstance(total, int) or total < 0:
        raise MessageError("total must be a non-negative integer")
    total = max(min(total, MAX_QUEUE_TOTAL), len(items))
    return SpotifyQueue(uri=uri, items=tuple(items), total=total)


@dataclass(frozen=True)
class LyricsReplyLine:
    t: int | None  # start in ms for synced lyrics
    text: str


@dataclass(frozen=True)
class LyricsReply:
    """One ``lyrics`` message: what the extension found for ``uri``."""

    command_id: int
    uri: str
    source: str  # "spotify", "lrclib" or "none"
    synced: bool
    lines: tuple[LyricsReplyLine, ...]


def parse_lyrics(message: dict) -> LyricsReply:
    if message.get("type") != "lyrics":
        raise MessageError("not a lyrics message")
    command_id = _require(message, "id")
    if isinstance(command_id, bool) or not isinstance(command_id, int) or not 1 <= command_id <= MAX_COMMAND_ID:
        raise MessageError("lyrics id is invalid")
    uri = _uri(message, "uri", allow_empty=False)
    source = _require(message, "source")
    if source not in LYRICS_SOURCES:
        raise MessageError("lyrics source is unknown")
    synced = _boolean(message, "synced")
    raw_lines = _require(message, "lines")
    if not isinstance(raw_lines, list) or len(raw_lines) > MAX_LYRICS_LINES:
        raise MessageError("lyrics lines must be a list of at most 2000")
    lines: list[LyricsReplyLine] = []
    for raw in raw_lines:
        if not isinstance(raw, dict):
            raise MessageError("lyrics lines must be objects")
        text = raw.get("text", "")
        if not isinstance(text, str) or len(text) > MAX_LYRICS_TEXT_CHARS:
            raise MessageError("lyrics text is malformed")
        t = None
        if raw.get("t") is not None:
            value = _number(raw, "t", MAX_DURATION_MS)
            t = int(value) if value is not None else None
        lines.append(LyricsReplyLine(t, clean_text(text)))
    if source == "none":
        lines = []
    return LyricsReply(command_id=command_id, uri=uri, source=source, synced=bool(synced) and bool(lines),
                       lines=tuple(lines))


def parse_result(message: dict) -> tuple[int, bool, str]:
    if message.get("type") != "result":
        raise MessageError("not a result message")
    command_id = _require(message, "id")
    if isinstance(command_id, bool) or not isinstance(command_id, int) or not 1 <= command_id <= MAX_COMMAND_ID:
        raise MessageError("result id is invalid")
    ok = _boolean(message, "ok")
    assert ok is not None
    error = ""
    if message.get("error") is not None:
        error = _string(message, "error", MAX_ERROR_BYTES)
    return command_id, ok, error


def _encode(message: dict) -> str:
    return json.dumps(message, ensure_ascii=False, separators=(",", ":"))


def command_status(ok: bool, error: str, action: str = "") -> tuple[str, str]:
    """Map an extension result to an action.result status and a log line."""
    label = TRANSPORT_ACTIONS.get(action, (action, action.replace("_", " ")))[1] if action else "the command"
    if ok:
        return "performed", f"Spotify: {label}"
    if error in NOT_FOUND_ERRORS:
        return "not_found", f"Spotify could not find that item ({error})."
    if error in NOT_ALLOWED_ERRORS:
        return "not_allowed", f"Spotify refused {label} ({error})."
    return "failed", f"Spotify did not complete {label} ({error or 'no reason given'})."


# -- bridge -------------------------------------------------------------------------


@dataclass
class _PendingCommand:
    peer: LocalPeer
    action: str
    done: Callable[[bool, str], None] | None
    timer: QTimer


class SpotifyBridge(QObject):
    """Owns the local link: authenticates the extension, tracks its state, sends commands.

    ``stateChanged`` carries a SpotifyState, or None once Spotify has been
    gone (no authenticated extension) for the grace period. ``queueChanged``
    carries a SpotifyQueue or None. ``connectionChanged`` follows whether an
    authenticated extension is connected right now.
    """

    stateChanged = pyqtSignal(object)
    queueChanged = pyqtSignal(object)
    connectionChanged = pyqtSignal(bool)

    def __init__(
        self,
        token_file: str | os.PathLike[str] | None = None,
        port: int = DEFAULT_PORT,
        *,
        server: LocalWebSocketServer | None = None,
        hello_timeout_ms: int = HELLO_TIMEOUT_MS,
        command_timeout_ms: int = COMMAND_TIMEOUT_MS,
        unavailable_grace_ms: int = UNAVAILABLE_GRACE_MS,
        listen_retry_ms: int = LISTEN_RETRY_MS,
        playerctl_program: str = "playerctl",
        playerctl_timeout_ms: int = PLAYERCTL_TIMEOUT_MS,
        wall_ms: Callable[[], float] | None = None,
        monotonic: Callable[[], float] | None = None,
        logger: Callable[[str], None] | None = None,
        parent: QObject | None = None,
    ) -> None:
        super().__init__(parent)
        self.token_file = Path(token_file) if token_file is not None else token_path()
        self._log_function = logger or _default_log
        self._wall_ms = wall_ms or (lambda: time.time() * 1000.0)
        self._monotonic = monotonic or time.monotonic
        self.server = server or LocalWebSocketServer(
            port, DEFAULT_PATH, (SPOTIFY_ORIGIN,), logger=self._log, parent=self
        )
        self.server.opened.connect(self._on_opened)
        self.server.textReceived.connect(self._on_text)
        self.server.closed.connect(self._on_closed)
        self._hello_timeout_ms = hello_timeout_ms
        self._command_timeout_ms = command_timeout_ms
        self._playerctl_program = playerctl_program
        self._playerctl_timeout_ms = playerctl_timeout_ms
        self._hello_timers: dict[int, QTimer] = {}
        self._authenticated: list[LocalPeer] = []
        self._invalid: dict[int, int] = {}
        self._pending: dict[int, _PendingCommand] = {}
        self._lyrics_cache: OrderedDict[str, LyricsReply] = OrderedDict()
        self._lyrics_replies: dict[int, LyricsReply] = {}
        self._lyrics_waiting: dict[str, list[Callable[[LyricsReply | None, str], None]]] = {}
        self._next_command = 0
        self._running = False
        self.state: SpotifyState | None = None
        self.queue: SpotifyQueue | None = None
        self.spotify_version = ""
        self._grace = QTimer(self)
        self._grace.setSingleShot(True)
        self._grace.setInterval(unavailable_grace_ms)
        self._grace.timeout.connect(self._grace_expired)
        self._retry = QTimer(self)
        self._retry.setSingleShot(True)
        self._retry.setInterval(listen_retry_ms)
        self._retry.timeout.connect(self._listen)

    # -- lifetime ---------------------------------------------------------------

    def start(self) -> bool:
        """Create the token if needed and listen; retries later if the port is busy."""
        self._running = True
        try:
            load_or_create_token(self.token_file)
        except OSError as error:
            self._log(f"Spotify link: could not create {self.token_file}: {error}")
        return self._listen()

    def stop(self) -> None:
        self._running = False
        self._retry.stop()
        self._grace.stop()
        for timer in self._hello_timers.values():
            timer.stop()
            timer.deleteLater()
        self._hello_timers.clear()
        self._fail_pending(None, "stopped")
        self.server.close()
        self._authenticated.clear()
        self._lyrics_replies.clear()
        self.state = None
        self.queue = None

    def is_listening(self) -> bool:
        return self.server.is_listening()

    def is_connected(self) -> bool:
        return self._active_peer() is not None

    def _listen(self) -> bool:
        try:
            if not self._running:
                return False
            if self.server.listen():
                self._log(f"Spotify link: listening on ws://127.0.0.1:{self.server.port}{DEFAULT_PATH}")
                return True
            self._retry.start()
            return False
        except Exception as error:  # noqa: BLE001 - also runs as a timer slot
            self._log(f"Spotify link: listen failed: {error!r}")
            return False

    def _active_peer(self) -> LocalPeer | None:
        """The most recently authenticated open peer; it owns state and commands."""
        for peer in reversed(self._authenticated):
            if peer.is_open:
                return peer
        return None

    # -- commands -----------------------------------------------------------------

    def request_state(self) -> bool:
        peer = self._active_peer()
        return peer is not None and peer.send_text(_encode({"type": "request_state"}))

    def send_command(
        self,
        action: str,
        done: Callable[[bool, str], None] | None = None,
        *,
        uri: str | None = None,
        item_uri: str | None = None,
        uid: str | None = None,
        index: int | None = None,
        position_ms: int | None = None,
        track: dict | None = None,
        timeout_ms: int | None = None,
    ) -> int | None:
        """Send a command to the extension. ``done(ok, error)`` runs once: on its
        result, after the 3 s timeout ("timeout") or when it disconnects. Returns
        the command id, or None (and never calls ``done``) when it was not sent.

        ``seek`` takes ``position_ms``: whole milliseconds from the start of the
        current item.
        """
        if action not in COMMAND_ACTIONS:
            return None
        peer = self._active_peer()
        if peer is None:
            return None
        message: dict = {"type": "command", "id": 0, "action": action}
        if action in ("like", "unlike"):
            if not valid_uri(uri):
                return None
            message["uri"] = uri
        elif action == "play_queue_item":
            if not valid_uri(item_uri) or isinstance(index, bool) or not isinstance(index, int) or index < 0:
                return None
            if uid is not None and (not isinstance(uid, str) or len(uid) > MAX_UID_BYTES):
                return None
            message.update({"itemUri": item_uri, "uid": uid or "", "index": index})
        elif action == "seek":
            if isinstance(position_ms, bool) or not isinstance(position_ms, int) or \
                    not 0 <= position_ms <= MAX_DURATION_MS:
                return None
            message["positionMs"] = position_ms
        elif action == "lyrics":
            # The track whose lyrics are wanted, with what LRCLIB needs.
            if not valid_uri(uri) or not isinstance(track, dict):
                return None
            message.update({"uri": uri, "title": str(track.get("title", ""))[:256],
                            "artist": str(track.get("artist", ""))[:256], "album": str(track.get("album", ""))[:256],
                            "durationMs": int(track.get("durationMs", 0) or 0)})
        self._next_command = self._next_command % MAX_COMMAND_ID + 1
        command_id = self._next_command
        message["id"] = command_id
        if not peer.send_text(_encode(message)):
            return None
        timer = QTimer(self)
        timer.setSingleShot(True)
        timer.setInterval(timeout_ms if timeout_ms is not None else self._command_timeout_ms)
        timer.timeout.connect(lambda command_id=command_id: self._finish_command(command_id, False, "timeout"))
        self._pending[command_id] = _PendingCommand(peer, action, done, timer)
        timer.start()
        return command_id

    def request_lyrics(
        self,
        uri: str,
        done: Callable[[LyricsReply | None, str], None],
        *,
        title: str = "",
        artist: str = "",
        album: str = "",
        duration_ms: float = 0,
        timeout_ms: int = LYRICS_TIMEOUT_MS,
    ) -> bool:
        """Ask the extension for a track's lyrics. ``done(reply, error)`` runs once:
        with the reply (a cached one runs before this returns), or with None and
        an error ("timeout", "unknown_action" from an extension that predates
        lyrics, ...). False (and ``done`` is never called) when nothing was sent."""
        cached = self._lyrics_cache.get(uri)
        if cached is not None:
            self._lyrics_cache.move_to_end(uri)
            done(cached, "")
            return True
        waiting = self._lyrics_waiting.get(uri)
        if waiting is not None:  # already asked: one request per track
            waiting.append(done)
            return True
        track = {"title": title, "artist": artist, "album": album,
                 "durationMs": int(min(max(duration_ms or 0, 0), MAX_DURATION_MS))}
        self._lyrics_waiting[uri] = [done]
        sent: list[int] = []

        def finished(ok: bool, error: str) -> None:
            reply = self._lyrics_replies.pop(sent[0], None) if sent else None
            if ok and reply is not None and reply.uri == uri:
                self._lyrics_cache[uri] = reply
                self._lyrics_cache.move_to_end(uri)
                while len(self._lyrics_cache) > LYRICS_CACHE_ENTRIES:
                    self._lyrics_cache.popitem(last=False)
                result, problem = reply, ""
            else:
                result, problem = None, error or "no lyrics message"
            for callback in self._lyrics_waiting.pop(uri, []):
                try:
                    callback(result, problem)
                except Exception as failure:  # noqa: BLE001
                    self._log(f"Spotify link: lyrics callback failed: {failure!r}")

        command_id = self.send_command("lyrics", finished, uri=uri, track=track, timeout_ms=timeout_ms)
        if command_id is None:
            self._lyrics_waiting.pop(uri, None)
            return False
        sent.append(command_id)
        return True

    def cached_lyrics(self, uri: str) -> LyricsReply | None:
        return self._lyrics_cache.get(uri)

    def transport(self, action: str, done: Callable[[str, str], None]) -> None:
        """Play/pause, next or previous: through the extension, else ``playerctl -p spotify``.

        ``done(status, detail)`` gets an action.result status. It may run before
        this returns (nothing to do) or later. A timed-out extension command is
        not retried through playerctl: the extension may have acted already.
        """
        if action not in TRANSPORT_ACTIONS:
            done("not_allowed", "Unknown Spotify control.")
            return
        if self._active_peer() is not None:
            if self.send_command(action, lambda ok, error: done(*command_status(ok, error, action))) is not None:
                return
        self._run_playerctl(action, done)

    def _finish_command(self, command_id: int, ok: bool, error: str) -> None:
        try:
            pending = self._pending.pop(command_id, None)
            if pending is None:
                return
            pending.timer.stop()
            pending.timer.deleteLater()
            if pending.done is not None:
                pending.done(ok, error)
        except Exception as failure:  # noqa: BLE001 - also runs as a timer slot
            self._log(f"Spotify link: command callback failed: {failure!r}")

    def _fail_pending(self, peer: LocalPeer | None, error: str) -> None:
        for command_id in [key for key, item in self._pending.items() if peer is None or item.peer is peer]:
            self._finish_command(command_id, False, error)

    # -- playerctl fallback ----------------------------------------------------------

    def _resolve_playerctl(self) -> str | None:
        program = self._playerctl_program
        if os.path.isabs(program):
            return program if os.access(program, os.X_OK) else None
        return shutil.which(program)

    def _run_playerctl(self, action: str, done: Callable[[str, str], None]) -> None:
        verb, label = TRANSPORT_ACTIONS[action]
        program = self._resolve_playerctl()
        if program is None:
            done("failed", "The Spotify extension is not connected and playerctl is not installed.")
            return
        process = QProcess(self)
        process.setProgram(program)
        process.setArguments(["-p", "spotify", verb])
        environment = QProcessEnvironment.systemEnvironment()
        environment.insert("LC_ALL", "C")
        process.setProcessEnvironment(environment)
        process.setStandardInputFile(QProcess.nullDevice())
        timer = QTimer(process)
        timer.setSingleShot(True)
        timer.setInterval(self._playerctl_timeout_ms)
        timer.timeout.connect(process.kill)
        finished = False

        def finish(status: str, detail: str) -> None:
            nonlocal finished
            if finished:
                return
            finished = True
            timer.stop()
            process.deleteLater()
            try:
                done(status, detail)
            except Exception as error:  # noqa: BLE001
                self._log(f"Spotify link: playerctl callback failed: {error!r}")

        def on_finished(exit_code: int, exit_status: QProcess.ExitStatus) -> None:
            try:
                if exit_status != QProcess.ExitStatus.NormalExit:
                    finish("failed", "playerctl timed out.")
                elif exit_code == 0:
                    finish("performed", f"Spotify: {label} (playerctl)")
                else:
                    error_text = bytes(process.readAllStandardError()).decode("utf-8", "replace")
                    if "No player" in error_text:
                        finish("not_found", "Spotify is not running.")
                    else:
                        finish("failed", f"playerctl could not send {label} to Spotify.")
            except Exception as error:  # noqa: BLE001
                finish("failed", f"playerctl failed: {error!r}")

        def on_error(error: QProcess.ProcessError) -> None:
            if error == QProcess.ProcessError.FailedToStart:
                finish("failed", "playerctl could not be started.")

        process.finished.connect(on_finished)
        process.errorOccurred.connect(on_error)
        process.start()
        timer.start()

    # -- server events -------------------------------------------------------------------

    def _on_opened(self, peer: LocalPeer) -> None:
        try:
            timer = QTimer(self)
            timer.setSingleShot(True)
            timer.setInterval(self._hello_timeout_ms)
            timer.timeout.connect(lambda peer=peer: self._hello_timeout(peer))
            self._hello_timers[peer.identifier] = timer
            timer.start()
        except Exception as error:  # noqa: BLE001 - PyQt aborts on exceptions escaping a slot
            self._log(f"Spotify link: could not track a new connection: {error!r}")
            peer.abort()

    def _drop_hello_timer(self, peer: LocalPeer) -> None:
        timer = self._hello_timers.pop(peer.identifier, None)
        if timer is not None:
            timer.stop()
            timer.deleteLater()

    def _hello_timeout(self, peer: LocalPeer) -> None:
        try:
            self._drop_hello_timer(peer)
            if peer not in self._authenticated and peer.is_open:
                self._log("Spotify link: no hello within 5 s; closing the connection")
                peer.close(CLOSE_UNAUTHORIZED, "hello required")
        except Exception as error:  # noqa: BLE001
            self._log(f"Spotify link: hello timeout failed: {error!r}")

    def _on_text(self, peer: LocalPeer, text: str) -> None:
        try:
            if peer in self._authenticated:
                self._handle_message(peer, text)
            else:
                self._authenticate(peer, text)
        except Exception as error:  # noqa: BLE001
            self._log(f"Spotify link: message handling failed: {error!r}")

    def _authenticate(self, peer: LocalPeer, text: str) -> None:
        self._drop_hello_timer(peer)
        try:
            hello = parse_hello(decode_message(text))
        except MessageError as error:
            self._log(f"Spotify link: refused the extension: {error}")
            peer.close(CLOSE_UNAUTHORIZED, "hello required")
            return
        # Read the file each time so a reinstalled extension works without a restart.
        expected = read_token(self.token_file)
        if expected is None or not hmac.compare_digest(hello.token.encode("ascii"), expected.encode("ascii")):
            self._log("Spotify link: the extension sent a wrong token (run the installer again)")
            peer.close(CLOSE_UNAUTHORIZED, "invalid token")
            return
        if hello.version != LINK_VERSION:
            self._log(f"Spotify link: the extension speaks version {hello.version}, expected {LINK_VERSION}")
            peer.close(CLOSE_UNAUTHORIZED, "unsupported version")
            return
        if not peer.send_text(_encode({"type": "welcome", "version": LINK_VERSION})):
            peer.abort()
            return
        was_connected = self.is_connected()
        self._authenticated.append(peer)
        self.spotify_version = hello.spotify_version
        self._grace.stop()
        self._log(f"Spotify link: extension connected (Spotify {hello.spotify_version or 'version unknown'})")
        if not was_connected:
            self.connectionChanged.emit(True)

    def _handle_message(self, peer: LocalPeer, text: str) -> None:
        kind = "?"
        try:
            message = decode_message(text)
            kind = str(message["type"])[:32]
            if kind == "state":
                state = parse_state(message, self._wall_ms(), self._monotonic())
                if peer is self._active_peer():
                    self.state = state
                    self.stateChanged.emit(state)
            elif kind == "queue":
                queue = parse_queue(message)
                if peer is self._active_peer():
                    self.queue = queue
                    self.queueChanged.emit(queue)
            elif kind == "lyrics":
                reply = parse_lyrics(message)
                pending = self._pending.get(reply.command_id)
                if pending is not None and pending.peer is peer and pending.action == "lyrics":
                    self._lyrics_replies[reply.command_id] = reply
            elif kind == "result":
                command_id, ok, error = parse_result(message)
                pending = self._pending.get(command_id)
                if pending is not None and pending.peer is peer:
                    self._finish_command(command_id, ok, error)
            # A repeated hello and unknown types are ignored, for forward compatibility.
            self._invalid.pop(peer.identifier, None)
        except MessageError as error:
            count = self._invalid.get(peer.identifier, 0) + 1
            self._invalid[peer.identifier] = count
            if count <= 3 or count % 50 == 0:
                self._log(f"Spotify link: ignored an invalid {kind} message: {error}")
            if count > MAX_INVALID_MESSAGES:
                peer.close(CLOSE_POLICY_VIOLATION, "too many invalid messages")

    def _on_closed(self, peer: LocalPeer, code: int, reason: str) -> None:
        try:
            self._drop_hello_timer(peer)
            self._invalid.pop(peer.identifier, None)
            if peer not in self._authenticated:
                return
            was_active = self._authenticated[-1] is peer
            self._authenticated.remove(peer)
            self._fail_pending(peer, "disconnected")
            self._log(f"Spotify link: extension disconnected ({code})")
            if self._active_peer() is not None:
                if was_active:
                    self.request_state()
                return
            self.connectionChanged.emit(False)
            if self._running:
                self._grace.start()
        except Exception as error:  # noqa: BLE001
            self._log(f"Spotify link: disconnect handling failed: {error!r}")

    def _grace_expired(self) -> None:
        try:
            if self._active_peer() is not None:
                return
            if self.state is not None:
                self.state = None
                self.stateChanged.emit(None)
            if self.queue is not None:
                self.queue = None
                self.queueChanged.emit(None)
        except Exception as error:  # noqa: BLE001
            self._log(f"Spotify link: could not mark Spotify unavailable: {error!r}")

    def _log(self, message: str) -> None:
        try:
            self._log_function(message)
        except Exception:  # noqa: BLE001
            pass
