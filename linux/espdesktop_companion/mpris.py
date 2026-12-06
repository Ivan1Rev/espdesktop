"""Any MPRIS media player as a source for the display's Music widget (phase N15).

Linux players publish what they play on the session D-Bus under
``org.mpris.MediaPlayer2.<name>``: desktop apps (Spotify, VLC, Cider, Tidal
apps, Elisa, mpv with mpris) and browser tabs (Firefox, Chromium, Chrome,
Brave... playing SoundCloud, YouTube Music, Apple Music on the web).

* ``MprisWatcher`` reads every player once a second in a worker thread
  (dbus-python, one private bus connection used only by that thread) and
  sends ``PlayerInfo`` snapshots to the Qt thread. Commands (play/pause,
  next, previous, set position) run in the same thread, one after another.
  It never starts, stops or changes a player by itself: only a command the
  display sent does.
* The pure helpers decide what the display shows: ``source_name`` (a nice
  name: the app, or for a browser tab the site when the metadata names it),
  ``player_controls`` (what the player offers) and ``choose_source`` (the
  player that plays; of several, the one that started last; the last one is
  kept while paused; pinned / ignored players from media.json).
"""
from __future__ import annotations

import hashlib
import queue
import threading
import time
from dataclasses import dataclass, field
from typing import Callable, Iterable, Sequence
from urllib.parse import urlsplit

from PyQt6.QtCore import QObject, pyqtSignal

BUS_PREFIX = "org.mpris.MediaPlayer2."
OBJECT_PATH = "/org/mpris/MediaPlayer2"
ROOT_INTERFACE = "org.mpris.MediaPlayer2"
PLAYER_INTERFACE = "org.mpris.MediaPlayer2.Player"
NO_TRACK = "/org/mpris/MediaPlayer2/TrackList/NoTrack"
POLL_SECONDS = 1.0
CALL_TIMEOUT_S = 1.5
MAX_PLAYERS = 16
MAX_TEXT = 512

# Desktop apps by the first part of their bus name.
APP_NAMES = {
    "spotify": "Spotify",
    "vlc": "VLC",
    "mpv": "mpv",
    "cider": "Cider",
    "tidal-hifi": "TIDAL",
    "tidal": "TIDAL",
    "elisa": "Elisa",
    "rhythmbox": "Rhythmbox",
    "strawberry": "Strawberry",
    "audacious": "Audacious",
    "clementine": "Clementine",
    "amarok": "Amarok",
    "lollypop": "Lollypop",
    "deadbeef": "DeaDBeeF",
    "quodlibet": "Quod Libet",
    "apple-music": "Apple Music",
    "youtube-music": "YouTube Music",
    "youtubemusic": "YouTube Music",
    "soundcloud": "SoundCloud",
    "deezer": "Deezer",
    "spot": "Spot",
    "spotube": "Spotube",
    "plexamp": "Plexamp",
}
BROWSERS = {
    "firefox": "Firefox",
    "chromium": "Chromium",
    "chrome": "Chrome",
    "google-chrome": "Chrome",
    "brave": "Brave",
    "vivaldi": "Vivaldi",
    "opera": "Opera",
    "msedge": "Edge",
    "edge": "Edge",
    "librewolf": "LibreWolf",
    "zen": "Zen",
    "floorp": "Floorp",
    "plasma-browser-integration": "",
    "kdeconnect": "",
}
# Sites by the end of a host name (the page's URL, or where the cover comes from).
SITES = (
    ("music.youtube.com", "YouTube Music"),
    ("soundcloud.com", "SoundCloud"),
    ("sndcdn.com", "SoundCloud"),
    ("music.apple.com", "Apple Music"),
    ("mzstatic.com", "Apple Music"),
    ("listen.tidal.com", "TIDAL"),
    ("tidal.com", "TIDAL"),
    ("open.spotify.com", "Spotify"),
    ("scdn.co", "Spotify"),
    ("deezer.com", "Deezer"),
    ("dzcdn.net", "Deezer"),
    ("bandcamp.com", "Bandcamp"),
    ("bcbits.com", "Bandcamp"),
    ("music.amazon.com", "Amazon Music"),
    ("mixcloud.com", "Mixcloud"),
    ("youtube.com", "YouTube"),
    ("ytimg.com", "YouTube"),
    ("youtu.be", "YouTube"),
)


