"""Display feed: monitor brightness and night light, with the tool answers
recorded on the development PC. No real ddcutil or hyprctl runs here."""
from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from espdesktop_companion import feeds  # noqa: E402
from espdesktop_companion.feeds import FeedError  # noqa: E402
from espdesktop_companion.feeds.display import (  # noqa: E402
    BacklightProbe,
    DdcutilProbe,
    DisplayFeed,
    HyprsunsetProbe,
    parse_ddcutil_brightness,
    warmth_percent,
)
from espdesktop_companion.protocol import Protocol  # noqa: E402

from feeds_support import FakeClock, Harness, application, contract_validator  # noqa: E402

DDCUTIL_ANSWER = "VCP 10 C 100 100\n"  # `ddcutil getvcp 10 --brief` on the development PC (AOC monitor)
HYPRSUNSET_ANSWER = "5000\n"  # `hyprctl hyprsunset temperature` there


class FakeTools:
    """Answers for subprocess.run, by program name; records every command line."""

    def __init__(self) -> None:
        self.answers: dict[str, object] = {}
        self.commands: list[list[str]] = []
        self.options: list[dict] = []

    def run(self, command, **options):
        self.commands.append(list(command))
        self.options.append(options)
        answer = self.answers.get(command[0], FileNotFoundError(command[0]))
        if isinstance(answer, BaseException):
            raise answer
        code, text = answer
        return subprocess.CompletedProcess(command, code, stdout=text, stderr="")

    def count(self, program: str) -> int:
        return sum(1 for command in self.commands if command[0] == program)


def installed(*programs: str):
    return lambda name: f"/usr/bin/{name}" if name in programs else None


def make_backlight(root: Path, name: str, current: object, maximum: object) -> Path:
    folder = root / name
    folder.mkdir(parents=True)
    (folder / "brightness").write_text(f"{current}\n", encoding="ascii")
    (folder / "max_brightness").write_text(f"{maximum}\n", encoding="ascii")
    return root


class WarmthTests(unittest.TestCase):
    def test_kelvin_to_warmth(self) -> None:
        cases = {6500: 0, 2500: 100, 4500: 50, 5000: 38, 6000: 13, 3200: 83, 5500: 25, 3500: 75,
                 1000: 100, 2000: 100, 6501: 0, 9000: 0, 20000: 0}
        for kelvin, warmth in cases.items():
            with self.subTest(kelvin):
                self.assertEqual(warmth_percent(kelvin), warmth)


class DdcutilTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tools = FakeTools()
        self.clock = FakeClock()

    def probe(self, **options) -> DdcutilProbe:
        return DdcutilProbe(run=self.tools.run, which=installed("ddcutil"), clock=self.clock.monotonic, **options)

    def test_parsing(self) -> None:
        self.assertEqual(parse_ddcutil_brightness(DDCUTIL_ANSWER), 100)
        self.assertEqual(parse_ddcutil_brightness("VCP 10 C 60 100"), 60)
        self.assertEqual(parse_ddcutil_brightness("VCP 10 C 128 255\n"), 50)
        self.assertEqual(parse_ddcutil_brightness("VCP 10 C 0 100\n"), 0)
        self.assertEqual(parse_ddcutil_brightness("VCP 10 C 150 100\n"), 100)  # never above the maximum
        self.assertEqual(parse_ddcutil_brightness("some warning\nVCP 10 C 72 100\n"), 72)
        for text in ("", "VCP 10 ERR", "VCP 12 C 50 100", "VCP 10 C 50 0", "Display not found",
                     "VCP 10 C fifty 100", "VCP 10 CNC x32 x00 x64 x00"):
            with self.subTest(text):
                self.assertIsNone(parse_ddcutil_brightness(text))

    def test_the_command_only_reads_feature_10(self) -> None:
        self.assertEqual(self.probe().command(), ["ddcutil", "getvcp", "10", "--brief"])
        self.assertEqual(self.probe(display=2).command(), ["ddcutil", "getvcp", "10", "--brief", "--display", "2"])
        self.tools.answers["ddcutil"] = (0, DDCUTIL_ANSWER)
        probe = self.probe()
        self.assertEqual(probe.read(), 100)
        self.assertEqual(self.tools.commands, [["ddcutil", "getvcp", "10", "--brief"]])
        self.assertNotIn("setvcp", " ".join(self.tools.commands[0]))
        options = self.tools.options[0]
        self.assertEqual(options["timeout"], 6.0)  # a monitor that does not answer cannot hold the collector
        self.assertIs(options["stdin"], subprocess.DEVNULL)

    def test_the_monitor_is_asked_at_most_every_ten_seconds(self) -> None:
        self.tools.answers["ddcutil"] = (0, "VCP 10 C 60 100\n")
        probe = self.probe()
        for _ in range(10):  # the feed collects every 5 s and more often on request
            self.assertEqual(probe.read(), 60)
            self.clock.advance(1.0)
        self.assertEqual(self.tools.count("ddcutil"), 1)
        self.tools.answers["ddcutil"] = (0, "VCP 10 C 80 100\n")
        self.assertEqual(probe.read(), 80)
        self.assertEqual(self.tools.count("ddcutil"), 2)
        self.assertEqual(self.probe(minimum_gap=1.0).minimum_gap, 10.0)  # the floor holds whatever the settings say
        self.assertEqual(self.probe(minimum_gap=45.0).minimum_gap, 45.0)

    def test_a_failed_read_keeps_the_last_value_for_a_minute(self) -> None:
        self.tools.answers["ddcutil"] = (0, "VCP 10 C 60 100\n")
        probe = self.probe()
        self.assertEqual(probe.read(), 60)
        self.tools.answers["ddcutil"] = (1, "Display not found\n")
        self.clock.advance(10)
        self.assertEqual(probe.read(), 60)  # one failed answer does not make the value jump
        self.clock.advance(60)
        self.assertIsNone(probe.read())

    def test_a_monitor_that_never_answers_is_asked_ever_less_often(self) -> None:
        self.tools.answers["ddcutil"] = subprocess.TimeoutExpired("ddcutil", 6.0)
        probe = self.probe()
        for _ in range(720):  # an hour of collections, five seconds apart
            self.assertIsNone(probe.read())
            self.clock.advance(5.0)
        self.assertLess(self.tools.count("ddcutil"), 20)
        self.assertEqual(probe.gap(), 300.0)
        self.tools.answers["ddcutil"] = (0, DDCUTIL_ANSWER)
        self.clock.advance(300)
        self.assertEqual(probe.read(), 100)
        self.assertEqual(probe.gap(), 10.0)

    def test_tool_missing_or_broken(self) -> None:
        self.assertFalse(DdcutilProbe(which=installed()).available())
        self.assertTrue(self.probe().available())
        for answer in (FileNotFoundError("ddcutil"), PermissionError("ddcutil"), (0, "nonsense"), (2, "")):
            self.tools.answers["ddcutil"] = answer
            self.assertIsNone(self.probe().read())


class BacklightTests(unittest.TestCase):
    def setUp(self) -> None:
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)

    def test_laptop_backlight(self) -> None:
        probe = BacklightProbe(make_backlight(self.root / "a", "intel_backlight", 46080, 96000))
        self.assertTrue(probe.available())
        self.assertEqual(probe.read(), 48)
        self.assertEqual(BacklightProbe(make_backlight(self.root / "b", "amdgpu_bl1", 255, 255)).read(), 100)
        self.assertEqual(BacklightProbe(make_backlight(self.root / "c", "x", 0, 255)).read(), 0)
        self.assertEqual(BacklightProbe(make_backlight(self.root / "d", "x", 999, 255)).read(), 100)

    def test_the_panels_own_backlight_is_preferred(self) -> None:
        root = make_backlight(self.root, "acpi_video0", 5, 10)
        make_backlight(root, "intel_backlight", 30, 100)
        make_backlight(root, "aaa_other", 1, 100)
        self.assertEqual(BacklightProbe(root).read(), 30)

    def test_no_backlight(self) -> None:
        self.assertFalse(BacklightProbe(self.root / "missing").available())
        self.assertIsNone(BacklightProbe(self.root / "missing").read())
        (self.root / "empty").mkdir()
        self.assertFalse(BacklightProbe(self.root / "empty").available())
        broken = BacklightProbe(make_backlight(self.root / "broken", "x", "abc", 0))
        self.assertTrue(broken.available())
        self.assertIsNone(broken.read())
        self.assertIsNone(BacklightProbe(make_backlight(self.root / "zero", "x", 5, 0)).read())


class HyprsunsetTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tools = FakeTools()

    def probe(self, environment=None, programs=("hyprctl", "hyprsunset")) -> HyprsunsetProbe:
        if environment is None:
            environment = {"HYPRLAND_INSTANCE_SIGNATURE": "abc_1_2"}
        return HyprsunsetProbe(run=self.tools.run, which=installed(*programs), environment=environment)

    def test_recorded_answer(self) -> None:
        self.tools.answers["hyprctl"] = (0, HYPRSUNSET_ANSWER)
        self.assertEqual(self.probe().read(), {"active": True, "kelvin": 5000, "warmth": 38})

    def test_it_only_ever_asks_never_sets(self) -> None:
        """`hyprctl hyprsunset identity` and `temperature <K>` change the screen; the probe must not send them."""
        self.assertEqual(HyprsunsetProbe.COMMAND, ("hyprctl", "hyprsunset", "temperature"))
        self.tools.answers["hyprctl"] = (0, HYPRSUNSET_ANSWER)
        probe = self.probe()
        for _ in range(5):
            probe.read()
        self.assertEqual(self.tools.commands, [["hyprctl", "hyprsunset", "temperature"]] * 5)
        self.assertEqual(self.tools.options[0]["timeout"], 2.0)

    def test_neutral_and_cooler_are_not_night_light(self) -> None:
        for text, expected in (("6500", {"active": False, "kelvin": 6500, "warmth": 0}),
                               ("7000\n", {"active": False, "kelvin": 7000, "warmth": 0}),
                               ("6000", {"active": True, "kelvin": 6000, "warmth": 13}),
                               ("2500", {"active": True, "kelvin": 2500, "warmth": 100}),
                               ("1000", {"active": True, "kelvin": 1000, "warmth": 100}),
                               ("999999", {"active": False, "kelvin": 25000, "warmth": 0})):
            with self.subTest(text):
                self.tools.answers["hyprctl"] = (0, text)
                self.assertEqual(self.probe().read(), expected)

    def test_hyprsunset_not_running_means_night_light_off(self) -> None:
        for answer in ((0, "Couldn't connect to hyprsunset\n"), (1, ""), (0, ""), (0, "invalid command"), (0, "-5"),
                       (0, "50"), (0, "5000 K")):
            with self.subTest(answer):
                self.tools.answers["hyprctl"] = answer
                self.assertEqual(self.probe().read(), {"active": False, "warmth": 0})

    def test_unknown_when_hyprctl_cannot_be_asked(self) -> None:
        for answer in (FileNotFoundError("hyprctl"), subprocess.TimeoutExpired("hyprctl", 2.0)):
            self.tools.answers["hyprctl"] = answer
            self.assertIsNone(self.probe().read())

    def test_only_available_inside_hyprland_with_hyprsunset_installed(self) -> None:
        self.assertTrue(self.probe().available())
        self.assertFalse(self.probe(environment={}).available())
        self.assertFalse(self.probe(environment={"HYPRLAND_INSTANCE_SIGNATURE": ""}).available())
        self.assertFalse(self.probe(programs=("hyprctl",)).available())
        self.assertFalse(self.probe(programs=("hyprsunset",)).available())


class FakeProbe:
    def __init__(self, name: str, value, available: bool = True) -> None:
        self.name = name
        self.value = value
        self.is_available = available
        self.reads = 0

    def available(self) -> bool:
        return self.is_available

    def read(self):
        self.reads += 1
        if isinstance(self.value, BaseException):
            raise self.value
        return self.value


class DisplayFeedTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.protocol = Protocol.load()

    def feed(self, brightness: list, night: list, **settings) -> DisplayFeed:
        feed = DisplayFeed(logger=lambda message: None,
                           brightness_probes=lambda feed: list(brightness),
                           night_light_probes=lambda feed: list(night))
        if settings:
            feed.configure({**DisplayFeed.DEFAULTS, **settings})
        return feed

    def assert_valid(self, fields: dict) -> None:
        self.assertTrue(feeds.contract_accepts(self.protocol, "info.display", {"generation": 1, **fields}), fields)
        self.assertEqual(feeds.undeclared_fields(self.protocol, "info.display", fields), [])

    def test_identity(self) -> None:
        feed = self.feed([], [])
        self.assertEqual((feed.kind, feed.message_type, feed.feature), ("display", "info.display", "info:display"))
        self.assertFalse(feed.live)  # sent only when something changed
        self.assertEqual(DisplayFeed.DEFAULTS, {
            "enabled": True, "interval_seconds": 5, "brightness_interval_seconds": 10,
            "brightness_source": "auto", "night_light_source": "auto", "ddcutil_display": 0,
        })
        self.assertEqual((feed.interval, feed.brightness_interval), (5.0, 10.0))

    def test_brightness_and_night_light(self) -> None:
        feed = self.feed([FakeProbe("ddcutil", 72)],
                         [FakeProbe("hyprsunset", {"active": True, "kelvin": 4900, "warmth": 40})])
        fields = feed.collect()
        self.assert_valid(fields)
        self.assertEqual(fields, {"brightness": 72, "nightLightActive": True, "nightLightKelvin": 4900,
                                  "nightLightWarmth": 40})

    def test_this_pcs_tools_end_to_end(self) -> None:
        tools = FakeTools()
        tools.answers.update({"ddcutil": (0, DDCUTIL_ANSWER), "hyprctl": (0, HYPRSUNSET_ANSWER)})
        clock = FakeClock()
        feed = DisplayFeed(
            logger=lambda message: None,
            brightness_probes=lambda feed: [
                BacklightProbe(Path("/nonexistent/backlight")),
                DdcutilProbe(feed.ddcutil_display, feed.brightness_interval, run=tools.run,
                             which=installed("ddcutil"), clock=clock.monotonic),
            ],
            night_light_probes=lambda feed: [HyprsunsetProbe(
                run=tools.run, which=installed("hyprctl", "hyprsunset"),
                environment={"HYPRLAND_INSTANCE_SIGNATURE": "sig"})],
        )
        fields = feed.collect()
        self.assert_valid(fields)
        self.assertEqual(fields, {"brightness": 100, "nightLightActive": True, "nightLightKelvin": 5000,
                                  "nightLightWarmth": 38})
        clock.advance(5)
        feed.collect()
        self.assertEqual((tools.count("ddcutil"), tools.count("hyprctl")), (1, 2))  # the monitor every 10 s only
        reading_only = (["ddcutil", "getvcp", "10", "--brief"], ["hyprctl", "hyprsunset", "temperature"])
        self.assertTrue(all(command in reading_only for command in tools.commands))

    def test_night_light_off(self) -> None:
        feed = self.feed([FakeProbe("backlight", 40)], [FakeProbe("hyprsunset", {"active": False, "warmth": 0})])
        fields = feed.collect()
        self.assert_valid(fields)
        self.assertEqual(fields, {"brightness": 40, "nightLightActive": False, "nightLightWarmth": 0})
        neutral = self.feed([], [FakeProbe("hyprsunset", {"active": False, "kelvin": 6500, "warmth": 0})])
        self.assertEqual(neutral.collect(), {"nightLightActive": False, "nightLightWarmth": 0})

    def test_the_first_probe_that_answers_is_used(self) -> None:
        backlight = FakeProbe("backlight", 35)
        ddc = FakeProbe("ddcutil", 90)
        self.assertEqual(self.feed([backlight, ddc], []).collect(), {"brightness": 35})
        self.assertEqual(ddc.reads, 0)  # the slow one is not even asked
        silent = FakeProbe("backlight", None)
        self.assertEqual(self.feed([silent, ddc], []).collect(), {"brightness": 90})
        missing = FakeProbe("backlight", 35, available=False)
        self.assertEqual(self.feed([missing, ddc], []).collect(), {"brightness": 90})
        self.assertEqual(missing.reads, 0)

    def test_what_cannot_be_read_is_left_out(self) -> None:
        feed = self.feed([FakeProbe("ddcutil", None)], [FakeProbe("hyprsunset", None)])
        fields = feed.collect()
        self.assert_valid(fields)
        self.assertEqual(fields, {})  # a message with only its generation: nothing is known right now
        only_night = self.feed([], [FakeProbe("hyprsunset", {"active": True, "kelvin": 3000, "warmth": 88})])
        self.assertEqual(only_night.collect(), {"nightLightActive": True, "nightLightKelvin": 3000,
                                                "nightLightWarmth": 88})

    def test_a_desktop_without_any_backend_is_a_quiet_failure(self) -> None:
        with self.assertRaisesRegex(FeedError, "no monitor brightness or night light"):
            self.feed([FakeProbe("ddcutil", 50, available=False)],
                      [FakeProbe("hyprsunset", {}, available=False)]).collect()
        with self.assertRaises(FeedError):
            self.feed([], []).collect()

    def test_sources_can_be_chosen_or_switched_off_in_the_settings(self) -> None:
        backlight, ddc = FakeProbe("backlight", 35), FakeProbe("ddcutil", 90)
        night = FakeProbe("hyprsunset", {"active": True, "kelvin": 4000, "warmth": 63})
        feed = self.feed([backlight, ddc], [night], brightness_source="ddcutil")
        self.assertEqual(feed.collect()["brightness"], 90)
        feed.configure({**DisplayFeed.DEFAULTS, "brightness_source": "off"})
        self.assertEqual(feed.collect(), {"nightLightActive": True, "nightLightKelvin": 4000, "nightLightWarmth": 63})
        self.assertEqual((backlight.reads, ddc.reads), (0, 1))
        feed.configure({**DisplayFeed.DEFAULTS, "night_light_source": "OFF", "brightness_source": " Backlight "})
        self.assertEqual(feed.collect(), {"brightness": 35})
        feed.configure({**DisplayFeed.DEFAULTS, "night_light_source": "off", "brightness_source": "off"})
        with self.assertRaises(FeedError):
            feed.collect()

    def test_bad_settings_fall_back(self) -> None:
        feed = self.feed([], [], interval_seconds=0.1, brightness_interval_seconds=1, brightness_source="magic",
                         night_light_source=5, ddcutil_display="two")
        self.assertEqual((feed.interval, feed.brightness_interval), (2.0, 10.0))
        self.assertEqual((feed.brightness_source, feed.night_light_source, feed.ddcutil_display), ("auto", "auto", 0))
        feed.configure({"ddcutil_display": 3, "brightness_interval_seconds": 30})
        self.assertEqual((feed.ddcutil_display, feed.brightness_interval, feed.interval), (3, 30.0, 5.0))

    def test_default_probes_follow_the_settings(self) -> None:
        feed = DisplayFeed(logger=lambda message: None)
        feed.configure({**DisplayFeed.DEFAULTS, "ddcutil_display": 2, "brightness_interval_seconds": 25})
        probes = feed._make_brightness_probes(feed)
        self.assertEqual([probe.name for probe in probes], ["backlight", "ddcutil"])
        self.assertEqual((probes[1].display, probes[1].minimum_gap), (2, 25.0))
        self.assertEqual([probe.name for probe in feed._make_night_light_probes(feed)], ["hyprsunset"])

    def test_values_are_clamped_into_the_contract(self) -> None:
        feed = self.feed([FakeProbe("ddcutil", 100)],
                         [FakeProbe("hyprsunset", {"active": True, "kelvin": 10, "warmth": 400})])
        fields = feed.collect()
        self.assert_valid(fields)
        self.assertEqual((fields["nightLightKelvin"], fields["nightLightWarmth"]), (1000, 100))


