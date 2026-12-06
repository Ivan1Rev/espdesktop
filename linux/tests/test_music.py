"""Phase N15: the Music widget for any player (mpris.py, music.py, lrclib.py, now_playing.py)."""
from __future__ import annotations

import base64
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from spotify_support import FakeBridge, FakeClock, Sink, application, make_state, wait_until  # noqa: E402

from PyQt6.QtCore import QObject, pyqtSignal  # noqa: E402

from espdesktop_companion import mpris  # noqa: E402
from espdesktop_companion.lrclib import best_search_result, parse_lrc, reply_from_record, song_key  # noqa: E402
from espdesktop_companion.music import MusicHub, PlayerState, media_config, player_state  # noqa: E402
from espdesktop_companion.now_playing import (  # noqa: E402
    ArtworkError,
    NowPlayingService,
    build_now_playing,
    lyrics_possible,
    likeable,
    open_artwork_url_allowed,
    read_local_artwork,
    validate_extension_fields,
)
from espdesktop_companion.protocol import Protocol  # noqa: E402

APP = application()


def player(name="firefox.instance_1_42", **fields) -> mpris.PlayerInfo:
    values = dict(identity="Mozilla Firefox", status="Playing", title="Song", artists=("Artist",), album="Album",
                  length_us=200_000_000, position_us=10_000_000, track_id="/org/mpris/MediaPlayer2/track/1",
                  can_control=True, can_play=True, can_pause=True, can_next=True, can_previous=True,
                  can_seek=True, sampled=1000.0, sampled_wall_ms=1_700_000_000_000.0)
    values.update(fields)
    return mpris.PlayerInfo(bus_name=mpris.BUS_PREFIX + name, **values)


class FakeWatcher(QObject):
    playersChanged = pyqtSignal(object)
    commandDone = pyqtSignal(int, bool, str)

    def __init__(self) -> None:
        super().__init__()
        self.calls: list[tuple] = []
        self.polls = 0

    def command(self, bus_name, method, *args) -> int:
        self.calls.append((bus_name, method, args))
        return len(self.calls)

    def poll_soon(self) -> None:
        self.polls += 1


class Naming(unittest.TestCase):
    def test_browser_tabs_are_named_by_their_site(self):
        self.assertEqual(mpris.source_name(player(url="https://soundcloud.com/a/b")), "SoundCloud")
        self.assertEqual(mpris.source_name(player(url="https://music.youtube.com/watch?v=x")), "YouTube Music")
        self.assertEqual(mpris.source_name(player(art_url="https://is1-ssl.mzstatic.com/a.jpg")), "Apple Music")
        self.assertEqual(mpris.source_name(player("chromium.instance123", identity="Chromium",
                                                  art_url="https://i1.sndcdn.com/x.jpg")), "SoundCloud")
        # Nothing names the site: the browser.
        self.assertEqual(mpris.source_name(player()), "Firefox")
        self.assertEqual(mpris.source_name(player("brave.instance9", identity="Brave")), "Brave")

    def test_apps_by_bus_name_or_identity(self):
        self.assertEqual(mpris.source_name(player("spotify", identity="Spotify")), "Spotify")
        self.assertEqual(mpris.source_name(player("vlc", identity="VLC media player")), "VLC")
        self.assertEqual(mpris.source_name(player("tidal-hifi", identity="tidal-hifi")), "TIDAL")
        self.assertEqual(mpris.source_name(player("someplayer", identity="Some Player")), "Some Player")
        self.assertEqual(mpris.source_id(player("vlc")), "mpris.vlc")

    def test_controls_follow_the_player(self):
        self.assertEqual(mpris.player_controls(player()), ["play_pause", "next", "previous", "seek"])
        self.assertEqual(mpris.player_controls(player(can_next=False, can_seek=False)), ["play_pause", "previous"])
        self.assertEqual(mpris.player_controls(player(length_us=0)), ["play_pause", "next", "previous"])
        self.assertEqual(mpris.player_controls(player(can_control=False)), [])

    def test_parse_player_reads_dbus_like_values(self):
        info = mpris.parse_player(mpris.BUS_PREFIX + "vlc", {"Identity": "VLC media player"}, {
            "PlaybackStatus": "Paused", "Position": 5_000_000, "CanControl": True, "CanPlay": True,
            "Metadata": {"xesam:title": "  A   song ", "xesam:artist": ["One", "Two"], "mpris:length": 9_000_000,
                         "mpris:trackid": "/org/videolan/vlc/playlist/3", "mpris:artUrl": "file:///tmp/a.png"},
        })
        self.assertEqual((info.title, info.artists, info.status, info.length_us), ("A song", ("One", "Two"), "Paused",
                                                                                  9_000_000))
        self.assertEqual(info.art_url, "file:///tmp/a.png")
        self.assertEqual(mpris.parse_player("x", {}, {"PlaybackStatus": "Bogus"}).status, "Stopped")


