"""CompanionClient wiring of the info feeds: nothing for a display that does not ask,
the asked kinds for one that does, request routing, and that a broken feed
layer can never stop the session. No network, no real tools, no display."""
from __future__ import annotations

import json
import os
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from espdesktop_companion import audio, feeds, hyprland, shortcuts  # noqa: E402

from feeds_support import FakeClock, FakeFeed, application, fixture, inline_runner, pump  # noqa: E402

# What the firmware installed today sends: the Spotify pop-up and nothing else.
TODAYS_FIRMWARE = {"type": "auth.accepted", "capabilityVersion": 24, "features": ["now_playing_popup"],
                   "artworkSide": 220}
STOCK_FIRMWARE = {"type": "auth.accepted", "capabilityVersion": 24}


def example(name: str) -> dict:
    """The fields of a realistic fixture message (without type, protocol, generation)."""
    message = dict(next(entry["message"] for entry in fixture("info_feed_messages.json") if entry["name"] == name))
    for key in ("protocol", "type", "generation"):
        message.pop(key)
    return message


class FakeConnection:
    def __init__(self) -> None:
        self.texts: list[str] = []
        self.frames: list[bytes] = []

    def send_text(self, text: str) -> None:
        self.texts.append(text)

    def send_binary(self, data: bytes) -> None:
        self.frames.append(bytes(data))

    def close(self) -> None:
        pass

    def join(self, timeout: float = 0) -> None:
        pass


class InfoFeedWiringTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        application()

    def setUp(self) -> None:
        from espdesktop_companion import client as client_module
        from espdesktop_companion.config import Config
        self.client_module = client_module
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.logs: list[str] = []
        # No desktop tool runs at any point of a test: the client's own timers
        # (lock, focus, time zone) keep firing while the event loop is pumped.
        for patcher in (
            mock.patch.object(client_module, "log", self.logs.append),
            mock.patch.object(client_module, "lock_state", return_value=False),
            mock.patch.object(client_module, "timezone_identifier", return_value="Europe/London"),
            mock.patch.object(hyprland, "running", return_value=False),
            mock.patch.object(shortcuts, "available", return_value=False),
            mock.patch.object(audio, "available", return_value=False),
        ):
            patcher.start()
            self.addCleanup(patcher.stop)
        self.client = client_module.CompanionClient(Config(path=self.folder / "config.json"))
        self.addCleanup(self.client.shutdown)
        self.client.capability_version = 24
        self.connection = FakeConnection()
        self.client.connection = self.connection
        self.clock = FakeClock()

    # -- helpers --------------------------------------------------------------------

    def messages(self) -> list[dict]:
        return [json.loads(text) for text in self.connection.texts]

    def types(self) -> list[str]:
        return [message["type"] for message in self.messages()]

    def info(self) -> list[dict]:
        return [message for message in self.messages() if message["type"].startswith("info.")]

    def results(self) -> list[str]:
        return [message["status"] for message in self.messages() if message["type"] == "action.result"]

    def install(self, *fake_feeds: FakeFeed) -> list[FakeFeed]:
        """Swap the real feeds for fake ones, wired to the client exactly like the real manager."""
        self.client.feeds.shutdown()
        self.client.feeds = feeds.FeedManager(
            list(fake_feeds),
            feeds.FeedsConfig(self.folder / "feeds.json", logger=self.logs.append),
            send=self.client._send_info_message,
            validate=lambda message_type, fields: feeds.contract_accepts(self.client.protocol, message_type, fields),
            logger=self.logs.append,
            clock=self.clock.monotonic,
            wall=self.clock.time,
            rng=lambda: 0.5,
            runner=inline_runner,
            parent=self.client,
        )
        return list(fake_feeds)

    def authenticate(self, accepted: dict) -> None:
        """Run the client's real auth.accepted handling (the desktop tools are switched off in setUp)."""
        self.client.state = "authenticating"
        self.client._authenticated(accepted)
        pump(0.15)

    def tick(self, advance: float = 0.0) -> None:
        self.clock.advance(advance)
        self.client.feeds._tick()

    def act(self, action_id: str, request: str = "in-1") -> None:
        self.client._handle_action({"kind": "action", "requestId": request, "actionId": action_id})

    def three_fakes(self) -> list[FakeFeed]:
        return self.install(
            FakeFeed("weather", [example("info weather")]),
            FakeFeed("perf", [example("info perf")], live=True),
            FakeFeed("display", [example("info display")]),
        )

    # -- the real feeds are there and idle -------------------------------------------

    def test_the_client_has_the_six_feeds_and_starts_nothing(self) -> None:
        manager = self.client.feeds
        self.assertIsNotNone(manager)
        self.assertEqual(manager.kinds, ("weather", "perf", "display", "claude_usage", "trading", "calendar"))
        self.assertEqual(manager.active, ())
        self.assertIsNone(manager._pool)
        self.assertFalse(manager._timer.isActive())
        self.assertFalse((self.folder / "feeds.json").exists())  # nothing written by merely creating the client

    def test_start_writes_feeds_json_next_to_config_json_and_collects_nothing(self) -> None:
        collectors = [mock.patch.object(entry.feed, "collect", side_effect=AssertionError("must not collect"))
                      for entry in self.client.feeds._entries.values()]
        for patcher in collectors:
            patcher.start()
            self.addCleanup(patcher.stop)
        with mock.patch.object(self.client, "start_spotify"), mock.patch.object(self.client, "connect_saved"):
            self.client.start()
            self.client.start()
        path = self.folder / "feeds.json"
        data = json.loads(path.read_text(encoding="utf-8"))
        self.assertEqual(list(data), ["version", "weather", "perf", "display", "claude_usage", "trading", "calendar"])
        self.assertEqual(data["weather"], {"enabled": True, "label": "London", "latitude": 51.5072,
                                           "longitude": -0.1276, "unit": "C", "interval_seconds": 900})
        self.assertEqual(path.stat().st_mode & 0o777, 0o600)
        self.assertEqual(len([line for line in self.logs if "created" in line]), 1)
        pump(0.1)
        self.assertEqual(self.client.feeds.active, ())

    # -- a display that does not ask gets nothing -------------------------------------

    def test_todays_firmware_and_stock_firmware_get_no_info_messages(self) -> None:
        for accepted in (TODAYS_FIRMWARE, STOCK_FIRMWARE):
            with self.subTest(features=accepted.get("features")):
                self.connection.texts.clear()
                manager = self.client.feeds
                collects = []
                for entry in manager._entries.values():
                    patcher = mock.patch.object(entry.feed, "collect", side_effect=AssertionError("must not collect"))
                    collects.append(patcher.start())
                    self.addCleanup(patcher.stop)
                refuse = OSError("nothing may be started or fetched")
                with mock.patch("subprocess.Popen", side_effect=refuse) as popen, \
                        mock.patch("urllib.request.urlopen", side_effect=refuse) as urlopen, \
                        mock.patch("urllib.request.OpenerDirector.open", side_effect=refuse) as opened:
                    self.authenticate(accepted)
                    pump(0.3)
                    # Even a direct send or a refresh request cannot produce one.
                    self.assertFalse(self.client._send_info_message("info.weather", example("info weather")))
                    self.assertFalse(manager.refresh("weather"))
                    pump(0.1)
                popen.assert_not_called()  # no nvidia-smi, ddcutil or hyprctl
                urlopen.assert_not_called()  # no weather request
                opened.assert_not_called()
                self.assertEqual(self.client.state, "connected")
                self.assertEqual(self.info(), [])
                self.assertFalse(any(kind.startswith("info") for kind in self.types()), self.types())
                self.assertEqual(manager.active, ())
                self.assertFalse(manager._timer.isActive())
                self.assertIsNone(manager._pool)  # not even a worker thread
                self.assertTrue(all(not collect.called for collect in collects))
                # The session itself is exactly what it was: these still go out.
                for expected in ("capabilities", "focus.changed", "timezone.changed", "catalogue.page",
                                 "session.lock"):
                    self.assertIn(expected, self.types())
                self.assertEqual(len([line for line in self.logs if line.startswith("Info feeds: off")]), 1)
                self.logs.clear()
                self.client._end_display_session()

    def test_an_info_request_from_such_a_display_takes_the_old_path(self) -> None:
        """With no info feed running the new branch is skipped, so the answer is the one from before."""
        self.authenticate(TODAYS_FIRMWARE)
        self.connection.texts.clear()
        with mock.patch.object(self.client.feeds, "handle_action", side_effect=AssertionError("not routed")):
            self.act("info.weather.refresh", "r1")
        with_feeds = self.results()
        self.client.feeds.shutdown()
        self.client.feeds = None  # the companion as it was before this add-on
        self.connection.texts.clear()
        self.act("info.weather.refresh", "r1")
        self.assertEqual(with_feeds, self.results())
        self.assertEqual(with_feeds, ["not_allowed"])

    def test_a_malformed_features_field_is_like_none(self) -> None:
        fakes = self.three_fakes()
        for features in ("info:weather", ["INFO:WEATHER"], [["info:weather"]], [f"info:kind{n}" for n in range(17)],
                         None, 5, {"info:weather": True}):
            self.authenticate({**STOCK_FIRMWARE, "features": features})
            self.tick(1000)
            self.assertEqual(self.client.feeds.active, ())
        self.assertEqual(self.info(), [])
        self.assertEqual([fake.calls for fake in fakes], [0, 0, 0])

    # -- a display that asks ------------------------------------------------------------

    def test_a_display_gets_exactly_the_kinds_it_asked_for(self) -> None:
        weather, perf, display = self.three_fakes()
        self.authenticate({**TODAYS_FIRMWARE, "features": ["now_playing_popup", "info:weather", "info:display",
                                                           "info:calendar"]})
        self.assertEqual(self.client.feeds.active, ("weather", "display"))
        self.tick()
        sent = self.info()
        self.assertEqual([message["type"] for message in sent], ["info.weather", "info.display"])
        self.assertEqual(sent[0], {"protocol": 4, "type": "info.weather", "generation": 1, **example("info weather")})
        for message in sent:  # they went through the client's real contract check and frame limit
            self.assertTrue(self.client.protocol.validate(message, "mac_to_panel", "connected"))
            self.assertLess(len(json.dumps(message, separators=(",", ":")).encode("utf-8")), 16384)
        self.assertEqual((weather.calls, perf.calls, display.calls), (1, 0, 1))
        self.assertTrue(any(line == "Info feeds: on (weather, display)" for line in self.logs), self.logs)
        # The Spotify pop-up was switched on by the same message, as before.
        self.assertTrue(self.client.now_playing.enabled)

    def test_all_three_kinds_and_the_perf_stream(self) -> None:
        weather, perf, display = self.three_fakes()
        perf.interval = 2.0
        self.authenticate({**STOCK_FIRMWARE, "features": ["info:weather", "info:perf", "info:display"]})
        self.assertEqual(self.client.feeds._entries["perf"].schedule.interval, 2.0)
        self.tick()  # the first collection of each kind (the manager's own timer may have run it already)
        before = [message["type"] for message in self.info()]
        self.assertEqual(sorted(before), ["info.display", "info.perf", "info.weather"])
        for _ in range(5):
            self.tick(2)
        kinds = [message["type"] for message in self.info()]
        self.assertEqual(kinds.count("info.perf"), 6)  # every sample: one more per two seconds
        self.assertEqual(kinds.count("info.weather"), 1)  # only when it changes
        self.assertEqual(kinds.count("info.display"), 1)
        self.assertEqual([message["generation"] for message in self.info() if message["type"] == "info.perf"],
                         [1, 2, 3, 4, 5, 6])
        self.assertEqual(perf.calls, 6)
        self.assertIn("system_metrics", self.types())  # the stat cards keep their own message
        self.assertFalse(self.client.now_playing.enabled)

    def test_nothing_is_sent_once_the_display_is_gone(self) -> None:
        weather, perf, display = self.three_fakes()
        self.authenticate({**STOCK_FIRMWARE, "features": ["info:weather", "info:perf"]})
        self.tick()
        self.assertEqual(len(self.info()), 2)
        self.client.config.pairing = object()  # only "is not None" is read on close
        with mock.patch.object(self.client, "_schedule_reconnect"):
            self.client._intentional = False
            self.client._on_close()
        self.assertEqual(self.client.feeds.active, ())
        self.assertEqual((weather.deactivations, perf.deactivations, display.deactivations), (1, 1, 0))
        self.tick(1000)
        self.assertEqual(len(self.info()), 2)
        self.assertFalse(self.client._send_info_message("info.weather", example("info weather")))

    def test_a_reconnecting_display_gets_what_is_known_at_once(self) -> None:
        weather, _perf, _display = self.three_fakes()
        accepted = {**STOCK_FIRMWARE, "features": ["info:weather"]}
        self.authenticate(accepted)
        self.tick()
        self.client._end_display_session()
        self.connection.texts.clear()
        self.clock.advance(30)
        self.authenticate(accepted)
        self.assertEqual([(message["type"], message["generation"]) for message in self.info()],
                         [("info.weather", 2)])
        self.assertEqual(weather.calls, 1)  # from memory, no new collection

    def test_a_state_refused_by_the_contract_never_reaches_the_display(self) -> None:
        bad = dict(example("info weather"), temp="warm")
        self.install(FakeFeed("weather", [bad]))
        self.authenticate({**STOCK_FIRMWARE, "features": ["info:weather"]})
        self.tick()
        self.assertEqual(self.info(), [])
        self.assertEqual(len([line for line in self.logs if "does not fit the contract" in line]), 1)

    def test_the_sender_refuses_other_states_and_kinds(self) -> None:
        self.three_fakes()
        self.authenticate({**STOCK_FIRMWARE, "features": ["info:weather"]})
        self.connection.texts.clear()
        fields = {"generation": 9, **example("info weather")}
        self.assertTrue(self.client._send_info_message("info.weather", fields))
        self.assertFalse(self.client._send_info_message("info.perf", {"generation": 1}))  # not asked for
        self.assertFalse(self.client._send_info_message("now_playing", {}))  # not an info message
        self.client.state = "reconnecting"
        self.assertFalse(self.client._send_info_message("info.weather", fields))
        self.client.state = "connected"
        self.client.connection = None
        self.assertFalse(self.client._send_info_message("info.weather", fields))
        self.assertEqual(len(self.connection.texts), 1)

    # -- requests from the display --------------------------------------------------------

    def test_info_requests_are_answered_also_while_the_pc_is_locked(self) -> None:
        weather, _perf, _display = self.three_fakes()
        self.authenticate({**STOCK_FIRMWARE, "features": ["info:weather"]})
        self.tick()
        self.connection.texts.clear()
        self.client.locked = True
        self.client.lock_known = True
        self.act("info.weather.refresh", "in-1")
        self.act("info.weather.pick.2", "in-2")
        self.act("info.weather.nope", "in-3")
        self.act("info.perf.refresh", "in-4")  # a kind this display did not ask for
        self.act("info.calendar.month.202701", "in-5")  # no feed for it yet
        self.act("info.weather.explode", "in-6")
        self.act("shortcut.control+t", "in-7")  # everything else stays blocked while locked
        self.assertEqual(self.results(), ["performed", "performed", "not_found", "not_allowed", "not_allowed",
                                          "failed", "not_allowed"])
        self.assertEqual([message["requestId"] for message in self.messages()],
                         [f"in-{n}" for n in range(1, 8)])
        self.assertEqual(weather.actions, [("pick", ("2",), True), ("nope", (), True), ("explode", (), True)])
        self.tick()  # the accepted feed request collects at once
        self.assertEqual(weather.calls, 2)

    # -- the feed layer can never take the session down -------------------------------------

    def test_a_feed_manager_that_raises_everywhere_changes_nothing_else(self) -> None:
        self.three_fakes()
        manager = self.client.feeds
        self.authenticate({**STOCK_FIRMWARE, "features": ["info:weather"]})
        boom = RuntimeError("feed layer broke")
        with mock.patch.object(manager, "start_session", side_effect=boom), \
                mock.patch.object(manager, "end_session", side_effect=boom), \
                mock.patch.object(manager, "handle_action", side_effect=boom), \
                mock.patch.object(manager, "sends", side_effect=boom), \
                mock.patch.object(manager, "start", side_effect=boom), \
                mock.patch.object(manager, "shutdown", side_effect=boom):
            self.connection.texts.clear()
            self.authenticate({**STOCK_FIRMWARE, "features": ["info:weather"]})
            self.assertEqual(self.client.state, "connected")
            self.assertIn("catalogue.page", self.types())
            self.act("info.weather.refresh")
            self.assertEqual(self.results(), ["failed"])
            self.assertFalse(self.client._send_info_message("info.weather", {"generation": 1}))
            self.client._end_display_session()
            self.client.start_feeds()
            with mock.patch.object(self.client, "_stop"):
                self.client.shutdown()
        for text in ("could not start", "could not end the session", "info.weather.refresh failed",
                     "could not send", "could not stop"):
            self.assertTrue(any(text in line for line in self.logs), text)

    def test_without_the_feeds_package_the_companion_is_what_it_was(self) -> None:
        from espdesktop_companion.config import Config
        with mock.patch.object(self.client_module, "info_feeds", None), \
                mock.patch.object(self.client_module, "_FEEDS_ERROR", ImportError("broken feeds package")):
            client = self.client_module.CompanionClient(Config(path=self.folder / "other" / "config.json"))
            self.addCleanup(client.shutdown)
            self.assertIsNone(client.feeds)
            client.capability_version = 24
            client.connection = self.connection
            self.connection.texts.clear()
            real, self.client = self.client, client
            try:
                self.authenticate({**TODAYS_FIRMWARE, "features": ["now_playing_popup", "info:weather"]})
                self.assertEqual(client.state, "connected")
                self.assertEqual(self.info(), [])
                self.act("info.weather.refresh")
                self.assertEqual(self.results(), ["not_allowed"])
                self.assertFalse(client._send_info_message("info.weather", {"generation": 1}))
                client.start_feeds()
                client._end_display_session()
                client.shutdown()
            finally:
                self.client = real
        self.assertFalse((self.folder / "other" / "feeds.json").exists())
        self.assertTrue(any("Info feeds: unavailable" in line for line in self.logs))

    def test_a_feed_class_that_cannot_load_leaves_the_others(self) -> None:
        broken = (("weather", "WeatherFeed"), ("no_such_module", "Nope"), ("perf", "MissingClass"),
                  ("display", "DisplayFeed"))
        logs: list[str] = []
        with mock.patch.object(feeds, "FEED_CLASSES", broken):
            made = feeds.default_feeds(logger=logs.append)
        self.assertEqual([feed.kind for feed in made], ["weather", "display"])
        self.assertEqual(len([line for line in logs if "is unavailable" in line]), 2)

    def test_shutdown_stops_the_feeds_and_is_safe_twice(self) -> None:
        weather, perf, display = self.three_fakes()
        self.authenticate({**STOCK_FIRMWARE, "features": ["info:weather"]})
        self.client.shutdown()
        self.client.shutdown()
        self.assertEqual((weather.closed, perf.closed, display.closed), (1, 1, 1))
        self.assertEqual(self.client.feeds.active, ())


