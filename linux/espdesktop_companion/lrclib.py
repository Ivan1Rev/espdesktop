"""Lyrics from LRCLIB (https://lrclib.net) for players other than Spotify (phase N15).

Free, no account or key. One GET to ``/api/get`` (title, artist, album,
duration); when that finds nothing, one ``/api/search`` and the best result of
about the same length. Time-synced lyrics (LRC) are preferred, plain lyrics are
the fallback. Answers are cached (20 songs); a song without lyrics is
remembered for 10 minutes; a failure (network, timeout, rate limit) fails soft
and is not cached. The User-Agent names this app and nothing about the user.
The reply has the shape of spotify_bridge.LyricsReply, so now_playing.py turns
it into the same now_playing.lyrics frames.
"""
from __future__ import annotations

import json
import re
import time
from collections import OrderedDict
from typing import Callable
from urllib.parse import urlencode

from PyQt6.QtCore import QObject, QTimer, QUrl
from PyQt6.QtNetwork import QNetworkAccessManager, QNetworkReply, QNetworkRequest

from .spotify_bridge import LyricsReply, LyricsReplyLine

BASE_URL = "https://lrclib.net"
USER_AGENT = "EspDesktopLinuxCompanion/0.2 (+https://github.com/jtenniswood/espdesktop)"
TIMEOUT_MS = 8000
MAX_BYTES = 512 * 1024
CACHE_SONGS = 20
NONE_REMEMBERED_S = 600.0
DURATION_SLACK_S = 3.0
MAX_LINES = 2000

Received = Callable[[LyricsReply | None, str], None]

_TIMESTAMP = re.compile(r"\[(\d{1,3}):(\d{1,2})(?:[.:](\d{1,3}))?\]")


def parse_lrc(text: str) -> list[LyricsReplyLine]:
    """``[mm:ss.xx]words`` lines (several stamps on one line allowed) in time order."""
    lines: list[LyricsReplyLine] = []
    for raw in text.splitlines():
        stamps = []
        position = 0
        while True:
            match = _TIMESTAMP.match(raw, position)
            if not match:
                break
            minutes, seconds, fraction = match.group(1), match.group(2), match.group(3) or "0"
            ms = int(fraction.ljust(3, "0")[:3])
            stamps.append((int(minutes) * 60 + int(seconds)) * 1000 + ms)
            position = match.end()
        if not stamps:
            continue
        words = raw[position:].strip()
        for stamp in stamps:
            lines.append(LyricsReplyLine(stamp, words))
    lines.sort(key=lambda line: line.t or 0)
    return lines[:MAX_LINES]


def parse_plain(text: str) -> list[LyricsReplyLine]:
    return [LyricsReplyLine(None, line.strip()) for line in text.splitlines()][:MAX_LINES]


def reply_from_record(record: object, uri: str) -> LyricsReply | None:
    """A LyricsReply from one LRCLIB record, or None when it holds no lyrics."""
    if not isinstance(record, dict):
        return None
    synced = record.get("syncedLyrics")
    if isinstance(synced, str) and synced.strip():
        lines = parse_lrc(synced)
        if lines:
            return LyricsReply(0, uri, "lrclib", True, tuple(lines))
    plain = record.get("plainLyrics")
    if isinstance(plain, str) and plain.strip():
        return LyricsReply(0, uri, "lrclib", False, tuple(parse_plain(plain)))
    return None


def best_search_result(results: object, duration_s: float) -> dict | None:
    """The result of about the same length (synced first), or None."""
    if not isinstance(results, list):
        return None
    fitting = []
    for record in results[:50]:
        if not isinstance(record, dict) or record.get("instrumental"):
            continue
        length = record.get("duration")
        if duration_s > 0 and isinstance(length, (int, float)) and abs(float(length) - duration_s) > DURATION_SLACK_S:
            continue
        fitting.append(record)
    fitting.sort(key=lambda record: 0 if isinstance(record.get("syncedLyrics"), str) and record["syncedLyrics"] else 1)
    return fitting[0] if fitting else None


def song_key(title: str, artist: str, duration_ms: float) -> tuple[str, str, int]:
    return (title.strip().casefold(), artist.strip().casefold(), int(round(max(duration_ms, 0) / 1000.0)))


