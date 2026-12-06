"""Spotify pop-up, display side: now_playing messages, album art and spotify.* actions.

The custom display firmware lists ``now_playing_popup`` in the optional
auth.accepted ``features`` field and gives its cover size in ``artworkSide``.
Only then does this module send anything, so stock firmware never sees it.

* now_playing reuses the contract message with optional appended fields
  (``liked``, ``upNext``, ``upNextTotal``). The generation changes only when the
  track URI changes or playback becomes unavailable; the last five
  generations are remembered so ``spotify.like.<generation>`` likes the song
  the user saw even if the track just changed.
* Album art is downloaded from https://i.scdn.co only, centre-cropped and
  scaled to artworkSide, and sent as a baseline JPEG with the exact pre-#350
  artwork.* flow (macOS CompanionConnection and firmware companion.cpp at
  3c1595693^): artwork.begin, then one binary chunk per artwork.ack, then
  artwork.end after the ack for the last chunk. The one change: every binary
  artwork frame starts with ``ARTW``, then the big-endian generation and
  offset, then up to artworkChunkBytes of JPEG. ``ICON`` frames stay app icons,
  and the two transfers never overlap (BinaryTransferSlot).
* Panel taps arrive as action.invoke ids ``spotify.play_pause``,
  ``spotify.next``, ``spotify.previous``, ``spotify.like.<g>``,
  ``spotify.unlike.<g>``, ``spotify.queue.<g>.<index>`` and
  ``spotify.seek.<g>.<ms>``.
* Lyrics (V2 phase P5): a panel that also lists ``now_playing_lyrics`` asks with
  ``spotify.lyrics.<g>``; the extension fetches them and lyrics.py turns them
  into ``now_playing.lyrics`` frames (sent only after such a request).
* Any player (phase N15): ``bridge`` is a music.MusicHub, which follows the
  Spotify extension or any MPRIS player (SoundCloud, YouTube Music, Apple
  Music in a browser, Tidal, VLC...). The spotify.* action ids stay (they are
  the panel's); the hub sends them to the player the display shows.
  ``applicationIdentifier`` / ``applicationName`` name the source and the
  optional ``controls`` list says what the player offers. Covers of other
  players come from their ``mpris:artUrl`` (https, file:// or data:, same size
  limits), lyrics from LRCLIB (lrclib.py).
"""
from __future__ import annotations

import hashlib
import json
import re
import struct
import sys
import time
from collections import OrderedDict
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable, Iterable, Sequence
from urllib.parse import urlsplit

from PyQt6.QtCore import QBuffer, QByteArray, QIODevice, QObject, QSize, Qt, QTimer, QUrl, pyqtSignal
from PyQt6.QtGui import QImage, QImageReader, QImageWriter, QPainter
from PyQt6.QtNetwork import QNetworkAccessManager, QNetworkReply, QNetworkRequest

from .protocol import (
    MAXIMUM_TEXT_FRAME_BYTES,
    PROTOCOL_VERSION,
    bound,
    default_contract_path,
    sha256_hex,
    utf8_length,
)
from . import lyrics as lyrics_text
from .spotify_bridge import QueueItem, SpotifyQueue, SpotifyState, command_status
from .music import PlayerState

FEATURE = "now_playing_popup"
APPLICATION_ID = "spotify"
APPLICATION_NAME = "Spotify"

DEFAULT_ARTWORK_SIDE = 220
MIN_ARTWORK_SIDE = 64
MAX_ARTWORK_SIDE = 480
DEFAULT_ARTWORK_CHUNK_BYTES = 12288
DEFAULT_MAXIMUM_ARTWORK_BYTES = 262144
MIN_ARTWORK_BYTES = 12  # the firmware refuses a smaller artwork.begin
ARTWORK_MAGIC = b"ARTW"
ARTWORK_HEADER_BYTES = 12
ARTWORK_TIMEOUT_MS = 12000
ARTWORK_HOST = "i.scdn.co"
MAX_ART_URL_BYTES = 8192
CONTROL_NAMES = ("play_pause", "next", "previous", "seek", "like", "queue", "lyrics", "shuffle")
MAX_ARTWORK_DOWNLOAD_BYTES = 2 * 1024 * 1024
ARTWORK_DOWNLOAD_TIMEOUT_MS = 5000
ARTWORK_REFETCH_DELAY_S = 10.0  # after a failed download, on artwork.request
ARTWORK_RETRY_S = 30.0  # after a failed download, on a later state update
ARTWORK_CACHE_ENTRIES = 8
JPEG_QUALITIES = (85, 75, 65, 55, 45, 35)
MAX_IMAGE_SIDE = 8192
MAX_IMAGE_PIXELS = 4096 * 4096
DECODE_LIMIT_SIDE = 2048

RESYNC_INTERVAL_MS = 15000
SEEK_THRESHOLD_MS = 1500
MAX_SAMPLE_AGE_MS = 15000
MAX_GENERATIONS = 5
MAX_GENERATION = 0xFFFFFFFF
MAX_UP_NEXT = 10
MAX_UP_NEXT_TOTAL = 100000
UP_NEXT_ID_BYTES = 32
UP_NEXT_TEXT_BYTES = 128
NOW_PLAYING_TEXT_BYTES = 256
MAX_DURATION_MS = 86_400_000
MAX_FEATURES = 16

_FEATURE = re.compile(r"[a-z0-9][a-z0-9._-]{0,31}")
_SURROGATES = re.compile("[\ud800-\udfff]")
_CONTROL = re.compile("[\x00-\x1f\x7f-\x9f]")
_ACTION = re.compile(
    r"spotify\.(?:"
    r"(?P<transport>play_pause|next|previous)"
    r"|(?P<like>like|unlike)\.(?P<like_generation>[1-9][0-9]{0,9})"
    r"|queue\.(?P<queue_generation>[1-9][0-9]{0,9})\.(?P<index>0|[1-9][0-9]?)"
    r"|seek\.(?P<seek_generation>[1-9][0-9]{0,9})\.(?P<seek_ms>0|[1-9][0-9]{0,7})"
    r"|lyrics\.(?P<lyrics_generation>[1-9][0-9]{0,9})"
    r")"
)

SendMessage = Callable[[str, dict], bool]
SendBinary = Callable[[bytes], bool]
ActionDone = Callable[[str, str], None]


def _default_log(message: str) -> None:
    print(f"espdesktop: {message}", file=sys.stderr, flush=True)


# -- session and contract helpers -----------------------------------------------------


@dataclass(frozen=True)
class SessionFeatures:
    features: frozenset[str]
    artwork_side: int | None

    @property
    def popup(self) -> bool:
        return FEATURE in self.features

    @property
    def lyrics(self) -> bool:
        return self.popup and lyrics_text.FEATURE in self.features


def parse_session_features(message: dict) -> SessionFeatures:
    """Read the optional auth.accepted ``features`` and ``artworkSide`` fields.

    Anything malformed counts as absent, which keeps stock firmware (which
    sends neither) on the old behaviour.
    """
    features: set[str] = set()
    raw = message.get("features")
    if isinstance(raw, list) and len(raw) <= MAX_FEATURES:
        for item in raw:
            if isinstance(item, str) and _FEATURE.fullmatch(item):
                features.add(item)
    side = message.get("artworkSide")
    if isinstance(side, bool) or not isinstance(side, int) or not MIN_ARTWORK_SIDE <= side <= MAX_ARTWORK_SIDE:
        side = None
    return SessionFeatures(frozenset(features), side)


