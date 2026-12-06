"""The display's Music widget for any player (phase N15).

``MusicHub`` sits between NowPlayingService (now_playing.py) and the sources:

* the Spotify extension (``SpotifyBridge``): song, cover, like, Up next,
  Spotify's own lyrics and exact seek, exactly as before;
* every other MPRIS player (``mpris.MprisWatcher``): SoundCloud, YouTube Music
  or Apple Music in a browser tab, Tidal apps, Cider, VLC... and Spotify itself
  while its extension is not connected.

It offers the bridge's interface (``stateChanged``, ``queueChanged``,
``state``, ``queue``, ``is_connected``, ``request_state``, ``transport``,
``send_command``, ``request_lyrics``), so the service does not care where the
song comes from. An MPRIS song arrives as a ``PlayerState`` (a SpotifyState
with the source's id, name and controls). Which source the display follows is
``mpris.choose_source``: the one that plays (of several, the one that started
last), kept while paused; ``media.json`` can pin or ignore players.

media.json (next to config.json, written with defaults the first time, the
user's edits kept, read again when it changes):

    {"version": 1, "music": {"enabled": true, "pinned_player": "",
     "ignored_players": [], "lrclib_lyrics": true, "poll_seconds": 1}}

``pinned_player`` / ``ignored_players`` take a player's short name
("firefox", "chromium", "vlc", "spotify"), its bus name
("org.mpris.MediaPlayer2.vlc") or the name the display shows ("SoundCloud").
"""
from __future__ import annotations

import time
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

from PyQt6.QtCore import QObject, pyqtSignal

from . import mpris
from .lrclib import LrclibClient
from .spotify_bridge import LyricsReply, SpotifyQueue, SpotifyState

CONFIG_FILENAME = "media.json"
DEFAULTS = {
    "enabled": True,
    "pinned_player": "",
    "ignored_players": [],
    "lrclib_lyrics": True,
    "poll_seconds": 1,
}
SPOTIFY_KEY = "spotify"
SPOTIFY_BUS = mpris.BUS_PREFIX + "spotify"
SPOTIFY_CONTROLS = ("play_pause", "next", "previous", "seek", "like", "queue", "lyrics")


@dataclass(frozen=True)
class PlayerState(SpotifyState):
    """An MPRIS player's song in the shape the service knows."""

    source_id: str = ""
    source_name: str = ""
    controls: tuple[str, ...] = ()
    bus_name: str = ""
    track_id: str = ""


def player_state(info: mpris.PlayerInfo) -> PlayerState:
    """``uri`` is "mpris:<short name>:<song key>": it changes with the song."""
    has_song = info.has_song and info.status in ("Playing", "Paused")
    return PlayerState(
        uri=f"mpris:{info.short_name}:{info.content_key()}" if has_song else "",
        title=info.title or (mpris.source_name(info) if has_song else ""),
        artist=", ".join(info.artists),
        album=info.album,
        duration_ms=min(info.length_us / 1000.0, 86_400_000.0),
        position_ms=min(info.position_us / 1000.0, 86_400_000.0),
        is_playing=info.playing,
        liked=None,
        image_url=info.art_url or None,
        media_type="track",
        is_local=False,
        sampled_at_ms=info.sampled_wall_ms,
        received_wall_ms=info.sampled_wall_ms,
        received=info.sampled,
        source_id=mpris.source_id(info),
        source_name=mpris.source_name(info),
        controls=tuple(mpris.player_controls(info)),
        bus_name=info.bus_name,
        track_id=info.track_id,
    )


