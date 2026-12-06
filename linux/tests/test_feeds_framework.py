"""The info feed framework: the schedule, feeds.json and the FeedManager.

Everything here uses fake feeds, a fake clock and collectors run inline, except
the last class, which runs real worker threads to show the Qt thread is never
blocked. No network and no real tools."""
from __future__ import annotations

import json
import os
import stat
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from espdesktop_companion.feeds import FeedError, FeedsConfig, Schedule  # noqa: E402
from espdesktop_companion.feeds.base import MAX_GENERATION  # noqa: E402

from feeds_support import FakeFeed, Harness, application, contract_validator, pump, wait_until  # noqa: E402


class ScheduleTests(unittest.TestCase):
    def schedule(self, rng=lambda: 0.5, **options) -> Schedule:
        defaults = {"jitter": 0.1, "retry_initial": 30.0, "retry_max": 1800.0, "refresh_gap": 10.0}
        defaults.update(options)
        return Schedule(900.0, rng=rng, **defaults)

    def test_nothing_is_due_until_asked(self) -> None:
        schedule = self.schedule()
        self.assertFalse(schedule.due(10_000.0))
        schedule.request(100.0)
        self.assertTrue(schedule.due(100.0))

    def test_interval_runs_from_the_start_of_the_last_collection(self) -> None:
        schedule = self.schedule()
        schedule.request(100.0)
        schedule.started(100.0)
        self.assertFalse(schedule.due(1_000_000.0))  # nothing planned while it runs
        self.assertAlmostEqual(schedule.succeeded(103.0), 897.0)
        self.assertEqual(schedule.next_due, 1000.0)
        self.assertFalse(schedule.due(999.9))
        self.assertTrue(schedule.due(1000.0))

    def test_a_collection_longer_than_the_interval_runs_again_at_once(self) -> None:
        schedule = Schedule(2.0, jitter=0.0)
        schedule.started(100.0)
        self.assertEqual(schedule.succeeded(105.0), 0.0)
        self.assertTrue(schedule.due(105.0))

    def test_jitter_stays_within_its_share(self) -> None:
        early = self.schedule(rng=lambda: 0.0)
        early.started(0.0)
        early.succeeded(0.0)
        self.assertAlmostEqual(early.next_due, 810.0)
        late = self.schedule(rng=lambda: 1.0)
        late.started(0.0)
        late.succeeded(0.0)
        self.assertAlmostEqual(late.next_due, 990.0)
        none = self.schedule(rng=lambda: 1.0, jitter=0.0)
        none.started(0.0)
        none.succeeded(0.0)
        self.assertEqual(none.next_due, 900.0)

    def test_failures_back_off_exponentially_up_to_the_cap_and_success_resets(self) -> None:
        schedule = self.schedule()
        waits = []
        now = 0.0
        for _ in range(9):
            schedule.started(now)
            waits.append(schedule.failed(now))
            now = schedule.next_due
        self.assertEqual(waits, [30.0, 60.0, 120.0, 240.0, 480.0, 960.0, 1800.0, 1800.0, 1800.0])
        self.assertEqual(schedule.failures, 9)
        schedule.started(now)
        schedule.succeeded(now)
        self.assertEqual(schedule.failures, 0)
        schedule.started(now + 900)
        self.assertEqual(schedule.failed(now + 900), 30.0)

    def test_many_failures_do_not_overflow(self) -> None:
        schedule = self.schedule()
        for _ in range(5000):
            schedule.started(0.0)
            wait = schedule.failed(0.0)
        self.assertEqual(wait, 1800.0)

    def test_a_requested_refresh_waits_out_the_gap_but_never_postpones(self) -> None:
        schedule = self.schedule()
        schedule.started(100.0)
        schedule.succeeded(101.0)  # next regular run at 1000
        schedule.request(103.0)
        self.assertEqual(schedule.next_due, 110.0)  # last start + gap
        schedule.request(104.0, urgent=True)
        self.assertEqual(schedule.next_due, 104.0)
        schedule.request(109.0)  # would be 110: later than what is planned
        self.assertEqual(schedule.next_due, 104.0)
        late = self.schedule()
        late.started(100.0)
        late.succeeded(101.0)
        late.request(500.0)  # the gap is long over
        self.assertEqual(late.next_due, 500.0)

    def test_a_refresh_during_backoff_is_allowed_after_the_gap(self) -> None:
        schedule = self.schedule()
        for _ in range(6):
            schedule.started(0.0)
            schedule.failed(0.0)
        self.assertEqual(schedule.next_due, 960.0)
        schedule.request(4.0)
        self.assertEqual(schedule.next_due, 10.0)

    def test_tune_and_cancel(self) -> None:
        schedule = self.schedule()
        schedule.request(5.0)
        schedule.tune(60.0, 0.0, 5.0, 100.0, 1.0)
        self.assertEqual(schedule.next_due, 5.0)
        schedule.started(5.0)
        schedule.succeeded(5.0)
        self.assertEqual(schedule.next_due, 65.0)
        schedule.cancel()
        self.assertFalse(schedule.due(1e9))