class Choosing(unittest.TestCase):
    C = mpris.Candidate

    def test_the_player_that_started_last_wins(self):
        candidates = [self.C("a", "A", True, True), self.C("b", "B", True, True)]
        self.assertEqual(mpris.choose_source(candidates, None, {"a": 5, "b": 9}), "b")
        self.assertEqual(mpris.choose_source(candidates, None, {"a": 10, "b": 9}), "a")

    def test_the_last_one_is_kept_while_paused(self):
        candidates = [self.C("a", "A", False, True), self.C("b", "B", False, True)]
        self.assertEqual(mpris.choose_source(candidates, "b", {}), "b")
        self.assertEqual(mpris.choose_source(candidates, None, {}), "a")
        self.assertIsNone(mpris.choose_source([], "b", {}))

    def test_pinned_and_ignored(self):
        candidates = [self.C(mpris.BUS_PREFIX + "vlc", "VLC", True, True),
                      self.C(mpris.BUS_PREFIX + "firefox.instance_1", "SoundCloud", False, True)]
        self.assertEqual(mpris.choose_source(candidates, None, {}, pinned="firefox"), candidates[1].key)
        self.assertEqual(mpris.choose_source(candidates, None, {}, pinned="SoundCloud"), candidates[1].key)
        self.assertEqual(mpris.choose_source(candidates, None, {}, ignored=["vlc"]), candidates[1].key)
        self.assertIsNone(mpris.choose_source(candidates, None, {}, ignored=["vlc", "SoundCloud"]))


class Lyrics(unittest.TestCase):
    def test_lrc_lines(self):
        lines = parse_lrc("[ar:x]\n[00:01.50]One\n[00:03.2][00:10.00]Two\nplain\n[01:02]Three")
        self.assertEqual([(line.t, line.text) for line in lines],
                         [(1500, "One"), (3200, "Two"), (10000, "Two"), (62000, "Three")])

    def test_records(self):
        synced = reply_from_record({"syncedLyrics": "[00:01.00]Hi", "plainLyrics": "Hi"}, "u")
        self.assertTrue(synced.synced and synced.source == "lrclib")
        plain = reply_from_record({"syncedLyrics": None, "plainLyrics": "a\nb"}, "u")
        self.assertFalse(plain.synced)
        self.assertEqual(len(plain.lines), 2)
        self.assertIsNone(reply_from_record({"instrumental": True}, "u"))
        results = [{"duration": 100, "plainLyrics": "x"}, {"duration": 201, "syncedLyrics": "[00:01]y"},
                   {"duration": 199, "plainLyrics": "z"}]
        self.assertEqual(best_search_result(results, 200.0)["duration"], 201)
        self.assertIsNone(best_search_result(results, 50.0))
        self.assertEqual(song_key(" Song ", "ARTIST", 200_400), ("song", "artist", 200))