def contract_artwork_chunk_bytes(path: str | Path | None = None) -> int:
    """artworkChunkBytes from the Companion contract (Protocol does not load it)."""
    try:
        data = json.loads(Path(path or default_contract_path()).read_text(encoding="utf-8"))
        value = data["protocol"]["artworkChunkBytes"]
    except (OSError, ValueError, KeyError, TypeError):
        return DEFAULT_ARTWORK_CHUNK_BYTES
    if isinstance(value, bool) or not isinstance(value, int) or not 1 <= value <= 65536:
        return DEFAULT_ARTWORK_CHUNK_BYTES
    return value


# -- message building ----------------------------------------------------------------


def clean_text(value: str, maximum_bytes: int) -> str:
    """Display text: no control characters or lone surrogates, single spaces,
    cut to ``maximum_bytes`` of UTF-8 without splitting a code point."""
    value = _SURROGATES.sub("�", value)
    value = _CONTROL.sub(" ", value)
    value = " ".join(value.split())
    return bound(value, maximum_bytes).rstrip()


def lyrics_possible(state: SpotifyState | None) -> bool:
    """Spotify: catalogue tracks only (not local files, podcasts or ads). Other
    players: any song with a title (LRCLIB is asked by title and artist)."""
    if isinstance(state, PlayerState):
        return bool(state.uri and state.title)
    return likeable(state)


def likeable(state: SpotifyState | None) -> bool:
    """Only Spotify catalogue tracks have a heart (not episodes, ads or local files)."""
    return (
        state is not None
        and not isinstance(state, PlayerState)
        and state.uri.startswith("spotify:track:")
        and not state.is_local
        and state.media_type in ("track", "unknown")
    )


def current_position_ms(state: SpotifyState, now: float) -> float:
    """Position at monotonic time ``now``: the sampled position plus the time
    since the extension sampled it (``ts``) while playing."""
    position = state.position_ms
    if state.is_playing:
        position += min(max(state.received_wall_ms - state.sampled_at_ms, 0.0), MAX_SAMPLE_AGE_MS)
        position += max(0.0, now - state.received) * 1000.0
    limit = MAX_DURATION_MS
    if state.duration_ms > 0:
        limit = min(state.duration_ms, MAX_DURATION_MS)
    return min(max(position, 0.0), limit)


def presentation(state: SpotifyState) -> tuple[str, str, str]:
    """Title, artist and album as the pop-up shows them ("Artist · Album")."""
    title = clean_text(state.title, NOW_PLAYING_TEXT_BYTES)
    artist = clean_text(state.artist, NOW_PLAYING_TEXT_BYTES)
    album = clean_text(state.album, NOW_PLAYING_TEXT_BYTES)
    if state.media_type == "ad" and not title:
        title = "Advertisement"
    if album and artist and album.casefold() == artist.casefold():
        album = ""  # podcasts report the show as both; avoid "Show · Show"
    return title, artist, album


def up_next_id(index: int, item: QueueItem) -> str:
    """An opaque row id (20 hex digits), unique within one list."""
    return hashlib.sha256(f"{index}\x1f{item.uid}\x1f{item.uri}".encode("utf-8")).hexdigest()[:20]


def up_next_entries(items: Sequence[QueueItem]) -> list[dict]:
    entries: list[dict] = []
    for index, item in enumerate(items[:MAX_UP_NEXT]):
        entry: dict = {
            "id": up_next_id(index, item),
            "title": clean_text(item.title, UP_NEXT_TEXT_BYTES),
            "artist": clean_text(item.artist, UP_NEXT_TEXT_BYTES),
        }
        if item.duration_ms is not None:
            entry["durationMs"] = int(round(min(max(item.duration_ms, 0.0), MAX_DURATION_MS)))
        entries.append(entry)
    return entries


def spotify_controls(state: SpotifyState) -> list[str]:
    """What the extension's Spotify offers for this song."""
    controls = ["play_pause", "next", "previous", "seek"]
    if likeable(state):
        controls.append("like")
    controls.append("queue")
    if lyrics_possible(state):
        controls.append("lyrics")
    return controls


def build_now_playing(
    state: SpotifyState | None,
    queue: SpotifyQueue | None,
    generation: int,
    *,
    has_artwork: bool,
    now: float,
    controls: Sequence[str] | None = None,
) -> dict:
    """now_playing fields (without artworkSHA256, which the transfer decides).

    No state means Spotify is unavailable (closed); a state without a URI means
    it is open with nothing loaded ("stopped"). upNext is included only when
    the queue belongs to the current track.
    """
    source_id, source = APPLICATION_ID, APPLICATION_NAME
    if isinstance(state, PlayerState):
        source_id = bound(state.source_id or "mpris", NOW_PLAYING_TEXT_BYTES)
        source = clean_text(state.source_name or "Music", NOW_PLAYING_TEXT_BYTES)
    fields: dict = {
        "generation": generation,
        "applicationIdentifier": source_id,
        "applicationName": source,
    }
    if state is None or not state.uri:
        fields.update(
            {
                "contentIdentifier": "",
                "title": "",
                "artist": "",
                "album": "",
                "state": "unavailable" if state is None else "stopped",
                "durationMs": 0,
                "positionMs": 0,
                "playbackRate": 0,
                "hasArtwork": False,
            }
        )
        return fields
    title, artist, album = presentation(state)
    playing = state.is_playing
    fields.update(
        {
            "contentIdentifier": bound(state.uri, NOW_PLAYING_TEXT_BYTES),
            "title": title,
            "artist": artist,
            "album": album,
            "state": "playing" if playing else "paused",
            "durationMs": int(round(min(max(state.duration_ms, 0.0), MAX_DURATION_MS))),
            "positionMs": int(round(current_position_ms(state, now))),
            "playbackRate": 1 if playing else 0,
            "hasArtwork": bool(has_artwork),
        }
    )
    if likeable(state) and isinstance(state.liked, bool):
        fields["liked"] = state.liked
    if queue is not None and queue.uri == state.uri and not isinstance(state, PlayerState):
        fields["upNext"] = up_next_entries(queue.items)
        fields["upNextTotal"] = max(0, min(queue.total, MAX_UP_NEXT_TOTAL))
    if controls is None:
        controls = state.controls + (("lyrics",) if lyrics_possible(state) else ()) \
            if isinstance(state, PlayerState) else spotify_controls(state)
    fields["controls"] = [name for name in CONTROL_NAMES if name in set(controls)]
    return fields


def _text_ok(value: object, minimum: int, maximum: int) -> bool:
    if not isinstance(value, str) or "\x00" in value or _SURROGATES.search(value):
        return False
    return minimum <= utf8_length(value) <= maximum


def validate_extension_fields(fields: dict) -> bool:
    """Check the optional appended now_playing fields against the extended contract.

    The companion-platform contract does not declare them, so Protocol.validate
    ignores them; this mirrors the fork's declaration.
    """
    if "liked" in fields and not isinstance(fields["liked"], bool):
        return False
    if "controls" in fields:
        controls = fields["controls"]
        if not isinstance(controls, list) or len(controls) > 8 or \
                any(item not in CONTROL_NAMES for item in controls) or len(set(controls)) != len(controls):
            return False
    if "upNextTotal" in fields:
        total = fields["upNextTotal"]
        if isinstance(total, bool) or not isinstance(total, int) or not 0 <= total <= MAX_UP_NEXT_TOTAL:
            return False
    if "upNext" in fields:
        rows = fields["upNext"]
        if not isinstance(rows, list) or len(rows) > MAX_UP_NEXT:
            return False
        for row in rows:
            if not isinstance(row, dict) or not {"id", "title", "artist"} <= set(row) <= {
                "id", "title", "artist", "durationMs"
            }:
                return False
            if not _text_ok(row["id"], 1, UP_NEXT_ID_BYTES):
                return False
            if not _text_ok(row["title"], 0, UP_NEXT_TEXT_BYTES) or not _text_ok(row["artist"], 0, UP_NEXT_TEXT_BYTES):
                return False
            if "durationMs" in row:
                duration = row["durationMs"]
                if isinstance(duration, bool) or not isinstance(duration, (int, float)):
                    return False
                if not 0 <= duration <= MAX_DURATION_MS:
                    return False
    return True