class FeedsConfigTests(unittest.TestCase):
    DEFAULTS = {
        "weather": {"enabled": True, "label": "London", "latitude": 51.5072, "unit": "C"},
        "perf": {"enabled": True, "interval_seconds": 2},
    }

    def setUp(self) -> None:
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name) / "companion" / "feeds.json"
        self.logs: list[str] = []

    def config(self, defaults: dict | None = None) -> FeedsConfig:
        config = FeedsConfig(self.path, logger=self.logs.append)
        for kind, values in (self.DEFAULTS if defaults is None else defaults).items():
            config.register(kind, values)
        return config

    def test_first_run_writes_the_defaults(self) -> None:
        config = self.config()
        self.assertFalse(config.loaded)
        config.load()
        self.assertTrue(config.loaded)
        data = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual(data, {"version": 1, **self.DEFAULTS})
        self.assertEqual(list(data), ["version", "weather", "perf"])
        self.assertEqual(stat.S_IMODE(self.path.stat().st_mode), 0o600)
        self.assertEqual(stat.S_IMODE(self.path.parent.stat().st_mode), 0o700)
        self.assertEqual(len([line for line in self.logs if "created" in line]), 1)
        self.assertEqual(config.section("weather"), self.DEFAULTS["weather"])
        self.assertEqual(os.listdir(self.path.parent), ["feeds.json"])  # no temporary file left

    def test_a_complete_file_is_never_rewritten(self) -> None:
        self.path.parent.mkdir(parents=True)
        text = '{"weather":{"label":"Home","latitude":1.5,   "my_note":"keep"},\n "perf": {}, "mine": [1,2]}'
        self.path.write_text(text, encoding="utf-8")
        before = self.path.stat().st_mtime_ns
        config = self.config()
        config.load()
        config.load()
        self.assertEqual(self.path.read_text(encoding="utf-8"), text)
        self.assertEqual(self.path.stat().st_mtime_ns, before)
        self.assertEqual(self.logs, [])
        section = config.section("weather")
        self.assertEqual(section["label"], "Home")  # the user's value
        self.assertEqual(section["latitude"], 1.5)
        self.assertEqual(section["unit"], "C")  # a key they left out: the default
        self.assertEqual(section["my_note"], "keep")
        self.assertIs(section["enabled"], True)
        self.assertEqual(config.section("perf"), self.DEFAULTS["perf"])

    def test_a_new_feed_gets_its_section_and_everything_else_is_kept(self) -> None:
        self.path.parent.mkdir(parents=True)
        self.path.write_text(json.dumps({
            "version": 1,
            "weather": {"enabled": False, "label": "Home", "future_option": {"a": [1, 2]}},
            "someone_elses_key": "untouched",
        }), encoding="utf-8")
        config = self.config()
        config.load()
        data = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual(data["weather"], {"enabled": False, "label": "Home", "future_option": {"a": [1, 2]}})
        self.assertEqual(data["someone_elses_key"], "untouched")
        self.assertEqual(data["perf"], self.DEFAULTS["perf"])  # the only thing added
        self.assertEqual(list(data), ["version", "weather", "someone_elses_key", "perf"])
        self.assertEqual(len([line for line in self.logs if "added perf" in line]), 1)
        self.assertIs(config.section("weather")["enabled"], False)

    def test_a_section_the_user_replaced_is_left_alone(self) -> None:
        self.path.parent.mkdir(parents=True)
        text = '{"weather": false, "perf": "later"}'
        self.path.write_text(text, encoding="utf-8")
        config = self.config()
        config.load()
        self.assertEqual(self.path.read_text(encoding="utf-8"), text)
        self.assertIs(config.section("weather")["enabled"], False)  # "weather": false switches it off
        self.assertEqual(config.section("weather")["label"], "London")
        self.assertEqual(config.section("perf"), self.DEFAULTS["perf"])  # not a section: defaults
        self.assertFalse(config.set("perf", "interval_seconds", 5))
        self.assertEqual(self.path.read_text(encoding="utf-8"), text)

    def test_nested_values_merge_and_do_not_leak_between_calls(self) -> None:
        self.path.parent.mkdir(parents=True)
        self.path.write_text('{"trading": {"source": {"key": "user"}}}', encoding="utf-8")
        config = self.config({"trading": {"enabled": True, "source": {"key": "", "host": "example"}, "symbols": ["A"]}})
        config.load()
        section = config.section("trading")
        self.assertEqual(section["source"], {"key": "user", "host": "example"})
        section["symbols"].append("B")
        section["source"]["key"] = "changed"
        self.assertEqual(config.section("trading")["symbols"], ["A"])
        self.assertEqual(config.section("trading")["source"]["key"], "user")
        self.assertEqual(config.section("unknown_kind"), {})

    def test_a_broken_file_is_never_overwritten(self) -> None:
        self.path.parent.mkdir(parents=True)
        for text in ('{"weather": {"label": "Home",}}', "[1, 2]", "", "\xff\xfe not json"):
            with self.subTest(text[:12]):
                self.logs.clear()
                self.path.write_text(text, encoding="utf-8", errors="surrogateescape")
                config = self.config()
                config.load()
                self.assertEqual(self.path.read_text(encoding="utf-8", errors="surrogateescape"), text)
                self.assertEqual(config.section("weather"), self.DEFAULTS["weather"])
                self.assertFalse(config.set("weather", "label", "X"))
                self.assertEqual(self.path.read_text(encoding="utf-8", errors="surrogateescape"), text)
                self.assertEqual(len([line for line in self.logs if "default settings" in line]), 1)

    def test_fixing_a_broken_file_is_noticed(self) -> None:
        self.path.parent.mkdir(parents=True)
        self.path.write_text("{oops", encoding="utf-8")
        config = self.config()
        config.load()
        self.assertFalse(config.reload_if_changed())
        self.path.write_text('{"weather": {"label": "Fixed"}, "perf": {}}', encoding="utf-8")
        self.assertTrue(config.reload_if_changed())
        self.assertEqual(config.section("weather")["label"], "Fixed")
        self.assertTrue(any("readable again" in line for line in self.logs))

    def test_edits_are_picked_up(self) -> None:
        config = self.config()
        config.load()
        self.assertFalse(config.reload_if_changed())
        data = json.loads(self.path.read_text(encoding="utf-8"))
        data["weather"]["label"] = "Abu Dhabi"
        self.path.write_text(json.dumps(data, indent=2), encoding="utf-8")
        self.assertTrue(config.reload_if_changed())
        self.assertFalse(config.reload_if_changed())
        self.assertEqual(config.section("weather")["label"], "Abu Dhabi")
        self.path.unlink()
        self.assertTrue(config.reload_if_changed())  # deleted: back to defaults, and not written again
        self.assertEqual(config.section("weather")["label"], "London")
        self.assertFalse(self.path.exists())

    def test_set_keeps_everything_else(self) -> None:
        self.path.parent.mkdir(parents=True)
        self.path.write_text(json.dumps({
            "weather": {"label": "Home", "note": "mine"}, "perf": {}, "extra": {"deep": [1, {"x": 2}]},
        }), encoding="utf-8")
        config = self.config()
        config.load()
        self.assertTrue(config.set("weather", "unit", "F"))
        self.assertTrue(config.set("weather", "unit", "F"))  # no change: fine
        self.assertTrue(config.set("trading", "selected", 3))  # a kind without a section yet
        data = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual(data["weather"], {"label": "Home", "note": "mine", "unit": "F"})
        self.assertEqual(data["extra"], {"deep": [1, {"x": 2}]})
        self.assertEqual(data["trading"], {"selected": 3})
        self.assertEqual(config.section("weather")["unit"], "F")
        self.assertFalse(config.reload_if_changed())  # its own write is not an edit

    def test_set_does_not_lose_an_edit_made_meanwhile(self) -> None:
        config = self.config()
        config.load()
        data = json.loads(self.path.read_text(encoding="utf-8"))
        data["weather"]["label"] = "Edited by hand"
        self.path.write_text(json.dumps(data), encoding="utf-8")
        self.assertTrue(config.set("perf", "interval_seconds", 4))
        saved = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual(saved["weather"]["label"], "Edited by hand")
        self.assertEqual(saved["perf"]["interval_seconds"], 4)

    def test_reading_without_creating(self) -> None:
        config = self.config()
        config.load(create=False)
        self.assertFalse(self.path.exists())
        self.assertFalse(self.path.parent.exists())
        self.assertEqual(config.section("weather"), self.DEFAULTS["weather"])

    def test_an_unwritable_place_falls_back_to_defaults(self) -> None:
        blocker = self.path.parent
        blocker.parent.mkdir(parents=True, exist_ok=True)
        blocker.write_text("a file where the folder should be", encoding="utf-8")
        config = self.config()
        config.load()  # must not raise
        self.assertEqual(config.section("weather"), self.DEFAULTS["weather"])
        self.assertTrue(any("could not write" in line for line in self.logs))