class Messages(unittest.TestCase):
    def test_a_player_state_names_its_source_and_controls(self):
        state = player_state(player(url="https://soundcloud.com/x", can_next=False))
        self.assertIsInstance(state, PlayerState)
        self.assertTrue(state.uri.startswith("mpris:firefox:"))
        fields = build_now_playing(state, None, 3, has_artwork=False, now=1000.0)
        self.assertEqual(fields["applicationName"], "SoundCloud")
        self.assertEqual(fields["applicationIdentifier"], "mpris.firefox")
        self.assertEqual(fields["controls"], ["play_pause", "previous", "seek", "lyrics"])
        self.assertNotIn("liked", fields)
        self.assertFalse(likeable(state))
        self.assertTrue(lyrics_possible(state))
        self.assertTrue(validate_extension_fields(fields))
        protocol = Protocol.load()
        message = protocol.message("now_playing", **fields)
        self.assertTrue(protocol.validate(message, "mac_to_panel", "connected"))

    def test_spotify_keeps_its_extras(self):
        fields = build_now_playing(make_state(liked=True), None, 1, has_artwork=False, now=1000.0)
        self.assertEqual(fields["applicationName"], "Spotify")
        self.assertEqual(fields["controls"], ["play_pause", "next", "previous", "seek", "like", "queue", "lyrics"])
        ad = build_now_playing(make_state(media_type="ad", uri="spotify:ad:aaaaaaaaaaaaaaaaaaaaaa"), None, 1,
                               has_artwork=False, now=1000.0)
        self.assertNotIn("like", ad["controls"])
        stopped = build_now_playing(None, None, 1, has_artwork=False, now=1000.0)
        self.assertNotIn("controls", stopped)
        self.assertFalse(validate_extension_fields({"controls": ["dance"]}))
        self.assertFalse(validate_extension_fields({"controls": ["next", "next"]}))

    def test_cover_sources(self):
        self.assertTrue(open_artwork_url_allowed("https://i1.sndcdn.com/artworks-x-t500x500.jpg"))
        self.assertTrue(open_artwork_url_allowed("file:///home/user/.cache/cover.png"))
        self.assertTrue(open_artwork_url_allowed("data:image/png;base64,AAAA"))
        for url in ("http://i1.sndcdn.com/a.jpg", "https://192.168.0.1/a.jpg", "https://localhost/a.jpg",
                    "https://nas.local/a.jpg", "https://user:pw@host.com/a.jpg", "https://host.com:8443/a.jpg",
                    "ftp://host.com/a", "file://otherhost/a.png", "", None):
            self.assertFalse(open_artwork_url_allowed(url), url)
        png = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==")
        self.assertEqual(read_local_artwork("data:image/png;base64," + base64.b64encode(png).decode()), png)
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "c.png"
            path.write_bytes(png)
            self.assertEqual(read_local_artwork(path.as_uri()), png)
            with self.assertRaises(ArtworkError):
                read_local_artwork((Path(folder) / "missing.png").as_uri())