@dataclass(frozen=True)
class PlayerInfo:
    """One player as read at ``sampled`` (monotonic seconds)."""

    bus_name: str
    identity: str = ""
    desktop_entry: str = ""
    status: str = "Stopped"  # Playing, Paused or Stopped
    title: str = ""
    artists: tuple[str, ...] = ()
    album: str = ""
    length_us: int = 0
    position_us: int = 0
    track_id: str = ""
    art_url: str = ""
    url: str = ""
    can_control: bool = False
    can_play: bool = False
    can_pause: bool = False
    can_next: bool = False
    can_previous: bool = False
    can_seek: bool = False
    rate: float = 1.0
    sampled: float = 0.0
    sampled_wall_ms: float = 0.0

    @property
    def playing(self) -> bool:
        return self.status == "Playing"

    @property
    def has_song(self) -> bool:
        return bool(self.title or self.url)

    @property
    def short_name(self) -> str:
        """``firefox`` for ``org.mpris.MediaPlayer2.firefox.instance_1_42``."""
        rest = self.bus_name[len(BUS_PREFIX):] if self.bus_name.startswith(BUS_PREFIX) else self.bus_name
        return rest.split(".", 1)[0].lower()

    def content_key(self) -> str:
        """Changes when the song changes (the track id, else the texts)."""
        if self.track_id and self.track_id != NO_TRACK:
            return self.track_id
        text = "\x1f".join((self.title, ",".join(self.artists), self.album, self.url))
        return "h" + hashlib.sha256(text.encode("utf-8", "replace")).hexdigest()[:20]


# -- pure helpers --------------------------------------------------------------------


def _host(url: str) -> str:
    try:
        return (urlsplit(url).hostname or "").lower()
    except ValueError:
        return ""


def site_name(*urls: str) -> str:
    """The streaming site named by any of ``urls`` ("" when none is known)."""
    for url in urls:
        host = _host(url) if url else ""
        if not host:
            continue
        for suffix, name in SITES:
            if host == suffix or host.endswith("." + suffix):
                return name
    return ""


def _clean_identity(identity: str) -> str:
    identity = " ".join(identity.split())[:64]
    for prefix in ("Mozilla ", "Google "):
        if identity.startswith(prefix) and len(identity) > len(prefix):
            identity = identity[len(prefix):]
    if identity.lower().endswith(" media player"):
        identity = identity[: -len(" media player")]
    return identity


def is_browser(info: PlayerInfo) -> bool:
    if info.short_name in BROWSERS:
        return True
    lowered = (info.identity + " " + info.desktop_entry).lower()
    return any(name in lowered for name in ("firefox", "chrom", "brave", "vivaldi", "opera", "edge", "librewolf"))


def source_name(info: PlayerInfo) -> str:
    """What the player shows as the song's source: "SoundCloud", "Spotify", "Firefox"."""
    if is_browser(info):
        site = site_name(info.url, info.art_url)
        if site:
            return site
        browser = BROWSERS.get(info.short_name, "")
        return browser or _clean_identity(info.identity) or "Browser"
    app = APP_NAMES.get(info.short_name)
    if app:
        return app
    return _clean_identity(info.identity) or info.short_name.capitalize() or "Music"


def source_id(info: PlayerInfo) -> str:
    """applicationIdentifier: ``mpris.<name>`` (stable across instances)."""
    return "mpris." + (info.short_name or "player")


def player_controls(info: PlayerInfo) -> list[str]:
    """Contract names of the controls the player offers, in the contract's order."""
    if not info.can_control:
        return []
    controls: list[str] = []
    if info.can_play or info.can_pause:
        controls.append("play_pause")
    if info.can_next:
        controls.append("next")
    if info.can_previous:
        controls.append("previous")
    if info.can_seek and info.length_us > 0:
        controls.append("seek")
    return controls


def matches(pattern: str, key: str, name: str) -> bool:
    """A media.json entry ("firefox", "Spotify", "org.mpris.MediaPlayer2.vlc") matches a source."""
    pattern = pattern.strip().lower()
    if not pattern:
        return False
    key = key.lower()
    return pattern == key or pattern == name.lower() or (
        key.startswith(BUS_PREFIX.lower()) and key[len(BUS_PREFIX):].split(".", 1)[0] == pattern
    ) or (pattern.startswith(BUS_PREFIX.lower()) and key.startswith(pattern))


@dataclass(frozen=True)
class Candidate:
    key: str  # "spotify" (the extension) or a bus name
    name: str  # what source_name says
    playing: bool
    has_song: bool