class ManagerTests(unittest.TestCase):
    def setUp(self) -> None:
        application()
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)

    def harness(self, feeds, **options) -> Harness:
        harness = Harness(feeds, self.folder, **options)
        self.addCleanup(harness.manager.shutdown)
        return harness

    # -- gating ------------------------------------------------------------------

    def test_nothing_runs_until_a_display_asks(self) -> None:
        feed = FakeFeed("weather", [{"temp": 1}])
        h = self.harness([feed])
        h.manager.start()
        self.assertTrue(h.path.is_file())  # the settings file exists from the first start
        self.assertEqual(h.manager.kinds, ("weather",))
        self.assertEqual(h.manager.start_session([]), ())
        self.assertEqual(h.manager.start_session(["calendar", "nope"]), ())  # kinds without a feed
        h.tick(10_000)
        self.assertEqual((feed.calls, feed.activations, h.sent), (0, 0, []))
        self.assertFalse(h.manager._timer.isActive())
        self.assertIsNone(h.manager._pool)
        self.assertFalse(h.manager.sends("info.weather"))

    def test_only_the_kinds_asked_for_collect_and_send(self) -> None:
        weather = FakeFeed("weather", [{"temp": 21}])
        perf = FakeFeed("perf", [{"cpuPercent": 5}], live=True)
        display = FakeFeed("display", [{"brightness": 50}])
        h = self.harness([weather, perf, display])
        self.assertEqual(h.manager.start_session({"weather", "display", "trading"}), ("weather", "display"))
        self.assertTrue(h.manager._timer.isActive())
        h.tick()
        self.assertEqual(h.sent, [("info.weather", {"generation": 1, "temp": 21}),
                                  ("info.display", {"generation": 1, "brightness": 50})])
        self.assertEqual((weather.calls, perf.calls, display.calls), (1, 0, 1))
        self.assertEqual((weather.activations, perf.activations), (1, 0))
        self.assertTrue(h.manager.sends("info.weather"))
        self.assertFalse(h.manager.sends("info.perf"))
        self.assertEqual(h.manager.state("weather"), {"temp": 21})
        self.assertIsNone(h.manager.state("perf"))

    def test_a_kind_switched_off_in_the_settings_stays_off(self) -> None:
        h = self.harness([FakeFeed("weather", [{"temp": 1}]), FakeFeed("perf", [{"cpuPercent": 1}])])
        h.path.write_text('{"weather": {"enabled": false}, "perf": {}}', encoding="utf-8")
        self.assertEqual(h.manager.start_session({"weather", "perf"}), ("perf",))
        h.tick()
        self.assertEqual([kind for kind, _ in h.sent], ["info.perf"])
        self.assertEqual(h.manager.handle_action("info.weather.refresh"), ("not_allowed", ""))

    # -- sending -----------------------------------------------------------------

    def test_a_state_is_sent_only_when_it_changed(self) -> None:
        feed = FakeFeed("display", [{"brightness": 50}, {"brightness": 50}, {"brightness": 60}, {"brightness": 60}])
        h = self.harness([feed])
        h.manager.start_session({"display"})
        for _ in range(4):
            h.tick(100)
        self.assertEqual(feed.calls, 4)
        self.assertEqual(h.of_type("info.display"), [{"generation": 1, "brightness": 50},
                                                    {"generation": 2, "brightness": 60}])
        self.assertEqual(h.manager.generation("display"), 2)

    def test_a_live_feed_sends_every_sample(self) -> None:
        feed = FakeFeed("perf", [{"cpuPercent": 7}], live=True)
        feed.interval = 2.0
        h = self.harness([feed])
        h.manager.start_session({"perf"})
        for _ in range(4):
            h.tick(2)
        self.assertEqual([fields["generation"] for fields in h.of_type("info.perf")], [1, 2, 3, 4])
        self.assertEqual(len(h.log_lines("Info feed perf: sending every 2 s")), 1)

    def test_collections_follow_the_interval(self) -> None:
        feed = FakeFeed("weather", [{"temp": 1}])
        h = self.harness([feed])
        h.manager.start_session({"weather"})
        h.tick()
        h.tick(99)
        self.assertEqual(feed.calls, 1)
        h.tick(1)
        self.assertEqual(feed.calls, 2)
        self.assertEqual(h.entry("weather").schedule.next_due, h.clock.now + 100)

    def test_what_is_known_is_sent_at_once_when_a_display_reconnects(self) -> None:
        feed = FakeFeed("weather", [{"temp": 21}])
        h = self.harness([feed])
        h.manager.start_session({"weather"})
        h.tick()
        h.manager.end_session()
        self.assertEqual(feed.deactivations, 1)
        h.clock.advance(40)
        h.manager.start_session({"weather"})
        # Sent straight away from memory, with the next generation, without collecting.
        self.assertEqual(h.of_type("info.weather"), [{"generation": 1, "temp": 21}, {"generation": 2, "temp": 21}])
        self.assertEqual(feed.calls, 1)
        # The next collection is due when the data is one interval old, not earlier.
        self.assertEqual(h.entry("weather").schedule.next_due, h.clock.now + 60)
        h.tick(59)
        self.assertEqual(feed.calls, 1)
        h.tick(1)
        self.assertEqual(feed.calls, 2)

    def test_old_data_is_sent_and_refreshed_on_reconnect(self) -> None:
        feed = FakeFeed("weather", [{"temp": 21}, {"temp": 25}])
        h = self.harness([feed])
        h.manager.start_session({"weather"})
        h.tick()
        h.manager.end_session()
        h.clock.advance(5000)  # much older than the interval
        h.manager.start_session({"weather"})
        self.assertEqual(len(h.sent), 2)
        h.tick()
        self.assertEqual(feed.calls, 2)
        self.assertEqual(h.of_type("info.weather")[-1], {"generation": 3, "temp": 25})

    def test_a_live_feed_does_not_replay_an_old_sample(self) -> None:
        feed = FakeFeed("perf", [{"cpuPercent": 7}, {"cpuPercent": 9}], live=True)
        h = self.harness([feed])
        h.manager.start_session({"perf"})
        h.tick()
        h.manager.end_session()
        h.clock.advance(500)
        h.manager.start_session({"perf"})
        self.assertEqual(len(h.sent), 1)  # nothing from memory
        h.tick()
        self.assertEqual(h.of_type("info.perf")[-1], {"generation": 2, "cpuPercent": 9})

    def test_reconnecting_quickly_does_not_cause_a_burst_of_collections(self) -> None:
        feed = FakeFeed("perf", [{"cpuPercent": 7}], live=True)
        h = self.harness([feed])
        for _ in range(5):
            h.manager.start_session({"perf"})
            h.tick()
            h.manager.end_session()
            h.clock.advance(1)
        self.assertEqual(feed.calls, 1)  # refresh_gap (10 s) since the last start
        h.manager.start_session({"perf"})
        h.tick(10)
        self.assertEqual(feed.calls, 2)

    def test_a_message_that_could_not_be_sent_is_tried_again(self) -> None:
        feed = FakeFeed("display", [{"brightness": 50}])
        h = self.harness([feed], accept=False)
        h.manager.start_session({"display"})
        h.tick()
        self.assertEqual(h.manager.generation("display"), 0)
        h.accept = True
        h.tick(100)
        self.assertEqual(h.of_type("info.display"), [{"generation": 1, "brightness": 50}])

    def test_a_raising_sender_never_breaks_the_feed(self) -> None:
        feed = FakeFeed("display", [{"brightness": 50}])
        h = self.harness([feed])
        h.manager._send = lambda message_type, fields: (_ for _ in ()).throw(RuntimeError("socket gone"))
        h.manager.start_session({"display"})
        h.tick()
        h.tick(100)
        h.tick(100)
        self.assertEqual(feed.calls, 3)
        self.assertEqual(len(h.log_lines("could not send")), 1)  # once per display session, not per sample

    def test_generation_wraps_to_one(self) -> None:
        feed = FakeFeed("perf", [{"cpuPercent": 7}], live=True)
        h = self.harness([feed])
        h.entry("perf").generation = MAX_GENERATION - 1
        h.manager.start_session({"perf"})
        h.tick()
        h.tick(100)
        h.tick(100)
        self.assertEqual([fields["generation"] for fields in h.of_type("info.perf")],
                         [MAX_GENERATION, 1, 2])

    def test_the_manager_keeps_its_own_copy_of_a_state(self) -> None:
        shared = {"brightness": 50, "list": [1]}
        feed = FakeFeed("display")
        feed.collect = lambda: shared  # the same object every time, changed in place
        h = self.harness([feed])
        h.manager.start_session({"display"})
        h.tick()
        shared["brightness"] = 60
        shared["list"].append(2)
        h.tick(100)
        self.assertEqual(h.of_type("info.display"), [{"generation": 1, "brightness": 50, "list": [1]},
                                                    {"generation": 2, "brightness": 60, "list": [1, 2]}])

    # -- failures ----------------------------------------------------------------

    def test_a_failure_is_logged_once_and_retried_with_backoff(self) -> None:
        feed = FakeFeed("weather", [FeedError("the weather service is unreachable"), RuntimeError("again"),
                                    OSError("and again"), {"temp": 3}, {"temp": 3}])
        h = self.harness([feed])
        h.manager.start_session({"weather"})
        schedule = h.entry("weather").schedule
        h.tick()
        self.assertEqual(schedule.next_due, h.clock.now + 30)
        h.tick(29)
        self.assertEqual(feed.calls, 1)
        h.tick(1)
        self.assertEqual(schedule.next_due, h.clock.now + 60)
        h.tick(60)
        self.assertEqual(schedule.next_due, h.clock.now + 120)
        self.assertEqual(h.sent, [])
        failures = h.log_lines("Info feed weather:")
        self.assertEqual(len(failures), 1, failures)  # one line for the whole streak
        self.assertIn("the weather service is unreachable; trying again in 30 s", failures[0])
        h.tick(120)
        self.assertEqual(h.of_type("info.weather"), [{"generation": 1, "temp": 3}])
        self.assertEqual(len(h.log_lines("Info feed weather: working again")), 1)
        self.assertEqual(schedule.next_due, h.clock.now + 100)  # back to the interval
        self.assertEqual(schedule.failures, 0)

    def test_a_later_streak_is_logged_again(self) -> None:
        feed = FakeFeed("weather", [RuntimeError("one"), {"temp": 3}, RuntimeError("two"), {"temp": 3}])
        h = self.harness([feed])
        h.manager.start_session({"weather"})
        h.tick()
        h.tick(30)
        h.tick(100)
        h.tick(30)
        self.assertEqual(len(h.log_lines("trying again")), 2)
        self.assertEqual(len(h.log_lines("working again")), 2)

    def test_a_collector_that_returns_nothing_counts_as_a_failure(self) -> None:
        feed = FakeFeed("weather", [None, "text", ["list"]])
        h = self.harness([feed])
        h.manager.start_session({"weather"})
        h.tick()
        h.tick(30)
        h.tick(60)
        self.assertEqual(h.sent, [])
        self.assertEqual(len(h.log_lines("returned no data")), 1)

    def test_one_failing_feed_does_not_touch_the_others(self) -> None:
        broken = FakeFeed("weather", [RuntimeError("down")])
        fine = FakeFeed("perf", [{"cpuPercent": 7}], live=True)
        fine.interval = 2.0
        h = self.harness([broken, fine])
        h.manager.start_session({"weather", "perf"})
        for _ in range(10):
            h.tick(2)
        self.assertEqual(len(h.of_type("info.perf")), 10)
        self.assertEqual(h.of_type("info.weather"), [])
        self.assertEqual(broken.calls, 1)  # waiting out its backoff

    def test_data_the_contract_refuses_is_never_sent(self) -> None:
        feed = FakeFeed("weather", [{"temp": "warm"}, {"temp": "warm"}])
        h = self.harness([feed], validate=contract_validator())
        h.manager.start_session({"weather"})
        h.tick()
        h.tick(30)
        self.assertEqual(h.sent, [])
        self.assertIsNone(h.manager.state("weather"))
        self.assertEqual(len(h.log_lines("does not fit the contract")), 1)
        self.assertEqual(h.entry("weather").schedule.failures, 2)

    def test_a_valid_state_passes_the_contract_check(self) -> None:
        feed = FakeFeed("display", [{"brightness": 72, "nightLightActive": True, "nightLightWarmth": 40}])
        h = self.harness([feed], validate=contract_validator())
        h.manager.start_session({"display"})
        h.tick()
        self.assertEqual(len(h.sent), 1)

    def test_a_failing_contract_check_is_a_failure_not_a_crash(self) -> None:
        def explode(message_type, fields):
            raise RuntimeError("validator broke")

        feed = FakeFeed("weather", [{"temp": 1}])
        h = self.harness([feed], validate=explode)
        h.manager.start_session({"weather"})
        h.tick()
        self.assertEqual(h.sent, [])
        self.assertEqual(len(h.log_lines("validator broke")), 1)

    def test_feed_hooks_that_raise_are_contained(self) -> None:
        feed = FakeFeed("weather", [{"temp": 1}])
        feed.activate = lambda: (_ for _ in ()).throw(RuntimeError("activate"))
        feed.deactivate = lambda: (_ for _ in ()).throw(RuntimeError("deactivate"))
        feed.close = lambda: (_ for _ in ()).throw(RuntimeError("close"))
        feed.configure = lambda settings: (_ for _ in ()).throw(RuntimeError("configure"))
        h = self.harness([feed])
        h.manager.start()
        self.assertEqual(h.manager.start_session({"weather"}), ("weather",))
        h.tick()
        self.assertEqual(len(h.sent), 1)
        h.manager.end_session()
        h.manager.shutdown()
        for word in ("could not apply its settings", "could not start", "could not stop", "could not close"):
            self.assertTrue(h.log_lines(word), word)

    # -- requests from the display -------------------------------------------------

    def test_refresh_requests(self) -> None:
        feed = FakeFeed("weather", [{"temp": 1}, {"temp": 2}, {"temp": 3}])
        h = self.harness([feed])
        h.manager.start_session({"weather"})
        h.tick()
        self.assertEqual(h.manager.handle_action("info.weather.refresh"), ("performed", ""))
        h.tick(5)  # still inside refresh_gap (10 s)
        self.assertEqual(feed.calls, 1)
        h.tick(5)
        self.assertEqual(feed.calls, 2)
        self.assertEqual(h.of_type("info.weather")[-1], {"generation": 2, "temp": 2})
        # Pressing refresh many times is still one collection.
        for _ in range(20):
            self.assertEqual(h.manager.handle_action("info.weather.refresh"), ("performed", ""))
        h.tick(10)
        h.tick(1)
        h.tick(1)
        self.assertEqual(feed.calls, 3)

    def test_requests_for_other_kinds_and_bad_requests(self) -> None:
        feed = FakeFeed("weather", [{"temp": 1}])
        other = FakeFeed("perf", [{"cpuPercent": 1}])
        h = self.harness([feed, other])
        h.manager.start_session({"weather"})
        cases = {
            "info.perf.refresh": "not_allowed",  # the display did not ask for perf
            "info.calendar.month.202701": "not_allowed",  # no such feed here
            "info.weather.nope": "not_found",
            "info.weather.refresh.now": "not_found",  # refresh takes no argument
            "info.weather": "not_found",
            "info..refresh": "not_found",
            "weather.refresh": "not_found",
            "info.weather.explode": "failed",
        }
        for action_id, status in cases.items():
            with self.subTest(action_id):
                self.assertEqual(h.manager.handle_action(action_id), (status, ""))
        self.assertEqual(other.calls, 0)
        h.manager.end_session()
        self.assertEqual(h.manager.handle_action("info.weather.refresh"), ("not_allowed", ""))

    def test_a_feed_request_collects_again_at_once(self) -> None:
        feed = FakeFeed("trading", [{"selected": 0}, {"selected": 2}])
        h = self.harness([feed])
        h.manager.start_session({"trading"})
        h.tick()
        self.assertEqual(h.manager.handle_action("info.trading.pick.2", locked=True), ("performed", ""))
        self.assertEqual(feed.actions, [("pick", ("2",), True)])
        h.tick()  # no waiting for refresh_gap
        self.assertEqual(h.of_type("info.trading")[-1], {"generation": 2, "selected": 2})
        feed.action_status = "not_found"
        self.assertEqual(h.manager.handle_action("info.trading.pick.99"), ("not_found", ""))
        h.tick()
        self.assertEqual(feed.calls, 2)
        feed.action_status = "something odd"
        self.assertEqual(h.manager.handle_action("info.trading.pick.1"), ("failed", ""))

    # -- settings ----------------------------------------------------------------

    def test_feeds_get_their_settings_at_start(self) -> None:
        feed = FakeFeed("weather", [{"temp": 1}], defaults={"label": "London", "interval_seconds": 100})
        h = self.harness([feed])
        h.path.write_text('{"weather": {"label": "Home", "interval_seconds": 300}}', encoding="utf-8")
        h.manager.start()
        h.manager.start()
        self.assertEqual(feed.configured, [{"enabled": True, "label": "Home", "interval_seconds": 300}])
        self.assertEqual(h.entry("weather").schedule.interval, 300.0)

    def test_an_edit_of_the_settings_file_is_applied_while_running(self) -> None:
        weather = FakeFeed("weather", [{"temp": 1}, {"temp": 2}], defaults={"label": "London"})
        perf = FakeFeed("perf", [{"cpuPercent": 1}], live=True)
        h = self.harness([weather, perf])
        h.manager.start_session({"weather", "perf"})
        h.tick()
        data = json.loads(h.path.read_text(encoding="utf-8"))
        data["weather"]["label"] = "Abu Dhabi"
        h.path.write_text(json.dumps(data), encoding="utf-8")
        h.tick(1)  # checked at most every 5 s
        self.assertEqual(len(weather.configured), 1)
        h.tick(5)
        self.assertEqual(weather.configured[-1]["label"], "Abu Dhabi")
        self.assertEqual(weather.calls, 2)  # collected again at once with the new settings
        self.assertEqual(len(perf.configured), 1)  # its section did not change
        self.assertEqual(perf.calls, 1)
        self.assertEqual(len(h.log_lines("settings file changed")), 1)

    def test_switching_a_feed_off_and_on_in_the_file(self) -> None:
        feed = FakeFeed("weather", [{"temp": 1}])
        h = self.harness([feed])
        h.manager.start_session({"weather"})
        h.tick()
        h.path.write_text('{"weather": {"enabled": false}}', encoding="utf-8")
        h.tick(6)
        self.assertEqual(h.manager.active, ())
        self.assertEqual(feed.deactivations, 1)
        self.assertFalse(h.manager._timer.isActive())
        # Nothing wakes the manager now; the next display session reads the file again.
        h.path.write_text('{"weather": {"enabled": true}}', encoding="utf-8")
        self.assertEqual(h.manager.start_session({"weather"}), ("weather",))

    # -- stopping ----------------------------------------------------------------

    def test_end_of_session_stops_everything(self) -> None:
        feed = FakeFeed("perf", [{"cpuPercent": 7}], live=True)
        h = self.harness([feed])
        h.manager.start_session({"perf"})
        h.tick()
        h.manager.end_session()
        h.manager.end_session()
        self.assertEqual((h.manager.active, feed.deactivations), ((), 1))
        self.assertFalse(h.manager._timer.isActive())
        h.tick(1000)
        self.assertEqual((feed.calls, len(h.sent)), (1, 1))
        self.assertFalse(h.manager.refresh("perf"))

    def test_shutdown_closes_the_feeds_once(self) -> None:
        feed = FakeFeed("weather", [{"temp": 1}])
        h = self.harness([feed])
        h.manager.start_session({"weather"})
        h.tick()
        h.manager.shutdown()
        h.manager.shutdown()
        self.assertEqual(feed.closed, 1)
        self.assertEqual(h.manager.start_session({"weather"}), ())
        h.tick(1000)
        self.assertEqual(feed.calls, 1)
        h.manager.start()  # harmless after shutdown

    def test_two_feeds_of_one_kind_or_without_a_kind_are_refused(self) -> None:
        h = self.harness([FakeFeed("weather"), FakeFeed("weather"), FakeFeed("")])
        self.assertEqual(h.manager.kinds, ("weather",))
        self.assertEqual(len(h.log_lines("ignoring a feed")), 2)