class MusicHub(QObject):
    stateChanged = pyqtSignal(object)
    queueChanged = pyqtSignal(object)

    def __init__(self, bridge, watcher: mpris.MprisWatcher | None = None, *, config=None,
                 lyrics: LrclibClient | None = None, monotonic: Callable[[], float] | None = None,
                 logger: Callable[[str], None] | None = None, parent: QObject | None = None) -> None:
        super().__init__(parent)
        self.bridge = bridge
        self.watcher = watcher
        self.config = config  # a feeds.config.FeedsConfig for media.json, or None (defaults)
        self.lyrics = lyrics
        self._monotonic = monotonic or time.monotonic
        self._log_function = logger
        self._players: tuple[mpris.PlayerInfo, ...] = ()
        self._active: str | None = None
        self._started: dict[str, float] = {}
        self._was_playing: dict[str, bool] = {}
        self._pending: dict[int, Callable[[bool, str], None]] = {}
        self.state: SpotifyState | None = None
        self.queue: SpotifyQueue | None = None
        bridge.stateChanged.connect(self._update)
        bridge.queueChanged.connect(self._on_queue)
        if watcher is not None:
            watcher.playersChanged.connect(self._on_players)
            watcher.commandDone.connect(self._on_command_done)
        self._update()

    # -- settings ---------------------------------------------------------------------

    def settings(self) -> dict:
        if self.config is None:
            return dict(DEFAULTS)
        try:
            self.config.reload_if_changed()
            return self.config.section("music")
        except Exception:  # noqa: BLE001 - a broken file means defaults
            return dict(DEFAULTS)

    @property
    def active(self) -> str | None:
        return self._active

    def lrclib_enabled(self) -> bool:
        return self.lyrics is not None and bool(self.settings().get("lrclib_lyrics", True))

    # -- sources ----------------------------------------------------------------------

    def _spotify_state(self) -> SpotifyState | None:
        state = getattr(self.bridge, "state", None)
        return state if isinstance(state, SpotifyState) else None

    def _candidates(self) -> list[mpris.Candidate]:
        candidates: list[mpris.Candidate] = []
        spotify = self._spotify_state()
        if spotify is not None:
            candidates.append(mpris.Candidate(SPOTIFY_KEY, "Spotify", spotify.is_playing and bool(spotify.uri),
                                              bool(spotify.uri)))
        settings = self.settings()
        if not settings.get("enabled", True):
            return candidates
        for info in self._players:
            # The extension tells more about Spotify than its MPRIS entry.
            if spotify is not None and info.short_name == "spotify":
                continue
            candidates.append(mpris.Candidate(info.bus_name, mpris.source_name(info), info.playing,
                                              info.has_song and info.status != "Stopped"))
        return candidates

    def _info(self, key: str | None) -> mpris.PlayerInfo | None:
        for info in self._players:
            if info.bus_name == key:
                return info
        return None

    def _on_players(self, players: object) -> None:
        if isinstance(players, tuple):
            self._players = players
            self._update()

    def _on_queue(self, queue: object) -> None:
        if self._active == SPOTIFY_KEY:
            self.queue = queue if isinstance(queue, SpotifyQueue) else None
            self.queueChanged.emit(self.queue)

    def _update(self, *_args) -> None:
        try:
            candidates = self._candidates()
            now = self._monotonic()
            for candidate in candidates:
                if candidate.playing and not self._was_playing.get(candidate.key, False):
                    self._started[candidate.key] = now
                self._was_playing[candidate.key] = candidate.playing
            keys = {candidate.key for candidate in candidates}
            for key in list(self._was_playing):
                if key not in keys:
                    self._was_playing.pop(key, None)
                    self._started.pop(key, None)
            settings = self.settings()
            ignored = settings.get("ignored_players", [])
            chosen = mpris.choose_source(candidates, self._active, self._started,
                                         str(settings.get("pinned_player", "") or ""),
                                         ignored if isinstance(ignored, list) else [])
            if chosen != self._active:
                self._log(f"Music: following {self._describe(chosen)}")
            switched = chosen != self._active
            self._active = chosen
            if chosen == SPOTIFY_KEY:
                state: SpotifyState | None = self._spotify_state()
            else:
                info = self._info(chosen)
                state = player_state(info) if info is not None else None
            self.state = state
            self.stateChanged.emit(state)
            if switched:
                self.queue = getattr(self.bridge, "queue", None) if chosen == SPOTIFY_KEY else None
                self.queueChanged.emit(self.queue)
        except Exception as error:  # noqa: BLE001 - runs as a slot
            self._log(f"Music: update failed: {error!r}")

    def _describe(self, key: str | None) -> str:
        if key is None:
            return "nothing (no player)"
        if key == SPOTIFY_KEY:
            return "Spotify (extension)"
        info = self._info(key)
        return f"{mpris.source_name(info)} ({key})" if info else key

    # -- the bridge's interface ---------------------------------------------------------

    def is_connected(self) -> bool:
        if self._active == SPOTIFY_KEY:
            return bool(self.bridge.is_connected())
        return self._active is not None and self.watcher is not None

    def request_state(self) -> bool:
        if self.watcher is not None:
            self.watcher.poll_soon()
        return bool(self.bridge.is_connected() and self.bridge.request_state())

    def transport(self, action: str, done: Callable[[str, str], None]) -> None:
        if self._active == SPOTIFY_KEY or self._active is None:
            self.bridge.transport(action, done)
            return
        info = self._info(self._active)
        method = {"play_pause": "PlayPause", "next": "Next", "previous": "Previous"}.get(action)
        if info is None or method is None or self.watcher is None:
            done("not_found", "The player is gone.")
            return
        label = mpris.source_name(info)

        def finished(ok: bool, error: str) -> None:
            if ok:
                done("performed", f"{label}: {action.replace('_', '/')}")
            else:
                done("failed", f"{label} did not accept {action.replace('_', '/')}.")

        self._pending[self.watcher.command(info.bus_name, method)] = finished

    def send_command(self, action: str, done: Callable[[bool, str], None] | None = None, **kwargs) -> int | None:
        if self._active == SPOTIFY_KEY:
            return self.bridge.send_command(action, done, **kwargs)
        info = self._info(self._active)
        if action != "seek" or info is None or self.watcher is None:
            return None  # like, Up next and lyrics commands are Spotify's
        position_ms = kwargs.get("position_ms")
        if isinstance(position_ms, bool) or not isinstance(position_ms, int) or position_ms < 0:
            return None
        if info.track_id and info.track_id != mpris.NO_TRACK and info.track_id.startswith("/"):
            token = self.watcher.command(info.bus_name, "SetPosition", info.track_id, position_ms * 1000)
        else:
            elapsed = (self._monotonic() - info.sampled) * 1e6 if info.playing else 0
            token = self.watcher.command(info.bus_name, "Seek", int(position_ms * 1000 - info.position_us - elapsed))
        self._pending[token] = done or (lambda ok, error: None)
        return token

    def _on_command_done(self, token: int, ok: bool, error: str) -> None:
        callback = self._pending.pop(token, None)
        if callback is not None:
            try:
                callback(ok, error)
            except Exception as failure:  # noqa: BLE001
                self._log(f"Music: command callback failed: {failure!r}")

    def request_lyrics(self, uri: str, done: Callable[[LyricsReply | None, str], None], *, title: str = "",
                       artist: str = "", album: str = "", duration_ms: float = 0) -> bool:
        if self._active == SPOTIFY_KEY:
            return self.bridge.request_lyrics(uri, done, title=title, artist=artist, album=album,
                                              duration_ms=duration_ms)
        if not self.lrclib_enabled():
            return False
        return self.lyrics.request(uri, done, title=title, artist=artist, album=album, duration_ms=duration_ms)

    def controls_for(self, state: SpotifyState | None) -> list[str] | None:
        """The now_playing ``controls`` list for ``state`` (None: leave the field out)."""
        if state is None or not state.uri:
            return None
        if isinstance(state, PlayerState):
            controls = list(state.controls)
            if self.lrclib_enabled() and state.title:
                controls.append("lyrics")
            return controls
        return None  # the extension's Spotify: decided by the service (like / lyrics)

    def _log(self, message: str) -> None:
        if self._log_function is not None:
            try:
                self._log_function(message)
            except Exception:  # noqa: BLE001
                pass


def media_config(directory: Path, logger: Callable[[str], None] | None = None):
    """media.json as a FeedsConfig (same rules as feeds.json)."""
    from .feeds.config import FeedsConfig

    config = FeedsConfig(directory / CONFIG_FILENAME, logger=logger)
    config.register("music", DEFAULTS)
    return config