class RealFeedsThroughTheClientTests(unittest.TestCase):
    """The real weather, perf and display feeds behind the client, with their sources faked."""

    @classmethod
    def setUpClass(cls) -> None:
        application()

    def test_real_feed_objects_send_valid_messages_off_the_qt_thread(self) -> None:
        import threading
        from espdesktop_companion import client as client_module
        from espdesktop_companion.config import Config
        from espdesktop_companion.feeds.display import DisplayFeed
        from espdesktop_companion.feeds.perf import PerfFeed
        from espdesktop_companion.feeds.weather import WeatherFeed

        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        client = client_module.CompanionClient(Config(path=Path(folder.name) / "config.json"))
        self.addCleanup(client.shutdown)
        threads: list[str] = []

        def recorded_forecast(url: str) -> object:
            threads.append(threading.current_thread().name)
            self.assertTrue(url.startswith("https://api.open-meteo.com/v1/forecast?"))
            return fixture("open_meteo_forecast.json")

        class Probe:
            def __init__(self, name, value):
                self.name, self.value = name, value

            def available(self) -> bool:
                return True

            def want(self, wanted: bool) -> None:
                pass

            def read(self):
                threads.append(threading.current_thread().name)
                return self.value

        quiet = lambda message: None  # noqa: E731
        real = [
            WeatherFeed(logger=quiet, fetch=recorded_forecast),
            PerfFeed(logger=quiet, hwmon=Path(folder.name) / "no-hwmon", cpuinfo=Path(folder.name) / "no-cpuinfo",
                     gpu_probes=lambda feed: [Probe("gpu", {"name": "NVIDIA GeForce RTX 3060", "percent": 86.0,
                                                            "temp": 79.38, "mem_used": 3050.0, "mem_total": 12288.0})]),
            DisplayFeed(logger=quiet, brightness_probes=lambda feed: [Probe("ddcutil", 100)],
                        night_light_probes=lambda feed: [Probe("hyprsunset", {"active": True, "kelvin": 5000,
                                                                              "warmth": 38})]),
        ]
        client.feeds.shutdown()
        client.feeds = feeds.FeedManager(
            real,
            feeds.FeedsConfig(Path(folder.name) / "feeds.json", logger=quiet),
            send=client._send_info_message,
            validate=lambda message_type, fields: feeds.contract_accepts(client.protocol, message_type, fields),
            logger=quiet,
            parent=client,
        )
        connection = FakeConnection()
        client.connection = connection
        client.capability_version = 24
        with mock.patch.object(client_module, "lock_state", return_value=False), \
                mock.patch.object(client_module, "timezone_identifier", return_value="Europe/London"), \
                mock.patch.object(hyprland, "running", return_value=False), \
                mock.patch.object(shortcuts, "available", return_value=False), \
                mock.patch.object(audio, "available", return_value=False):
            client.state = "authenticating"
            client._authenticated({"type": "auth.accepted", "capabilityVersion": 24,
                                   "features": ["info:weather", "info:perf", "info:display"]})

            def info() -> dict[str, dict]:
                found: dict[str, dict] = {}
                for text in connection.texts:
                    message = json.loads(text)
                    if message["type"].startswith("info."):
                        found.setdefault(message["type"], message)
                return found

            deadline = time.monotonic() + 5.0
            while len(info()) < 3 and time.monotonic() < deadline:
                pump(0.02)
        got = info()
        self.assertEqual(sorted(got), ["info.display", "info.perf", "info.weather"])
        for message in got.values():
            self.assertTrue(client.protocol.validate(message, "mac_to_panel", "connected"), message)
        self.assertEqual(got["info.weather"]["location"], "London")
        self.assertEqual(len(got["info.weather"]["days"]), 3)
        self.assertEqual(got["info.display"], {"protocol": 4, "type": "info.display", "generation": 1,
                                               "brightness": 100, "nightLightActive": True,
                                               "nightLightKelvin": 5000, "nightLightWarmth": 38})
        self.assertEqual(got["info.perf"]["gpuName"], "RTX 3060")
        self.assertTrue(threads)
        self.assertTrue(all(name.startswith("espdesktop-feed") for name in threads), threads)
        self.assertEqual(json.loads((Path(folder.name) / "feeds.json").read_text(encoding="utf-8"))["version"], 1)


if __name__ == "__main__":
    unittest.main()