class ThreadedManagerTests(unittest.TestCase):
    """Real worker threads and the real clock: collectors never run on, or block, the Qt thread."""

    def setUp(self) -> None:
        application()
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)

    def harness(self, feeds) -> Harness:
        harness = Harness(feeds, self.folder, threaded=True)
        self.addCleanup(harness.manager.shutdown)
        return harness

    def test_collectors_run_on_worker_threads(self) -> None:
        feed = FakeFeed("weather", [{"temp": 21}])
        h = self.harness([feed])
        self.assertIsNone(h.manager._pool)  # no thread before a display asks
        h.manager.start_session({"weather"})
        self.assertTrue(wait_until(lambda: len(h.sent) == 1))
        self.assertEqual(h.sent, [("info.weather", {"generation": 1, "temp": 21})])
        self.assertTrue(feed.threads[0].startswith("espdesktop-feed"), feed.threads)
        self.assertNotEqual(feed.threads[0], threading.current_thread().name)

    def test_a_slow_collector_does_not_block_the_qt_thread_or_another_feed(self) -> None:
        slow = FakeFeed("weather", [{"temp": 21}])
        slow.block = threading.Event()
        fast = FakeFeed("perf", [{"cpuPercent": 7}], live=True)
        fast.interval = 0.05
        h = self.harness([slow, fast])
        began = time.monotonic()
        h.manager.start_session({"weather", "perf"})
        self.assertTrue(wait_until(lambda: slow.entered.is_set() and len(h.of_type("info.perf")) >= 3))
        # The Qt thread kept running its event loop while the slow collector sat there.
        self.assertLess(time.monotonic() - began, 2.5)
        self.assertEqual(h.of_type("info.weather"), [])
        self.assertTrue(h.entry("weather").busy)
        slow.block.set()
        self.assertTrue(wait_until(lambda: len(h.of_type("info.weather")) == 1))

    def test_a_result_arriving_after_the_session_ended_is_kept_but_not_sent(self) -> None:
        feed = FakeFeed("weather", [{"temp": 21}])
        feed.block = threading.Event()
        h = self.harness([feed])
        h.manager.start_session({"weather"})
        self.assertTrue(wait_until(feed.entered.is_set))
        h.manager.end_session()
        feed.block.set()
        self.assertTrue(wait_until(lambda: h.manager.state("weather") == {"temp": 21}))
        pump(0.05)
        self.assertEqual(h.sent, [])
        h.manager.start_session({"weather"})  # the next display gets it at once
        self.assertEqual(h.sent, [("info.weather", {"generation": 1, "temp": 21})])

    def test_shutdown_while_collecting_is_clean(self) -> None:
        feed = FakeFeed("weather", [{"temp": 21}])
        feed.block = threading.Event()
        h = self.harness([feed])
        h.manager.start_session({"weather"})
        self.assertTrue(wait_until(feed.entered.is_set))
        h.manager.shutdown()
        feed.block.set()
        pump(0.1)
        self.assertEqual(h.sent, [])
        self.assertEqual(feed.closed, 1)


if __name__ == "__main__":
    unittest.main()