class LrclibClient(QObject):
    def __init__(self, network: QNetworkAccessManager | None = None, *, base_url: str = BASE_URL,
                 logger: Callable[[str], None] | None = None, monotonic: Callable[[], float] | None = None,
                 parent: QObject | None = None) -> None:
        super().__init__(parent)
        self._network = network or QNetworkAccessManager(self)
        self._base = base_url.rstrip("/")
        self._log_function = logger
        self._monotonic = monotonic or time.monotonic
        self._cache: OrderedDict[tuple, LyricsReply] = OrderedDict()
        self._none: dict[tuple, float] = {}
        self._waiting: dict[tuple, list[tuple[str, Received]]] = {}

    def request(self, uri: str, received: Received, *, title: str, artist: str, album: str = "",
                duration_ms: float = 0) -> bool:
        """Start (or join) a lookup; ``received`` runs later on the Qt thread. False: not possible."""
        if not title.strip():
            return False
        key = song_key(title, artist, duration_ms)
        cached = self._cache.get(key)
        if cached is not None:
            self._cache.move_to_end(key)
            reply = LyricsReply(0, uri, cached.source, cached.synced, cached.lines)
            QTimer.singleShot(0, lambda: received(reply, ""))
            return True
        remembered = self._none.get(key)
        if remembered is not None and self._monotonic() - remembered < NONE_REMEMBERED_S:
            QTimer.singleShot(0, lambda: received(None, "no lyrics on LRCLIB"))
            return True
        if key in self._waiting:
            self._waiting[key].append((uri, received))
            return True
        self._waiting[key] = [(uri, received)]
        query = {"track_name": title, "artist_name": artist}
        if album:
            query["album_name"] = album
        if duration_ms > 0:
            query["duration"] = str(int(round(duration_ms / 1000.0)))
        self._get("/api/get?" + urlencode(query), lambda status, data: self._got(key, title, artist, duration_ms,
                                                                               status, data))
        return True

    # -- answers ---------------------------------------------------------------------

    def _got(self, key: tuple, title: str, artist: str, duration_ms: float, status: int, data: object) -> None:
        if status == 200:
            reply = reply_from_record(data, "")
            if reply is not None:
                self._finish(key, reply, "")
                return
        if status in (200, 404):
            query = {"track_name": title}
            if artist:
                query["artist_name"] = artist
            self._get("/api/search?" + urlencode(query),
                      lambda status2, data2: self._searched(key, duration_ms, status2, data2))
            return
        self._finish(key, None, f"LRCLIB answered {status or 'nothing'}", remember=False)

    def _searched(self, key: tuple, duration_ms: float, status: int, data: object) -> None:
        if status != 200:
            self._finish(key, None, f"LRCLIB search answered {status or 'nothing'}", remember=False)
            return
        record = best_search_result(data, duration_ms / 1000.0)
        reply = reply_from_record(record, "") if record else None
        self._finish(key, reply, "" if reply else "no lyrics on LRCLIB")

    def _finish(self, key: tuple, reply: LyricsReply | None, error: str, remember: bool = True) -> None:
        if reply is not None:
            self._cache[key] = reply
            self._cache.move_to_end(key)
            while len(self._cache) > CACHE_SONGS:
                self._cache.popitem(last=False)
        elif remember:
            self._none[key] = self._monotonic()
            if len(self._none) > 200:
                self._none.pop(next(iter(self._none)))
        for uri, received in self._waiting.pop(key, []):
            try:
                received(LyricsReply(0, uri, reply.source, reply.synced, reply.lines) if reply else None, error)
            except Exception as failure:  # noqa: BLE001
                self._log(f"Music lyrics: callback failed: {failure!r}")

    # -- network ---------------------------------------------------------------------

    def _get(self, path: str, done: Callable[[int, object], None]) -> None:
        request = QNetworkRequest(QUrl(self._base + path))
        request.setTransferTimeout(TIMEOUT_MS)
        request.setHeader(QNetworkRequest.KnownHeaders.UserAgentHeader, USER_AGENT)
        request.setRawHeader(b"Accept", b"application/json")
        request.setAttribute(QNetworkRequest.Attribute.RedirectPolicyAttribute,
                             QNetworkRequest.RedirectPolicy.NoLessSafeRedirectPolicy)
        reply = self._network.get(request)

        def finished() -> None:
            try:
                status = reply.attribute(QNetworkRequest.Attribute.HttpStatusCodeAttribute) or 0
                body = bytes(reply.read(MAX_BYTES + 1))
                data: object = None
                if reply.error() == QNetworkReply.NetworkError.NoError or status in (404,):
                    if len(body) <= MAX_BYTES and status == 200:
                        try:
                            data = json.loads(body.decode("utf-8"))
                        except ValueError:
                            status = 0
                else:
                    if not status:
                        self._log(f"Music lyrics: LRCLIB request failed: {reply.errorString()}")
                done(int(status), data)
            except Exception as error:  # noqa: BLE001
                self._log(f"Music lyrics: LRCLIB answer failed: {error!r}")
                done(0, None)
            finally:
                reply.deleteLater()

        reply.finished.connect(finished)

    def _log(self, message: str) -> None:
        if self._log_function is not None:
            try:
                self._log_function(message)
            except Exception:  # noqa: BLE001
                pass