def choose_source(
    candidates: Sequence[Candidate],
    previous: str | None,
    started: dict[str, float],
    pinned: str = "",
    ignored: Iterable[str] = (),
) -> str | None:
    """The key the display follows.

    Pinned wins (playing or not) while it exists. Otherwise the player that
    plays; of several, the one that started playing last. Nothing plays: the
    one followed before (kept while paused), else a player with a song, else
    any.
    """
    ignored = [item for item in ignored if isinstance(item, str) and item.strip()]
    usable = [c for c in candidates if not any(matches(p, c.key, c.name) for p in ignored)]
    if not usable:
        return None
    if pinned:
        for candidate in usable:
            if matches(pinned, candidate.key, candidate.name):
                return candidate.key
    playing = [c for c in usable if c.playing and c.has_song]
    if playing:
        return max(playing, key=lambda c: (started.get(c.key, 0.0), c.key == previous)).key
    for candidate in usable:
        if candidate.key == previous:
            return candidate.key
    with_song = [c for c in usable if c.has_song]
    return (with_song or usable)[0].key


# -- reading D-Bus values ---------------------------------------------------------------


def _text(value: object) -> str:
    if isinstance(value, str):
        return " ".join(str(value).split())[:MAX_TEXT]
    return ""


def _number(value: object) -> int:
    try:
        if isinstance(value, bool):
            return 0
        number = int(value)  # dbus.Int64 / UInt64 / Double
    except (TypeError, ValueError, OverflowError):
        return 0
    return number if 0 <= number < 2**62 else 0


def parse_player(bus_name: str, root: dict, player: dict, sampled: float = 0.0,
                 sampled_wall_ms: float = 0.0) -> PlayerInfo:
    """A PlayerInfo from the two GetAll answers (plain or dbus-python values)."""
    meta = player.get("Metadata") or {}
    if not isinstance(meta, dict):
        meta = {}
    artists = meta.get("xesam:artist") or ()
    if isinstance(artists, str):
        artists = (artists,)
    artist_names = tuple(name for name in (_text(item) for item in list(artists)[:8]) if name)
    status = _text(player.get("PlaybackStatus"))
    try:
        rate = float(player.get("Rate", 1.0))
    except (TypeError, ValueError):
        rate = 1.0
    return PlayerInfo(
        bus_name=bus_name,
        identity=_text(root.get("Identity")),
        desktop_entry=_text(root.get("DesktopEntry")),
        status=status if status in ("Playing", "Paused", "Stopped") else "Stopped",
        title=_text(meta.get("xesam:title")),
        artists=artist_names,
        album=_text(meta.get("xesam:album")),
        length_us=_number(meta.get("mpris:length")),
        position_us=_number(player.get("Position")),
        track_id=_text(str(meta.get("mpris:trackid", "")) if meta.get("mpris:trackid") is not None else ""),
        art_url=_text(meta.get("mpris:artUrl"))[:4096] if isinstance(meta.get("mpris:artUrl"), str) else "",
        url=_text(meta.get("xesam:url")),
        can_control=bool(player.get("CanControl", False)),
        can_play=bool(player.get("CanPlay", False)),
        can_pause=bool(player.get("CanPause", False)),
        can_next=bool(player.get("CanGoNext", False)),
        can_previous=bool(player.get("CanGoPrevious", False)),
        can_seek=bool(player.get("CanSeek", False)),
        rate=rate if 0.0 < rate <= 16.0 else 1.0,
        sampled=sampled,
        sampled_wall_ms=sampled_wall_ms,
    )


# -- the watcher -----------------------------------------------------------------------


@dataclass
class _Command:
    bus_name: str
    method: str
    args: tuple
    token: int