class DisplayThroughTheManagerTests(unittest.TestCase):
    """The display state is sent when it changes, not every five seconds."""

    def test_only_changes_are_sent(self) -> None:
        application()
        brightness = FakeProbe("ddcutil", 100)
        night = FakeProbe("hyprsunset", {"active": True, "kelvin": 5000, "warmth": 38})
        feed = DisplayFeed(logger=lambda message: None, brightness_probes=lambda feed: [brightness],
                           night_light_probes=lambda feed: [night])
        with tempfile.TemporaryDirectory() as folder:
            h = Harness([feed], Path(folder), validate=contract_validator())
            self.addCleanup(h.manager.shutdown)
            h.manager.start_session({"display"})
            for _ in range(12):  # a minute
                h.tick(5)
            self.assertEqual(h.of_type("info.display"), [
                {"generation": 1, "brightness": 100, "nightLightActive": True, "nightLightKelvin": 5000,
                 "nightLightWarmth": 38},
            ])
            self.assertEqual(brightness.reads, 12)
            night.value = {"active": True, "kelvin": 3200, "warmth": 83}  # the user drags the warmth slider
            h.tick(5)
            brightness.value = 60
            h.tick(5)
            night.value = {"active": False, "warmth": 0}  # night light switched off
            h.tick(5)
            h.tick(5)
            self.assertEqual(h.of_type("info.display")[1:], [
                {"generation": 2, "brightness": 100, "nightLightActive": True, "nightLightKelvin": 3200,
                 "nightLightWarmth": 83},
                {"generation": 3, "brightness": 60, "nightLightActive": True, "nightLightKelvin": 3200,
                 "nightLightWarmth": 83},
                {"generation": 4, "brightness": 60, "nightLightActive": False, "nightLightWarmth": 0},
            ])


if __name__ == "__main__":
    unittest.main()