class Hub(unittest.TestCase):
    def setUp(self):
        self.app = application()
        self.clock = FakeClock()
        self.bridge = FakeBridge()
        self.watcher = FakeWatcher()
        self.logs: list[str] = []
        self.hub = MusicHub(self.bridge, self.watcher, monotonic=self.clock.monotonic, logger=self.logs.append)

    def test_follows_the_player_that_plays_and_routes_controls_to_it(self):
        self.bridge.push_state(make_state(playing=False))
        self.assertEqual(self.hub.active, "spotify")
        self.clock.advance(1)
        firefox = player(url="https://soundcloud.com/x")
        self.watcher.playersChanged.emit((firefox,))
        self.assertEqual(self.hub.active, firefox.bus_name)
        self.assertIsInstance(self.hub.state, PlayerState)
        done = []
        self.hub.transport("next", lambda *result: done.append(result))
        self.assertEqual(self.watcher.calls[-1], (firefox.bus_name, "Next", ()))
        self.watcher.commandDone.emit(1, True, "")
        self.assertEqual(done[-1][0], "performed")
        self.assertEqual(self.bridge.transports, [])  # Spotify untouched
        self.hub.send_command("seek", lambda ok, error: None, position_ms=30_000)
        self.assertEqual(self.watcher.calls[-1], (firefox.bus_name, "SetPosition", (firefox.track_id, 30_000_000)))
        self.assertIsNone(self.hub.send_command("like", None, uri="spotify:track:x"))
        # Paused: kept. Spotify starts playing later: Spotify.
        self.watcher.playersChanged.emit((player(url="https://soundcloud.com/x", status="Paused"),))
        self.assertEqual(self.hub.active, firefox.bus_name)
        self.clock.advance(1)
        self.bridge.push_state(make_state(playing=True))
        self.assertEqual(self.hub.active, "spotify")
        self.hub.transport("play_pause", lambda *result: None)
        self.assertEqual(self.bridge.transports, ["play_pause"])

    def test_spotify_mpris_entry_is_skipped_while_the_extension_reports(self):
        self.bridge.push_state(make_state(playing=False))
        self.watcher.playersChanged.emit((player("spotify", identity="Spotify"),))
        self.assertEqual(self.hub.active, "spotify")
        self.bridge.push_state(None)  # extension gone: Spotify through MPRIS
        self.assertEqual(self.hub.active, mpris.BUS_PREFIX + "spotify")

    def test_seek_without_a_track_id_is_relative(self):
        info = player("vlc", identity="VLC", track_id="", position_us=10_000_000, status="Paused")
        self.watcher.playersChanged.emit((info,))
        self.hub.send_command("seek", None, position_ms=40_000)
        self.assertEqual(self.watcher.calls[-1], (info.bus_name, "Seek", (30_000_000,)))

    def test_media_json_pins_and_ignores(self):
        with tempfile.TemporaryDirectory() as folder:
            config = media_config(Path(folder))
            config.load()
            data = json.loads((Path(folder) / "media.json").read_text())
            self.assertEqual(data["music"]["pinned_player"], "")
            data["music"]["ignored_players"] = ["firefox"]
            (Path(folder) / "media.json").write_text(json.dumps(data))
            os.utime(Path(folder) / "media.json", ns=(1, 2))
            hub = MusicHub(self.bridge, self.watcher, config=config, monotonic=self.clock.monotonic)
            self.watcher.playersChanged.emit((player(), player("vlc", identity="VLC", status="Paused")))
            self.assertEqual(hub.active, mpris.BUS_PREFIX + "vlc")

    def test_service_sends_the_player_and_lyrics_from_lrclib(self):
        sink = Sink()
        asked = []

        class Lyrics:
            def request(self, uri, done, **track):
                asked.append(track)
                return True

        self.hub.lyrics = Lyrics()
        service = NowPlayingService(self.hub, sink.send_message, sink.send_binary, monotonic=self.clock.monotonic)
        service.start_session(["now_playing_popup", "now_playing_lyrics"], 480)
        self.watcher.playersChanged.emit((player(url="https://music.youtube.com/watch?v=x"),))
        self.assertTrue(wait_until(lambda: bool(sink.of_type("now_playing"))))
        message = sink.of_type("now_playing")[-1]
        self.assertEqual(message["applicationName"], "YouTube Music")
        self.assertIn("lyrics", message["controls"])
        results = []
        service.invoke_action(f"spotify.lyrics.{message['generation']}", lambda *r: results.append(r))
        self.assertEqual(results, [("performed", "")])
        self.assertEqual(asked[-1]["title"], "Song")
        service.invoke_action("spotify.play_pause", lambda *r: results.append(r))
        self.assertEqual(self.watcher.calls[-1][1], "PlayPause")


if __name__ == "__main__":
    unittest.main()