def encoded_size(message_type: str, fields: dict) -> int:
    message = {"protocol": PROTOCOL_VERSION, "type": message_type, **fields}
    return len(json.dumps(message, ensure_ascii=False, separators=(",", ":")).encode("utf-8"))


# -- album art -----------------------------------------------------------------------


class ArtworkError(ValueError):
    pass


@dataclass(frozen=True)
class Artwork:
    jpeg: bytes
    sha256: str
    side: int


def artwork_url_allowed(
    url: object,
    *,
    scheme: str = "https",
    host: str = ARTWORK_HOST,
    port: int | None = None,
) -> bool:
    """Only https://i.scdn.co/... (no credentials, no other port) may be fetched."""
    if not isinstance(url, str) or not url or len(url) > 2048:
        return False
    if any(ord(char) <= 0x20 or ord(char) >= 0x7F or char == "\\" for char in url):
        return False
    try:
        parsed = urlsplit(url)
        actual_port = parsed.port
    except ValueError:
        return False
    if parsed.scheme != scheme or parsed.hostname != host or parsed.username is not None or parsed.password is not None:
        return False
    if port is None:
        if actual_port not in (None, 443 if scheme == "https" else 80):
            return False
    elif actual_port != port:
        return False
    if not (parsed.path.startswith("/") and len(parsed.path) > 1):
        return False
    # Qt does the actual request: make sure its parser sees the same origin.
    qurl = QUrl(url, QUrl.ParsingMode.StrictMode)
    expected_port = port if port is not None else -1
    return (
        qurl.isValid()
        and qurl.scheme() == scheme
        and qurl.host() == host
        and not qurl.userInfo()
        and qurl.port() in (expected_port, *((443,) if port is None and scheme == "https" else ()))
    )


def open_artwork_url_allowed(url: object) -> bool:
    """Covers of other players (phase N15): https from a named public host (no
    address literal, no local name, no credentials, standard port), a local
    file:// path, or a data: image."""
    if not isinstance(url, str) or not url or len(url) > MAX_ART_URL_BYTES:
        return False
    if url.startswith("data:image/"):
        return ";base64," in url[:64]
    if any(ord(char) <= 0x20 or ord(char) == 0x7F or char == "\\" for char in url):
        return False
    try:
        parsed = urlsplit(url)
        port = parsed.port
    except ValueError:
        return False
    if parsed.scheme == "file":
        return parsed.netloc in ("", "localhost") and parsed.path.startswith("/")
    host = (parsed.hostname or "").lower()
    if parsed.scheme != "https" or not host or parsed.username is not None or parsed.password is not None:
        return False
    if port not in (None, 443) or "." not in host or host.endswith((".local", ".lan", ".home.arpa", ".internal")):
        return False
    if host.replace(".", "").isdigit() or ":" in host or host == "localhost":
        return False
    return True


def read_local_artwork(url: str, max_bytes: int = MAX_ARTWORK_DOWNLOAD_BYTES) -> bytes:
    """The bytes of a file:// or data: cover (raises ArtworkError)."""
    import base64
    import os
    from urllib.parse import unquote

    if url.startswith("data:"):
        try:
            data = base64.b64decode(url.split(";base64,", 1)[1], validate=False)
        except (ValueError, IndexError) as error:
            raise ArtworkError("the data: image is invalid") from error
        if len(data) > max_bytes:
            raise ArtworkError("the image is larger than 2 MB")
        return data
    path = unquote(urlsplit(url).path)
    try:
        info = os.stat(path)
        if not os.path.isfile(path) or info.st_size > max_bytes:
            raise ArtworkError("the cover file is missing or larger than 2 MB")
        with open(path, "rb") as handle:
            data = handle.read(max_bytes + 1)
    except OSError as error:
        raise ArtworkError(f"the cover file cannot be read: {error.strerror or error}") from error
    if len(data) > max_bytes:
        raise ArtworkError("the image is larger than 2 MB")
    return data


def sniff_image_format(data: bytes) -> bytes | None:
    """Decode only JPEG, PNG or WebP; never let Qt guess among its many plugins."""
    if data[:3] == b"\xff\xd8\xff":
        return b"jpeg"
    if data[:8] == b"\x89PNG\r\n\x1a\n":
        return b"png"
    if len(data) >= 12 and data[:4] == b"RIFF" and data[8:12] == b"WEBP":
        return b"webp"
    return None


def encode_jpeg(image: QImage, quality: int) -> bytes:
    """Baseline (not progressive, not optimised) JPEG."""
    array = QByteArray()
    buffer = QBuffer(array)
    buffer.open(QIODevice.OpenModeFlag.WriteOnly)
    writer = QImageWriter(buffer, b"jpeg")
    writer.setQuality(quality)
    writer.setOptimizedWrite(False)
    writer.setProgressiveScanWrite(False)
    ok = writer.write(image)
    buffer.close()
    return bytes(array) if ok else b""