class MprisWatcher(QObject):
    """Reads the MPRIS players in a worker thread; ``playersChanged`` carries a
    tuple of PlayerInfo (sorted by bus name) whenever one changed;
    ``commandDone(token, ok, error)`` answers ``command``."""

    playersChanged = pyqtSignal(object)
    commandDone = pyqtSignal(int, bool, str)

    def __init__(self, poll_seconds: float = POLL_SECONDS, logger: Callable[[str], None] | None = None,
                 parent: QObject | None = None) -> None:
        super().__init__(parent)
        self._poll = max(0.25, float(poll_seconds))
        self._log_function = logger
        self._commands: queue.Queue[_Command | None] = queue.Queue()
        self._thread: threading.Thread | None = None
        self._stop = threading.Event()
        self._next_token = 0
        self.available = True
        self.players: tuple[PlayerInfo, ...] = ()
        self.playersChanged.connect(self._remember)

    def set_poll_seconds(self, seconds: object) -> None:
        try:
            self._poll = min(10.0, max(0.25, float(seconds)))  # type: ignore[arg-type]
        except (TypeError, ValueError):
            pass

    def _remember(self, players: object) -> None:
        if isinstance(players, tuple):
            self.players = players

    def start(self) -> bool:
        if self._thread is not None and self._thread.is_alive():
            return True
        try:
            import dbus  # noqa: F401 - checked here so a missing module fails soft
        except Exception as error:  # noqa: BLE001
            self.available = False
            self._log(f"Music: MPRIS players unavailable (python dbus module: {error!r})")
            return False
        self._stop.clear()
        self._thread = threading.Thread(target=self._run, name="espdesktop-mpris", daemon=True)
        self._thread.start()
        return True

    def stop(self) -> None:
        self._stop.set()
        self._commands.put(None)
        thread, self._thread = self._thread, None
        if thread is not None:
            thread.join(timeout=3.0)

    def command(self, bus_name: str, method: str, *args: object) -> int:
        """Queue a Player method call; the answer comes as commandDone(token, ...)."""
        self._next_token += 1
        self._commands.put(_Command(bus_name, method, tuple(args), self._next_token))
        return self._next_token

    def poll_soon(self) -> None:
        self._commands.put(_Command("", "", (), 0))

    # -- worker thread ---------------------------------------------------------------

    def _run(self) -> None:
        import dbus

        try:
            bus = dbus.SessionBus(private=True)
        except Exception as error:  # noqa: BLE001
            self.available = False
            self._log(f"Music: no session D-Bus for MPRIS players: {error!r}")
            return
        last: tuple[PlayerInfo, ...] | None = None
        signature: tuple | None = None
        try:
            while not self._stop.is_set():
                try:
                    players = self._read_all(bus, dbus)
                except Exception as error:  # noqa: BLE001
                    self._log(f"Music: reading MPRIS players failed: {error!r}")
                    players = last or ()
                new_signature = tuple(_signature(item) for item in players)
                if new_signature != signature:
                    signature = new_signature
                    last = players
                    self.playersChanged.emit(players)
                deadline = time.monotonic() + self._poll
                while not self._stop.is_set():
                    timeout = deadline - time.monotonic()
                    if timeout <= 0:
                        break
                    try:
                        item = self._commands.get(timeout=timeout)
                    except queue.Empty:
                        break
                    if item is None:
                        return
                    if item.method:
                        ok, error = self._call(bus, dbus, item)
                        self.commandDone.emit(item.token, ok, error)
                        time.sleep(0.15)  # let the player update before reading it again
                    break
        finally:
            try:
                bus.close()
            except Exception:  # noqa: BLE001
                pass

    def _read_all(self, bus, dbus) -> tuple[PlayerInfo, ...]:
        names = [str(name) for name in bus.list_names() if str(name).startswith(BUS_PREFIX)]
        players: list[PlayerInfo] = []
        for name in sorted(names)[:MAX_PLAYERS]:
            try:
                proxy = bus.get_object(name, OBJECT_PATH, introspect=False)
                properties = dbus.Interface(proxy, "org.freedesktop.DBus.Properties")
                root = properties.GetAll(ROOT_INTERFACE, timeout=CALL_TIMEOUT_S)
                player = properties.GetAll(PLAYER_INTERFACE, timeout=CALL_TIMEOUT_S)
            except Exception:  # noqa: BLE001 - a player that went away or does not answer
                continue
            players.append(parse_player(name, dict(root), dict(player), time.monotonic(), time.time() * 1000.0))
        return tuple(players)

    def _call(self, bus, dbus, item: _Command) -> tuple[bool, str]:
        try:
            proxy = bus.get_object(item.bus_name, OBJECT_PATH, introspect=False)
            player = dbus.Interface(proxy, PLAYER_INTERFACE)
            args = list(item.args)
            if item.method == "SetPosition":
                args = [dbus.ObjectPath(str(args[0])), dbus.Int64(int(args[1]))]
            elif item.method == "Seek":
                args = [dbus.Int64(int(args[0]))]
            getattr(player, item.method)(*args, timeout=CALL_TIMEOUT_S)
            return True, ""
        except Exception as error:  # noqa: BLE001
            return False, str(error)[:200]

    def _log(self, message: str) -> None:
        if self._log_function is not None:
            try:
                self._log_function(message)
            except Exception:  # noqa: BLE001
                pass


def _signature(info: PlayerInfo) -> tuple:
    """What counts as a change: everything but the position, plus the position
    rounded to 2 s (so a seek or a stall shows, a running song does not)."""
    return (info.bus_name, info.identity, info.status, info.title, info.artists, info.album, info.length_us,
            info.track_id, info.art_url, info.url, info.can_control, info.can_play, info.can_pause,
            info.can_next, info.can_previous, info.can_seek,
            int((info.position_us / 1e6 - (info.sampled if info.playing else 0.0)) // 2))