def process_artwork(data: bytes, side: int, maximum_bytes: int) -> Artwork:
    """Centre-crop to a square, scale to ``side`` (smooth) and encode a baseline JPEG
    at quality 85, lowering the quality until it fits ``maximum_bytes``."""
    if not MIN_ARTWORK_SIDE <= side <= MAX_ARTWORK_SIDE:
        raise ArtworkError("unsupported artwork size")
    if not data or len(data) > MAX_ARTWORK_DOWNLOAD_BYTES:
        raise ArtworkError("image is empty or too large")
    image_format = sniff_image_format(data)
    if image_format is None or image_format not in {bytes(item) for item in QImageReader.supportedImageFormats()}:
        raise ArtworkError("not a JPEG, PNG or WebP image")
    buffer = QBuffer()
    buffer.setData(QByteArray(data))
    buffer.open(QIODevice.OpenModeFlag.ReadOnly)
    reader = QImageReader(buffer, image_format)
    reader.setAutoDetectImageFormat(False)
    reader.setDecideFormatFromContent(False)
    reader.setAutoTransform(True)
    size = reader.size()
    width, height = size.width(), size.height()
    if width <= 0 or height <= 0 or width > MAX_IMAGE_SIDE or height > MAX_IMAGE_SIDE or width * height > MAX_IMAGE_PIXELS:
        raise ArtworkError("image dimensions are invalid or too large")
    if max(width, height) > DECODE_LIMIT_SIDE:
        factor = DECODE_LIMIT_SIDE / max(width, height)
        reader.setScaledSize(QSize(max(1, round(width * factor)), max(1, round(height * factor))))
    image = reader.read()
    buffer.close()
    if image.isNull():
        raise ArtworkError(f"image could not be decoded: {reader.errorString()}")
    square = min(image.width(), image.height())
    image = image.copy((image.width() - square) // 2, (image.height() - square) // 2, square, square)
    image = image.scaled(side, side, Qt.AspectRatioMode.IgnoreAspectRatio, Qt.TransformationMode.SmoothTransformation)
    if image.hasAlphaChannel():
        canvas = QImage(side, side, QImage.Format.Format_RGB32)
        canvas.fill(Qt.GlobalColor.black)
        painter = QPainter(canvas)
        painter.drawImage(0, 0, image)
        painter.end()
        image = canvas
    image = image.convertToFormat(QImage.Format.Format_RGB888)
    for quality in JPEG_QUALITIES:
        jpeg = encode_jpeg(image, quality)
        if jpeg and MIN_ARTWORK_BYTES <= len(jpeg) <= maximum_bytes:
            break
    else:
        raise ArtworkError("the JPEG does not fit the display's artwork limit")
    if jpeg[:2] != b"\xff\xd8" or jpeg[-2:] != b"\xff\xd9":
        raise ArtworkError("the JPEG encoder produced an invalid file")
    return Artwork(jpeg=jpeg, sha256=sha256_hex(jpeg), side=side)


@dataclass(frozen=True)
class FetchResult:
    token: int
    url: str
    side: int
    artwork: Artwork | None
    error: str = ""


@dataclass
class _FetchJob:
    token: int
    url: str
    side: int
    maximum_bytes: int
    reply: QNetworkReply
    data: bytearray = field(default_factory=bytearray)
    error: str = ""
    cancelled: bool = False
    emitted: bool = False


class ArtworkFetcher(QObject):
    """Downloads one cover at a time (newest wins) and turns it into a JPEG.

    Only URLs that pass ``artwork_url_allowed`` are requested; redirects are
    followed only to the same origin, the body is capped at 2 MB and the
    whole download at 5 s. ``finished`` carries a FetchResult.
    """

    finished = pyqtSignal(object)

    def __init__(
        self,
        network: QNetworkAccessManager | None = None,
        *,
        allowed_scheme: str = "https",
        allowed_host: str = ARTWORK_HOST,
        allowed_port: int | None = None,
        max_download_bytes: int = MAX_ARTWORK_DOWNLOAD_BYTES,
        timeout_ms: int = ARTWORK_DOWNLOAD_TIMEOUT_MS,
        open_sources: bool = False,
        logger: Callable[[str], None] | None = None,
        parent: QObject | None = None,
    ) -> None:
        super().__init__(parent)
        self._open = open_sources
        self._network = network or QNetworkAccessManager(self)
        self._scheme = allowed_scheme
        self._host = allowed_host
        self._port = allowed_port
        self._max_download = max_download_bytes
        self._timeout_ms = timeout_ms
        self._log_function = logger or _default_log
        self._job: _FetchJob | None = None
        self._next_token = 0

    def allowed(self, url: object) -> bool:
        if artwork_url_allowed(url, scheme=self._scheme, host=self._host, port=self._port):
            return True
        return self._open and open_artwork_url_allowed(url)

    @property
    def busy(self) -> bool:
        return self._job is not None

    def fetch(self, url: str, side: int, maximum_bytes: int) -> int | None:
        """Start a download, cancelling any earlier one. None if the URL is refused."""
        self.cancel()
        if not self.allowed(url):
            return None
        self._next_token += 1
        if url.startswith(("file:", "data:")):
            # A local cover: read and convert now, answer from the event loop.
            token = self._next_token
            try:
                result = FetchResult(token, url, side, process_artwork(read_local_artwork(url, self._max_download),
                                                                       side, maximum_bytes))
            except ArtworkError as error:
                result = FetchResult(token, url, side, None, str(error))
            QTimer.singleShot(0, lambda: self.finished.emit(result))
            return token
        request = QNetworkRequest(QUrl(url))
        request.setAttribute(
            QNetworkRequest.Attribute.RedirectPolicyAttribute,
            QNetworkRequest.RedirectPolicy.SameOriginRedirectPolicy,
        )
        request.setMaximumRedirectsAllowed(3)
        request.setTransferTimeout(self._timeout_ms)
        request.setHeader(QNetworkRequest.KnownHeaders.UserAgentHeader, "EspDesktopLinuxCompanion/0.1")
        request.setRawHeader(b"Accept", b"image/jpeg,image/png,image/webp;q=0.9")
        reply = self._network.get(request)
        reply.setReadBufferSize(256 * 1024)  # bound Qt's own buffer between our reads
        job = _FetchJob(self._next_token, url, side, maximum_bytes, reply)
        self._job = job
        timer = QTimer(reply)
        timer.setSingleShot(True)
        timer.timeout.connect(lambda: self._fail(job, "the download timed out"))
        reply.metaDataChanged.connect(lambda: self._check_length(job))
        reply.readyRead.connect(lambda: self._read(job))
        reply.redirected.connect(lambda target: self._check_redirect(job, target))
        reply.finished.connect(lambda: self._finished(job))
        timer.start(self._timeout_ms)
        return job.token

    def cancel(self) -> None:
        job, self._job = self._job, None
        if job is not None and not job.emitted:
            job.cancelled = True
            job.reply.abort()

    def _fail(self, job: _FetchJob, error: str) -> None:
        try:
            if job.emitted or job.error or job.cancelled:
                return
            job.error = error
            job.reply.abort()
        except Exception as failure:  # noqa: BLE001 - runs as a slot
            self._log(f"Spotify pop-up: artwork download abort failed: {failure!r}")

    def _check_length(self, job: _FetchJob) -> None:
        try:
            length = job.reply.header(QNetworkRequest.KnownHeaders.ContentLengthHeader)
            if length is not None and int(length) > self._max_download:
                self._fail(job, "the image is larger than 2 MB")
        except (TypeError, ValueError):
            pass
        except Exception as failure:  # noqa: BLE001
            self._log(f"Spotify pop-up: artwork header check failed: {failure!r}")

    def _check_redirect(self, job: _FetchJob, target: QUrl) -> None:
        try:
            if not self.allowed(target.toString()):
                self._fail(job, "redirected away from the artwork host")
        except Exception as failure:  # noqa: BLE001
            self._log(f"Spotify pop-up: artwork redirect check failed: {failure!r}")

    def _take(self, job: _FetchJob) -> None:
        """Move what the reply has buffered into the job, one byte past the cap at most."""
        room = self._max_download + 1 - len(job.data)
        available = job.reply.bytesAvailable()
        if room <= 0 or available <= 0:
            return
        data = job.reply.read(min(room, available))
        if data:  # PyQt returns None instead of b"" when nothing could be read
            job.data.extend(bytes(data))

    def _read(self, job: _FetchJob) -> None:
        try:
            if job.emitted or job.error or job.cancelled:
                return
            self._take(job)
            if len(job.data) > self._max_download:
                self._fail(job, "the image is larger than 2 MB")
        except Exception as failure:  # noqa: BLE001
            self._log(f"Spotify pop-up: artwork read failed: {failure!r}")

    def _finished(self, job: _FetchJob) -> None:
        try:
            if job.emitted:
                return
            job.emitted = True
            if self._job is job:
                self._job = None
            if job.cancelled:
                return
            self._read_rest(job)
            self.finished.emit(self._result(job))
        except Exception as failure:  # noqa: BLE001
            self._log(f"Spotify pop-up: artwork download failed: {failure!r}")
        finally:
            job.reply.deleteLater()

    def _read_rest(self, job: _FetchJob) -> None:
        if job.error:
            return
        self._take(job)
        if len(job.data) > self._max_download:
            job.error = "the image is larger than 2 MB"

    def _result(self, job: _FetchJob) -> FetchResult:
        def failed(error: str) -> FetchResult:
            return FetchResult(job.token, job.url, job.side, None, error)

        if job.error:
            return failed(job.error)
        reply = job.reply
        status = reply.attribute(QNetworkRequest.Attribute.HttpStatusCodeAttribute)
        if isinstance(status, int) and status != 200:
            return failed(f"the artwork host answered HTTP {status}")
        if reply.error() != QNetworkReply.NetworkError.NoError:
            return failed(f"the download failed: {reply.errorString()}")
        if status != 200:
            return failed("the artwork host gave no HTTP status")
        if not self.allowed(reply.url().toString()):
            return failed("redirected away from the artwork host")
        try:
            artwork = process_artwork(bytes(job.data), job.side, job.maximum_bytes)
        except ArtworkError as error:
            return failed(str(error))
        return FetchResult(job.token, job.url, job.side, artwork, "")

    def _log(self, message: str) -> None:
        try:
            self._log_function(message)
        except Exception:  # noqa: BLE001
            pass


# -- the binary transfer slot and the artwork sender -------------------------------------


class BinaryTransferSlot:
    """The panel tells binary frames apart by tag, but old firmware tracked them by
    state, and both sides use stop-and-wait. So only one binary transfer (an app
    icon or the album art) runs at a time.

    Owners call ``try_acquire``/``release``. Waiters are called in priority order
    (lower first: app icons use 0, artwork uses 1) whenever the slot frees up,
    until one of them takes it.
    """

    ICON = "icon"
    ARTWORK = "artwork"

    def __init__(self) -> None:
        self._owner: str | None = None
        self._waiters: list[tuple[int, int, Callable[[], None]]] = []

    @property
    def owner(self) -> str | None:
        return self._owner

    @property
    def busy(self) -> bool:
        return self._owner is not None

    def try_acquire(self, owner: str) -> bool:
        if self._owner is not None and self._owner != owner:
            return False
        self._owner = owner
        return True

    def release(self, owner: str, wake: bool = True) -> None:
        if self._owner != owner:
            return
        self._owner = None
        if wake:
            self.wake()

    def reset(self) -> None:
        """Forget the owner without waking anyone (the session ended)."""
        self._owner = None

    def add_waiter(self, priority: int, callback: Callable[[], None]) -> None:
        self._waiters.append((priority, len(self._waiters), callback))
        self._waiters.sort(key=lambda item: (item[0], item[1]))

    def wake(self) -> None:
        for _priority, _order, callback in list(self._waiters):
            if self._owner is not None:
                return
            try:
                callback()
            except Exception as error:  # noqa: BLE001 - one waiter must not starve the other
                _default_log(f"binary transfer waiter failed: {error!r}")


@dataclass
class _Transfer:
    generation: int
    data: bytes
    sha256: str
    offset: int = 0


class ArtworkSender(QObject):
    """The pre-#350 artwork transfer (macOS CompanionConnection at 3c1595693^),
    with an ``ARTW`` tag in front of every binary chunk.

    Call ``before_now_playing`` before sending a now_playing and
    ``after_now_playing`` after it. Panel replies go to ``on_ack``,
    ``on_abort``; artwork.request is answered by republishing now_playing with
    ``force`` (see NowPlayingService).
    """

    def __init__(
        self,
        send_message: SendMessage,
        send_binary: SendBinary,
        slot: BinaryTransferSlot,
        *,
        chunk_bytes: int = DEFAULT_ARTWORK_CHUNK_BYTES,
        timeout_ms: int = ARTWORK_TIMEOUT_MS,
        icons_pending: Callable[[], bool] | None = None,
        logger: Callable[[str], None] | None = None,
        parent: QObject | None = None,
    ) -> None:
        super().__init__(parent)
        if not 1 <= chunk_bytes <= 65536:
            raise ValueError("invalid artwork chunk size")
        self._send_message = send_message
        self._send_binary = send_binary
        self._slot = slot
        self.chunk_bytes = chunk_bytes
        self._icons_pending = icons_pending or (lambda: False)
        self._log_function = logger or _default_log
        self._transfer: _Transfer | None = None
        self._deferred: _Transfer | None = None
        self._last_generation = 0
        self._last_sha256: str | None = None
        self._retried_generation = 0
        self._timer = QTimer(self)
        self._timer.setSingleShot(True)
        self._timer.setInterval(timeout_ms)
        self._timer.timeout.connect(self._timeout)
        slot.add_waiter(1, self._start_deferred)

    @property
    def in_flight(self) -> bool:
        return self._transfer is not None

    @property
    def transfer_generation(self) -> int:
        return self._transfer.generation if self._transfer is not None else 0

    @property
    def deferred_generation(self) -> int:
        return self._deferred.generation if self._deferred is not None else 0

    @property
    def offset(self) -> int:
        return self._transfer.offset if self._transfer is not None else 0

    def before_now_playing(self, generation: int, artwork: Artwork | None, force: bool) -> bool:
        """Decide whether this now_playing carries artworkSHA256 and starts a transfer.

        An in-flight transfer is aborted when new art will be sent or the
        generation moved on; deferred art for another generation is dropped.
        """
        has_artwork = artwork is not None
        should_send = has_artwork and (
            force or generation != self._last_generation or artwork.sha256 != self._last_sha256
        )
        transfer = self._transfer
        if transfer is not None and (should_send or generation != transfer.generation):
            self._abort_in_flight()
        if not has_artwork:
            self._deferred = None
            self._last_generation = 0
            self._last_sha256 = None
        elif self._deferred is not None and self._deferred.generation != generation:
            self._deferred = None
        return should_send

    def after_now_playing(self, generation: int, artwork: Artwork | None, should_send: bool) -> None:
        if not should_send or artwork is None:
            self._slot.wake()
            return
        self._last_generation = generation
        self._last_sha256 = artwork.sha256
        pending = _Transfer(generation, artwork.jpeg, artwork.sha256)
        if self._icons_pending() or not self._slot.try_acquire(BinaryTransferSlot.ARTWORK):
            self._deferred = pending
            return
        self._deferred = None
        self._start(pending)

    def on_ack(self, generation: int, next_offset: int) -> None:
        """Send the next chunk, or artwork.end once the last chunk is acknowledged."""
        transfer = self._transfer
        if transfer is None or generation != transfer.generation or next_offset != transfer.offset:
            return
        if transfer.offset >= len(transfer.data):
            self._send_message("artwork.end", {"generation": transfer.generation})
            self._transfer = None
            self._timer.stop()
            self._slot.release(BinaryTransferSlot.ARTWORK)
            return
        chunk = transfer.data[transfer.offset:transfer.offset + self.chunk_bytes]
        frame = ARTWORK_MAGIC + struct.pack(">II", transfer.generation, transfer.offset) + chunk
        transfer.offset += len(chunk)
        if not self._send_binary(frame):
            self._transfer = None
            self._timer.stop()
            self._slot.release(BinaryTransferSlot.ARTWORK)
            return
        self._timer.start()

    def on_abort(self, generation: int) -> None:
        """The panel dropped a transfer. Clear it; allow one automatic resend for
        that generation (the next now_playing), after which only artwork.request
        or a new song sends the art again."""
        released = False
        transfer = self._transfer
        if transfer is not None and transfer.generation == generation:
            self._transfer = None
            self._timer.stop()
            released = True
        if generation == self._last_generation and self._retried_generation != generation:
            self._retried_generation = generation
            self._last_generation = 0
            self._last_sha256 = None
        if released:
            self._slot.release(BinaryTransferSlot.ARTWORK)

    def yield_to_icons(self) -> None:
        """An app icon was requested: park the in-flight art and abort it on the
        panel (pre-#350 behaviour). The caller then starts the icon; the art
        restarts from offset 0 when the slot is free again."""
        transfer = self._transfer
        if transfer is None:
            return
        self._deferred = _Transfer(transfer.generation, transfer.data, transfer.sha256)
        self._abort_in_flight()

    def reset(self) -> None:
        """Forget everything (the panel session ended)."""
        self._transfer = None
        self._deferred = None
        self._last_generation = 0
        self._last_sha256 = None
        self._retried_generation = 0
        self._timer.stop()
        self._slot.release(BinaryTransferSlot.ARTWORK, wake=False)

    def _abort_in_flight(self) -> None:
        transfer = self._transfer
        if transfer is None:
            return
        self._send_message("artwork.abort", {"generation": transfer.generation})
        self._transfer = None
        self._timer.stop()
        self._slot.release(BinaryTransferSlot.ARTWORK, wake=False)

    def _start(self, transfer: _Transfer) -> None:
        self._transfer = transfer
        transfer.offset = 0
        sent = self._send_message(
            "artwork.begin",
            {
                "generation": transfer.generation,
                "byteLength": len(transfer.data),
                "sha256": transfer.sha256,
                "mimeType": "image/jpeg",
            },
        )
        if not sent:
            self._transfer = None
            self._slot.release(BinaryTransferSlot.ARTWORK)
            return
        self._timer.start()

    def _start_deferred(self) -> None:
        if self._deferred is None or self._transfer is not None or self._icons_pending():
            return
        if not self._slot.try_acquire(BinaryTransferSlot.ARTWORK):
            return
        transfer, self._deferred = self._deferred, None
        self._start(transfer)

    def _timeout(self) -> None:
        try:
            transfer = self._transfer
            if transfer is None:
                return
            self._log(f"Spotify pop-up: the display stopped acknowledging artwork {transfer.generation}")
            self._send_message("artwork.abort", {"generation": transfer.generation})
            self._transfer = None
            self._slot.release(BinaryTransferSlot.ARTWORK)
        except Exception as error:  # noqa: BLE001 - runs as a timer slot
            self._log(f"Spotify pop-up: artwork timeout handling failed: {error!r}")

    def _log(self, message: str) -> None:
        try:
            self._log_function(message)
        except Exception:  # noqa: BLE001
            pass


# -- the service -----------------------------------------------------------------------


@dataclass
class GenerationRecord:
    generation: int
    uri: str
    likeable: bool
    up_next: tuple[QueueItem, ...] = ()  # the rows last sent for this generation


class NowPlayingService(QObject):
    """Publishes Spotify state to a display that advertises ``now_playing_popup``.

    ``bridge`` is a SpotifyBridge (or anything with the same signals and
    methods). ``send_message(type, fields)`` must send a contract message and
    return False instead of raising; ``send_binary(frame)`` sends one binary
    frame. Both are only called between ``start_session`` and ``end_session``.
    """

    def __init__(
        self,
        bridge,
        send_message: SendMessage,
        send_binary: SendBinary,
        *,
        slot: BinaryTransferSlot | None = None,
        fetcher: ArtworkFetcher | None = None,
        chunk_bytes: int | None = None,
        maximum_text_bytes: int = MAXIMUM_TEXT_FRAME_BYTES,
        resync_interval_ms: int = RESYNC_INTERVAL_MS,
        artwork_timeout_ms: int = ARTWORK_TIMEOUT_MS,
        icons_pending: Callable[[], bool] | None = None,
        monotonic: Callable[[], float] | None = None,
        logger: Callable[[str], None] | None = None,
        parent: QObject | None = None,
    ) -> None:
        super().__init__(parent)
        self.bridge = bridge
        self._send_message_function = send_message
        self._send_binary_function = send_binary
        self._monotonic = monotonic or time.monotonic
        self._log_function = logger or _default_log
        self._maximum_text_bytes = maximum_text_bytes
        self.slot = slot or BinaryTransferSlot()
        self.artwork = ArtworkSender(
            self._send_message,
            self._send_binary,
            self.slot,
            chunk_bytes=chunk_bytes or contract_artwork_chunk_bytes(),
            timeout_ms=artwork_timeout_ms,
            icons_pending=icons_pending,
            logger=self._log,
            parent=self,
        )
        self.fetcher = fetcher or ArtworkFetcher(open_sources=True, logger=self._log, parent=self)
        self.fetcher.finished.connect(self._on_artwork_fetched)
        self._enabled = False
        self._lyrics_enabled = False
        self._artwork_side = DEFAULT_ARTWORK_SIDE
        self._maximum_artwork_bytes = DEFAULT_MAXIMUM_ARTWORK_BYTES
        self._generation = 0
        self._current_uri: str | None = None
        self._records: OrderedDict[int, GenerationRecord] = OrderedDict()
        self._state: SpotifyState | None = getattr(bridge, "state", None)
        self._queue: SpotifyQueue | None = getattr(bridge, "queue", None)
        self._art: Artwork | None = None
        self._art_url: str | None = None
        self._art_cache: OrderedDict[tuple[str, int], Artwork] = OrderedDict()
        self._fetch_token: int | None = None
        self._fetch_failed_at = -1e9
        self._last_built: dict | None = None
        self._last_sent_at = 0.0
        self._force_artwork = False
        self._publish_timer = QTimer(self)
        self._publish_timer.setSingleShot(True)
        self._publish_timer.setInterval(0)
        self._publish_timer.timeout.connect(self._publish_scheduled)
        self._resync = QTimer(self)
        self._resync.setSingleShot(True)
        self._resync.setInterval(resync_interval_ms)
        self._resync.timeout.connect(self._resync_due)
        bridge.stateChanged.connect(self._on_state)
        bridge.queueChanged.connect(self._on_queue)

    # -- public state ------------------------------------------------------------

    @property
    def enabled(self) -> bool:
        return self._enabled

    @property
    def generation(self) -> int:
        return self._generation

    @property
    def lyrics_enabled(self) -> bool:
        return self._lyrics_enabled

    @property
    def artwork_side(self) -> int:
        return self._artwork_side

    @property
    def current_artwork(self) -> Artwork | None:
        return self._art

    def record(self, generation: int) -> GenerationRecord | None:
        return self._records.get(generation)

    def generations(self) -> list[int]:
        return list(self._records)

    # -- panel session --------------------------------------------------------------

    def start_session(
        self,
        features: Iterable[str],
        artwork_side: int | None = None,
        maximum_artwork_bytes: int | None = None,
    ) -> None:
        """Call after auth.accepted. Publishing starts only for ``now_playing_popup``."""
        self.artwork.reset()
        self._last_built = None
        wanted = set(features)
        self._enabled = FEATURE in wanted
        self._lyrics_enabled = self._enabled and lyrics_text.FEATURE in wanted
        if not self._enabled:
            self._publish_timer.stop()
            self._resync.stop()
            return
        side = DEFAULT_ARTWORK_SIDE
        if isinstance(artwork_side, int) and not isinstance(artwork_side, bool) and \
                MIN_ARTWORK_SIDE <= artwork_side <= MAX_ARTWORK_SIDE:
            side = artwork_side
        if side != self._artwork_side:
            self._artwork_side = side
            self._art = None
            self._art_url = None
        limit = maximum_artwork_bytes if isinstance(maximum_artwork_bytes, int) and maximum_artwork_bytes > 0 \
            else DEFAULT_MAXIMUM_ARTWORK_BYTES
        self._maximum_artwork_bytes = max(MIN_ARTWORK_BYTES, min(limit, DEFAULT_MAXIMUM_ARTWORK_BYTES))
        self._ensure_generation()
        self._maybe_fetch_artwork()
        self._schedule(force_artwork=True)
        if self.bridge.is_connected():
            self.bridge.request_state()
        self._update_resync()

    def end_session(self) -> None:
        """Call when the display disconnects (or from the client's _stop)."""
        self._enabled = False
        self._lyrics_enabled = False
        self.artwork.reset()
        self._publish_timer.stop()
        self._resync.stop()
        self._last_built = None
        self.fetcher.cancel()
        self._fetch_token = None
        if self._art is None:
            self._art_url = None  # fetch again next session

    # -- messages from the panel ------------------------------------------------------

    def handle_panel_message(self, message: dict) -> bool:
        """Route artwork.ack/abort/request (already contract-validated). Returns True
        when the message type belongs to this module."""
        kind = message.get("type")
        if kind not in ("artwork.ack", "artwork.abort", "artwork.request"):
            return False
        try:
            if not self._enabled:
                return True
            generation = message.get("generation")
            if isinstance(generation, bool) or not isinstance(generation, int):
                return True
            if kind == "artwork.ack":
                next_offset = message.get("nextOffset")
                if isinstance(next_offset, int) and not isinstance(next_offset, bool):
                    self.artwork.on_ack(generation, next_offset)
            elif kind == "artwork.abort":
                self.artwork.on_abort(generation)
            elif generation == self._generation:
                # macOS republished now_playing with forced artwork (CompanionStore).
                self._maybe_fetch_artwork(retry_after=ARTWORK_REFETCH_DELAY_S)
                self._schedule(force_artwork=True)
        except Exception as error:  # noqa: BLE001 - runs inside the client's message slot
            self._log(f"Spotify pop-up: {kind} handling failed: {error!r}")
        return True

    def invoke_action(self, action_id: str, done: ActionDone) -> bool:
        """Handle a ``spotify.*`` action.invoke id; False when the id is not ours.

        ``done(status, detail)`` is called exactly once with an action.result
        status, possibly before this returns. The client must route these ids
        before its lock check: media controls work while the PC is locked.
        """
        if not isinstance(action_id, str) or not action_id.startswith("spotify."):
            return False
        finished = False

        def finish(status: str, detail: str) -> None:
            nonlocal finished
            if finished:
                return
            finished = True
            done(status, detail)

        try:
            match = _ACTION.fullmatch(action_id)
            if match is None:
                finish("not_allowed", "Unknown Spotify action.")
                return True
            if match["transport"]:
                self.bridge.transport(match["transport"], finish)
                return True
            if match["like"]:
                self._like(match["like"], int(match["like_generation"]), finish)
                return True
            if match["seek_generation"]:
                self._seek(int(match["seek_generation"]), int(match["seek_ms"]), finish)
                return True
            if match["lyrics_generation"]:
                self._lyrics(int(match["lyrics_generation"]), finish)
                return True
            self._play_queue_item(int(match["queue_generation"]), int(match["index"]), finish)
        except Exception as error:  # noqa: BLE001
            self._log(f"Spotify pop-up: action {action_id} failed: {error!r}")
            finish("failed", "The Spotify action failed.")
        return True

    def _like(self, kind: str, generation: int, done: ActionDone) -> None:
        record = self._records.get(generation) if generation <= MAX_GENERATION else None
        if record is None:
            done("not_found", "That song is no longer in the recent list.")
            return
        if not record.likeable or not record.uri:
            done("not_allowed", "Only Spotify songs can be liked.")
            return
        if not self.bridge.is_connected():
            done("not_found", "The Spotify extension is not connected.")
            return

        def result(ok: bool, error: str) -> None:
            done(*command_status(ok, error, kind))

        if self.bridge.send_command(kind, result, uri=record.uri) is None:
            done("failed", "Could not reach the Spotify extension.")

    def _seek(self, generation: int, position_ms: int, done: ActionDone) -> None:
        """``spotify.seek.<generation>.<milliseconds>``: the display's seek bar.

        Only the song the display is showing can be seeked (a bar drawn for the
        previous song must not move this one), and only inside its length. The
        extension sends a fresh state right after, which carries the new
        position back to the display.
        """
        if generation != self._generation:
            done("not_found", "The song changed; that position is out of date.")
            return
        state = self._state
        duration_ms = 0 if state is None or not state.uri else int(state.duration_ms)
        if duration_ms <= 0:
            done("not_found", "Nothing is playing that has a length to seek in.")
            return
        if position_ms > duration_ms:
            done("not_allowed", "That position is past the end of the song.")
            return
        if not self.bridge.is_connected():
            done("not_found", "The Spotify extension is not connected.")
            return

        def result(ok: bool, error: str) -> None:
            done(*command_status(ok, error, "seek"))

        if self.bridge.send_command("seek", result, position_ms=position_ms) is None:
            done("failed", "Could not reach the Spotify extension.")

    def _lyrics(self, generation: int, done: ActionDone) -> None:
        """``spotify.lyrics.<generation>``: the lyrics view asks for the song it shows.

        The action is answered at once; the lyrics follow as now_playing.lyrics
        frames when the extension has them (or "none" / "unsupported"). Nothing
        is sent for a song that is no longer the current one.
        """
        if not self._lyrics_enabled:
            done("not_allowed", "This display did not ask for lyrics.")
            return
        if generation != self._generation:
            done("not_found", "The song changed; those lyrics are out of date.")
            return
        state = self._state
        if not lyrics_possible(state) or not self.bridge.is_connected():
            self._send_lyrics(lyrics_text.frames(generation, lyrics_text.Prepared("none", False, ())))
            done("performed", "")
            return
        assert state is not None
        uri = state.uri
        title, artist, album = presentation(state)

        def received(reply, error: str) -> None:
            try:
                if not self._lyrics_enabled or generation != self._generation or uri != self._current_uri:
                    return
                if reply is None:
                    self._log(f"Spotify lyrics: none for this song ({error})")
                    prepared = lyrics_text.Prepared("none", False, ())
                else:
                    prepared = lyrics_text.prepare(
                        (lyrics_text.LyricsLine(line.t, line.text) for line in reply.lines), reply.synced)
                    self._log(f"Spotify lyrics: {prepared.state}, {len(prepared.lines)} lines"
                              f"{' (time-synced)' if prepared.synced else ''} from {reply.source}")
                self._send_lyrics(lyrics_text.frames(generation, prepared, self._maximum_text_bytes))
            except Exception as failure:  # noqa: BLE001 - runs from the bridge's callbacks
                self._log(f"Spotify lyrics: could not send: {failure!r}")

        done("performed", "")
        requester = getattr(self.bridge, "request_lyrics", None)
        if requester is None or not requester(uri, received, title=title, artist=artist, album=album,
                                              duration_ms=state.duration_ms):
            self._send_lyrics(lyrics_text.frames(generation, lyrics_text.Prepared("none", False, ())))

    def _send_lyrics(self, frames: list[dict]) -> None:
        for fields in frames:
            if not self._lyrics_enabled or not self._send_message(lyrics_text.MESSAGE_TYPE, fields):
                return

    def _play_queue_item(self, generation: int, index: int, done: ActionDone) -> None:
        if generation != self._generation:
            done("not_found", "The song changed; that queue is out of date.")
            return
        record = self._records.get(generation)
        if record is None or index >= len(record.up_next):
            done("not_found", "That queue row is not available.")
            return
        if not self.bridge.is_connected():
            done("not_found", "The Spotify extension is not connected.")
            return
        item = record.up_next[index]

        def result(ok: bool, error: str) -> None:
            done(*command_status(ok, error, "play_queue_item"))

        if self.bridge.send_command("play_queue_item", result, item_uri=item.uri, uid=item.uid, index=index) is None:
            done("failed", "Could not reach the Spotify extension.")

    # -- bridge updates -------------------------------------------------------------------

    def _on_state(self, state: object) -> None:
        try:
            if state is not None and not isinstance(state, SpotifyState):
                return
            self._state = state
            uri = None if state is None else state.uri
            if self._generation == 0 or uri != self._current_uri:
                self._new_generation(uri)
            record = self._records.get(self._generation)
            if record is not None:
                record.likeable = likeable(state)
            self._maybe_fetch_artwork()
            self._schedule()
            self._update_resync()
        except Exception as error:  # noqa: BLE001 - runs as a slot
            self._log(f"Spotify pop-up: state update failed: {error!r}")

    def _on_queue(self, queue: object) -> None:
        try:
            if queue is not None and not isinstance(queue, SpotifyQueue):
                return
            self._queue = queue
            self._schedule()
        except Exception as error:  # noqa: BLE001
            self._log(f"Spotify pop-up: queue update failed: {error!r}")

    def _new_generation(self, uri: str | None) -> None:
        self._generation = self._generation % MAX_GENERATION + 1
        self._current_uri = uri
        self._records[self._generation] = GenerationRecord(self._generation, uri or "", likeable(self._state))
        while len(self._records) > MAX_GENERATIONS:
            self._records.popitem(last=False)
        # Newest generation only: forget the previous song's art and download.
        self._art = None
        self._art_url = None
        if self._fetch_token is not None:
            self.fetcher.cancel()
            self._fetch_token = None

    def _ensure_generation(self) -> None:
        if self._generation == 0:
            self._new_generation(None if self._state is None else self._state.uri)

    # -- album art ---------------------------------------------------------------------

    def _maybe_fetch_artwork(self, retry_after: float = ARTWORK_RETRY_S) -> None:
        if not self._enabled:
            return
        state = self._state
        url = state.image_url if state is not None and state.uri else None
        if url is not None and not self.fetcher.allowed(url):
            url = None
        if url is None:
            if self._art is not None or self._art_url is not None:
                self._art = None
                self._art_url = None
                self.fetcher.cancel()
                self._fetch_token = None
            return
        if url == self._art_url:
            failed_long_ago = self._monotonic() - self._fetch_failed_at > retry_after
            if self._art is not None or self._fetch_token is not None or not failed_long_ago:
                return
        self._art_url = url
        self._art = None
        key = (url, self._artwork_side)
        cached = self._art_cache.get(key)
        if cached is not None:
            self._art_cache.move_to_end(key)
            self._art = cached
            return
        self._fetch_token = self.fetcher.fetch(url, self._artwork_side, self._maximum_artwork_bytes)

    def _on_artwork_fetched(self, result: object) -> None:
        try:
            if not isinstance(result, FetchResult) or result.token != self._fetch_token:
                return
            self._fetch_token = None
            if result.artwork is None:
                self._fetch_failed_at = self._monotonic()
                self._log(f"Spotify pop-up: no album art: {result.error}")
                return
            key = (result.url, result.side)
            self._art_cache[key] = result.artwork
            self._art_cache.move_to_end(key)
            while len(self._art_cache) > ARTWORK_CACHE_ENTRIES:
                self._art_cache.popitem(last=False)
            if result.url == self._art_url and result.side == self._artwork_side:
                self._art = result.artwork
                self._schedule()
        except Exception as error:  # noqa: BLE001 - runs as a slot
            self._log(f"Spotify pop-up: album art handling failed: {error!r}")

    # -- publishing ----------------------------------------------------------------------

    def _schedule(self, force_artwork: bool = False) -> None:
        """Coalesce changes from one event-loop pass into one now_playing."""
        if force_artwork:
            self._force_artwork = True
        if self._enabled and not self._publish_timer.isActive():
            self._publish_timer.start()

    def _publish_scheduled(self) -> None:
        try:
            self.publish()
        except Exception as error:  # noqa: BLE001 - runs as a timer slot
            self._log(f"Spotify pop-up: publish failed: {error!r}")

    def _resync_due(self) -> None:
        try:
            self.publish(forced=True)
        except Exception as error:  # noqa: BLE001
            self._log(f"Spotify pop-up: resync failed: {error!r}")

    def publish(self, forced: bool = False) -> bool:
        """Send now_playing if something changed (or ``forced``). Returns True if sent."""
        if not self._enabled:
            return False
        self._ensure_generation()
        generation = self._generation
        now = self._monotonic()
        art = self._art
        controls_for = getattr(self.bridge, "controls_for", None)
        controls = controls_for(self._state) if callable(controls_for) else None
        built = build_now_playing(self._state, self._queue, generation, has_artwork=art is not None, now=now,
                                  controls=controls)
        force_artwork = self._force_artwork
        if not (forced or force_artwork or self._changed(built, now)):
            return False
        self._force_artwork = False
        if not built["hasArtwork"]:
            art = None
        fields = dict(built)
        send_artwork = self.artwork.before_now_playing(generation, art, force_artwork)
        if send_artwork and art is not None:
            fields["artworkSHA256"] = art.sha256
        self._fit(fields)
        if not validate_extension_fields(fields) or not self._send_message("now_playing", fields):
            self.artwork.after_now_playing(generation, None, False)
            return False
        self._last_built = built
        self._last_sent_at = now
        record = self._records.get(generation)
        if record is not None:
            # Rows a tap can refer to: exactly the ones this message showed.
            if "upNext" in fields and self._queue is not None:
                record.up_next = tuple(self._queue.items[:len(fields["upNext"])])
            else:
                record.up_next = ()
        self.artwork.after_now_playing(generation, art, send_artwork)
        self._update_resync(restart=True)
        return True

    def _changed(self, built: dict, now: float) -> bool:
        last = self._last_built
        if last is None:
            return True
        for key in set(built) | set(last):
            if key != "positionMs" and built.get(key) != last.get(key):
                return True
        expected = last["positionMs"] + (now - self._last_sent_at) * 1000.0 * last["playbackRate"]
        if last["durationMs"] > 0:
            expected = min(expected, last["durationMs"])
        return abs(built["positionMs"] - expected) > SEEK_THRESHOLD_MS

    def _fit(self, fields: dict) -> None:
        """Drop up-next rows from the end until the frame fits the text limit."""
        while fields.get("upNext") and encoded_size("now_playing", fields) > self._maximum_text_bytes:
            fields["upNext"] = fields["upNext"][:-1]

    def _update_resync(self, restart: bool = False) -> None:
        state = self._state
        playing = self._enabled and state is not None and bool(state.uri) and state.is_playing
        if not playing:
            self._resync.stop()
        elif restart or not self._resync.isActive():
            self._resync.start()

    def _send_message(self, message_type: str, fields: dict) -> bool:
        if not self._enabled:
            return False
        try:
            return bool(self._send_message_function(message_type, fields))
        except Exception as error:  # noqa: BLE001 - a refused message must not drop the session
            self._log(f"Spotify pop-up: could not send {message_type}: {error!r}")
            return False

    def _send_binary(self, frame: bytes) -> bool:
        if not self._enabled:
            return False
        try:
            return bool(self._send_binary_function(frame))
        except Exception as error:  # noqa: BLE001
            self._log(f"Spotify pop-up: could not send an artwork chunk: {error!r}")
            return False

    def _log(self, message: str) -> None:
        try:
            self._log_function(message)
        except Exception:  # noqa: BLE001
            pass

