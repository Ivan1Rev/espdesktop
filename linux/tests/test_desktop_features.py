"""Shortcuts, sound controls, PC stats and media actions: message building and contract checks."""
from __future__ import annotations

import json
import os
import re
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from collections import namedtuple
from pathlib import Path
from unittest import mock

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from espdesktop_companion import audio, catalogue, hyprland, keymap, media, metrics, session, shortcuts  # noqa: E402
from espdesktop_companion.catalogue import DesktopApp  # noqa: E402
from espdesktop_companion.client import capabilities_for  # noqa: E402
from espdesktop_companion.protocol import Protocol  # noqa: E402

PROTOCOL = Protocol.load()


def valid(message_type: str, **fields: object) -> bool:
    message = PROTOCOL.message(message_type, **fields)
    return PROTOCOL.validate(message, "mac_to_panel", "connected") and PROTOCOL.encoded_length_ok(message)


def app(app_id: str, desktop_id: str, name: str, argv: tuple[str, ...], wm_class: str | None = None) -> DesktopApp:
    return DesktopApp(id=app_id, desktop_id=desktop_id, path=Path("/tmp") / desktop_id, name=name,
                      exec_argv=argv, terminal=False, icon="", wm_class=wm_class, categories=())


class ShortcutParsingTests(unittest.TestCase):
    def test_command_and_control_both_send_ctrl(self) -> None:
        self.assertEqual(shortcuts.shortcut_strokes("shortcut.control+t"), [[29, 20]])
        self.assertEqual(shortcuts.shortcut_strokes("shortcut.command+f"), [[29, 33]])
        self.assertEqual(shortcuts.shortcut_strokes("shortcut.control+shift+t"), [[29, 42, 20]])
        self.assertEqual(shortcuts.shortcut_strokes("shortcut.option+left"), [[56, 105]])

    def test_scoped_sequences_and_keys(self) -> None:
        self.assertEqual(shortcuts.shortcut_strokes("shortcut.scoped.f5"), [[63]])
        self.assertEqual(shortcuts.shortcut_strokes("shortcut.scoped.f13"), [[183]])
        self.assertEqual(shortcuts.shortcut_strokes("shortcut.scoped.keypad7"), [[71]])
        self.assertEqual(shortcuts.shortcut_strokes("shortcut.scoped.control+k~control+s"), [[29, 37], [29, 31]])
        self.assertEqual(shortcuts.shortcut_strokes("shortcut.escape-twice"), [[1], [1]])
        self.assertEqual(shortcuts.shortcut_strokes("shortcut.claude-escape"), [[1]])
        self.assertEqual(shortcuts.shortcut_strokes("shortcut.shift+escape"), [[42, 1]])
        self.assertEqual(shortcuts.shortcut_strokes("shortcut.tab"), [[15]])

    def test_rejects_unsafe_or_unknown_shortcuts(self) -> None:
        for action in (
            "shortcut.option+tab", "shortcut.option+f4", "shortcut.control+escape",
            "shortcut.control+option+forwarddelete", "shortcut.control+option+delete",
            "shortcut.control+option+f2", "shortcut.function+f", "shortcut.f5", "shortcut.t",
            "shortcut.control+control+t", "shortcut.control+insert", "shortcut.scoped.a~b~c~d",
            "shortcut.control+k~control+s", "shortcut.super+t", "folder.x", "shortcut.",
        ):
            with self.subTest(action):
                self.assertIsNone(shortcuts.shortcut_strokes(action))

    def test_ydotool_presses_then_releases_in_reverse(self) -> None:
        self.assertEqual(shortcuts.ydotool_arguments([29, 42, 20]), ["29:1", "42:1", "20:1", "20:0", "42:0", "29:0"])

    def test_perform_refuses_scoped_shortcut_without_approved_app(self) -> None:
        self.assertEqual(shortcuts.perform("shortcut.scoped.control+t", None, True)[0], "not_allowed")
        self.assertEqual(shortcuts.perform("shortcut.option+tab", None, False)[0], "not_allowed")


class PresetCatalogueTests(unittest.TestCase):
    def setUp(self) -> None:
        self.apps = [
            app("linux.codium", "codium.desktop", "VSCodium", ("/usr/bin/codium",), "VSCodium"),
            app("linux.google-chrome", "google-chrome.desktop", "Google Chrome", ("/usr/bin/google-chrome-stable",)),
            app("linux.spotify", "spotify.desktop", "Spotify", ("spotify",), "spotify"),
            app("linux.org.gnome.Maps", "org.gnome.Maps.desktop", "Maps", ("gnome-maps",)),
            app("linux.my_app", "my_app.desktop", "Firefox", ("firefox",)),
        ]
        self.catalogue = shortcuts.PresetCatalogue()

    def test_matches_linux_apps_to_presets(self) -> None:
        matched = {entry.id: template.name for entry, template in self.catalogue.applications(self.apps)}
        self.assertEqual(matched.get("linux.codium"), "visual-studio-code")
        self.assertEqual(matched.get("linux.google-chrome"), "google-chrome")
        self.assertEqual(matched.get("linux.spotify"), "spotify")
        self.assertNotIn("linux.org.gnome.Maps", matched)  # Windows-only template
        self.assertNotIn("linux.my_app", matched)  # the editor rejects underscores in app ids

    def test_every_page_validates(self) -> None:
        index, complete = self.catalogue.page(self.apps, "index", 0)
        self.assertTrue(complete)
        self.assertIn("linux.spotify", index)
        self.assertNotIn("shortcutPlatform", index)
        self.assertTrue(valid("shortcut.catalogue.page", requestId=1, appId="index", page=0,
                              catalogueVersion=1, complete=complete, json=index))
        for entry, template in self.catalogue.applications(self.apps):
            page = 0
            while True:
                text, complete = self.catalogue.page(self.apps, entry.id, page)
                fields = {"json": text} if text is not None else {}
                self.assertTrue(valid("shortcut.catalogue.page", requestId=7, appId=entry.id, page=page,
                                      catalogueVersion=3, complete=complete, **fields), (entry.id, page))
                if complete:
                    break
                page += 1
            self.assertEqual(page, max(0, (len(template.presets) - shortcuts.STARTER_SIZE + 23) // 24))

    def test_preset_shortcuts_become_valid_action_ids(self) -> None:
        for template in self.catalogue.templates:
            for preset in template.presets:
                action = "shortcut." + preset.display_shortcut
                self.assertIsNotNone(shortcuts.shortcut_strokes(action), (template.name, action))
                if action.startswith("shortcut.scoped."):
                    continue
                self.assertTrue(any(mod in preset.shortcut for mod in ("control", "option", "command")))

    def test_unknown_app_has_no_page(self) -> None:
        self.assertEqual(self.catalogue.page(self.apps, "linux.unknown", 0), (None, True))

    def test_definitions_fit_the_legacy_page(self) -> None:
        for definition in self.catalogue.definitions(self.apps):
            self.assertTrue(valid("catalogue.definitions.page", generation=1, page=0, complete=True,
                                  items=[{"kind": "application", "json": definition}]))


class CapabilityTests(unittest.TestCase):
    def test_capabilities_follow_display_version(self) -> None:
        values = capabilities_for(24, True)
        self.assertIn("keyboard_shortcuts", values)
        self.assertIn("shortcut_catalogue_on_demand", values)
        self.assertNotIn("windows_companion", values)
        self.assertTrue(valid("capabilities", values=values))
        older = capabilities_for(22, False)
        self.assertIn("keyboard_shortcuts_unavailable", older)
        self.assertNotIn("shortcut_catalogue_on_demand", older)


def _volume(value: int) -> dict:
    return {"front-left": {"value": value}, "front-right": {"value": value}}


class AudioTests(unittest.TestCase):
    def snapshot(self, sources: list | None = None, default_source: str = "mic") -> audio.AudioSnapshot:
        info = {"default_sink_name": "speakers", "default_source_name": default_source}
        sinks = [{"name": "speakers", "mute": False, "volume": _volume(39322)}]
        if sources is None:
            sources = [
                {"name": "speakers.monitor", "description": "Monitor", "mute": False, "volume": _volume(65536),
                 "properties": {"device.class": "monitor"}},
                {"name": "mic", "description": "USB Mic", "mute": True, "volume": _volume(17990), "properties": {}},
            ]
        inputs = [
            {"index": 12, "corked": True, "volume": _volume(20000),
             "properties": {"application.process.binary": "spotify"}},
            {"index": 13, "corked": False, "volume": _volume(32768),
             "properties": {"application.process.binary": "spotify"}},
            {"index": 14, "corked": False, "volume": _volume(65536), "properties": {"media.name": "Equalizer"}},
        ]
        identify = lambda properties: "linux.spotify" if properties.get("application.process.binary") == "spotify" else None  # noqa: E731
        return audio.parse_snapshot(info, sinks, sources, inputs, identify)

    def test_parses_default_devices_inputs_and_apps(self) -> None:
        snapshot = self.snapshot()
        values = {key: value.value for key, value in snapshot.values.items()}
        level = audio.input_level_id("mic")
        self.assertEqual(values["media.output_volume"], 60)
        self.assertEqual(values["media.output_mute"], 0)
        self.assertEqual(values["media.input_volume"], 27)
        self.assertEqual(values["media.input_mute"], 100)
        self.assertEqual(values[level], 27)
        self.assertEqual(values["app.volume.linux.spotify"], 50)  # the playing stream wins
        self.assertEqual(snapshot.streams["app.volume.linux.spotify"], [12, 13])
        self.assertEqual(snapshot.inputs, [{"id": level, "label": "USB Mic"}])
        for control, state in snapshot.values.items():
            self.assertTrue(valid("value.state", controlId=control, available=True, value=state.value))
        self.assertTrue(valid("catalogue.page", generation=1, page=0, complete=True, items=snapshot.inputs))

    def test_missing_microphone_reports_no_input_device(self) -> None:
        snapshot = self.snapshot(sources=[], default_source="")
        state = snapshot.values["media.input_mute"]
        self.assertIsNone(state.value)
        self.assertTrue(state.no_input_device)
        self.assertTrue(valid("value.state", controlId="media.input_mute", available=False, noInputDevice=True))

    def test_capability_gates(self) -> None:
        self.assertTrue(audio.supported("media.output_volume", 1))
        self.assertFalse(audio.supported("app.volume.linux.spotify", 9))
        self.assertTrue(audio.supported("app.volume.linux.spotify", 10))
        self.assertFalse(audio.supported(audio.input_level_id("mic"), 11))
        self.assertFalse(audio.supported("media.cough", 24))

    def test_set_value_rejects_bad_requests_without_running_tools(self) -> None:
        self.assertFalse(audio.set_value("media.output_mute", 50, None))
        self.assertFalse(audio.set_value("media.output_volume", 101, None))
        self.assertFalse(audio.set_value("app.volume.linux.spotify", 40, None))
        self.assertFalse(audio.set_value(audio.input_level_id("nope"), 40, audio.AudioSnapshot()))

    def test_streams_match_approved_apps(self) -> None:
        from espdesktop_companion.client import CompanionClient
        chrome = app("linux.google-chrome", "google-chrome.desktop", "Google Chrome (Work)",
                     ("/usr/bin/google-chrome-stable",))
        wps = app("linux.com.wps.Office", "com.wps.Office.desktop", "WPS", ("flatpak", "run", "com.wps.Office"))
        self.assertNotIn("flatpak", shortcuts.app_targets(wps))
        identify = CompanionClient._audio_identifier(
            [(entry.id, shortcuts.app_targets(entry)) for entry in (chrome, wps)])
        self.assertEqual(identify({"application.name": "Google Chrome", "application.process.binary": "chrome"}),
                         "linux.google-chrome")
        self.assertEqual(identify({"pipewire.access.portal.app_id": "com.wps.Office"}), "linux.com.wps.Office")
        self.assertIsNone(identify({"media.name": "Equalizer"}))

    def test_percent_clamps_boosted_volume(self) -> None:
        self.assertEqual(audio.percent(_volume(98304)), 100)
        self.assertIsNone(audio.percent({}))


Partition = namedtuple("Partition", "device mountpoint fstype")
Usage = namedtuple("Usage", "total used free")
Stat = namedtuple("Stat", "isup")
Address = namedtuple("Address", "family address")


class MetricsTests(unittest.TestCase):
    def test_storage_devices_dedupe_subvolumes_and_skip_boot(self) -> None:
        partitions = [
            Partition("/dev/nvme0n1p2", "/home", "btrfs"),
            Partition("/dev/nvme0n1p2", "/", "btrfs"),
            Partition("/dev/nvme0n1p1", "/boot", "vfat"),
            Partition("/dev/sda2", "/mnt/data", "ntfs3"),
            Partition("/dev/sdb1", "/run/media/me/ISO", "iso9660"),
        ]
        usage = {"/": Usage(100, 60, 40), "/mnt/data": Usage(200, 50, 150)}
        devices = metrics.storage_devices(partitions, lambda mount: usage[mount], uuids={})
        self.assertEqual([device["id"] for device in devices][0], "startup")
        self.assertEqual([device["label"] for device in devices], ["System", "data"])
        self.assertEqual(devices[0]["usagePercent"], 60.0)

    def test_default_route_and_interfaces(self) -> None:
        table = ("Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\n"
                 "wlan0\t00000000\t0100A8C0\t0003\t0\t0\t600\t00000000\n"
                 "enp6s0\t00000000\t0100A8C0\t0003\t0\t0\t100\t00000000\n")
        self.assertEqual(metrics.default_route_interface(table), "enp6s0")
        interfaces = metrics.network_interfaces(
            {"lo": Stat(True), "enp6s0": Stat(True), "wlan0": Stat(True), "docker0": Stat(True), "enp7s0": Stat(False)},
            {"enp6s0": [Address(socket.AF_INET6, "fe80::1%enp6s0"), Address(socket.AF_INET, "192.0.2.10")],
             "wlan0": [Address(socket.AF_INET6, "fe80::2%wlan0")]},
            "enp6s0",
        )
        self.assertEqual(interfaces, [
            {"id": "enp6s0", "label": "enp6s0", "address": "192.0.2.10"},
            {"id": "wlan0", "label": "wlan0", "address": "fe80::2"},
        ])

    def test_sample_validates_against_the_contract(self) -> None:
        sampler = metrics.MetricsSampler()
        if not sampler.available():
            self.skipTest("psutil is not installed")
        fields = sampler.sample()
        self.assertTrue(valid("system_metrics", generation=1, **fields), fields)

    def test_unavailable_message_validates(self) -> None:
        self.assertTrue(valid("system_metrics", generation=4, available=False))


class MediaTests(unittest.TestCase):
    def test_prefers_playing_player(self) -> None:
        self.assertEqual(media.choose_player([("firefox", "Paused"), ("spotify", "Playing")]), "spotify")
        self.assertEqual(media.choose_player([("vlc", "Stopped"), ("firefox", "Paused")]), "firefox")
        self.assertEqual(media.choose_player([("vlc", "")]), "vlc")
        self.assertIsNone(media.choose_player([]))

    def test_actions_are_valid_catalogue_items_with_icons(self) -> None:
        items = [{"id": action, "label": label} for action, (label, _) in media.ACTIONS.items()]
        self.assertTrue(valid("catalogue.page", generation=1, page=0, complete=True, items=items))
        for action in media.ACTIONS:
            self.assertFalse(action.startswith("media."))  # retired ids the firmware drops
            self.assertIn(media.icon_kind(action), ("play-pause", "next", "previous"))
            # The v1.6.2 editor's App Volume list only takes ids matching this pattern.
            self.assertIsNone(re.fullmatch(r"[A-Za-z0-9.-]{1,96}", action), action)
            self.assertTrue(re.fullmatch(r"[A-Za-z0-9._-]{1,96}", action), action)  # firmware app id
        self.assertIsNone(media.icon_kind("linux.spotify"))

    def test_media_icons_are_white_glyphs_on_a_blue_tile(self) -> None:
        from PyQt6.QtGui import QGuiApplication
        from espdesktop_companion.icons import media_icon_rgb565a8
        QGuiApplication.instance() or QGuiApplication([])
        side = 240

        def colour(pixels: bytes, x: int, y: int) -> tuple[int, int]:
            index = y * side + x
            return pixels[2 * index] | (pixels[2 * index + 1] << 8), pixels[side * side * 2 + index]

        blue = (0x15 >> 3) << 11 | (0x65 >> 2) << 5 | (0xC0 >> 3)
        for kind, glyph_x in (("play-pause", 0.30), ("next", 0.40), ("previous", 0.31)):
            pixels = media_icon_rgb565a8(kind, side)
            self.assertEqual(len(pixels), side * side * 3)
            self.assertEqual(colour(pixels, int(side * glyph_x), side // 2), (0xFFFF, 255), kind)
            self.assertEqual(colour(pixels, side // 2, int(side * 0.2)), (blue, 255), kind)
            self.assertEqual(colour(pixels, 0, 0)[1], 0, kind)  # transparent outside the tile
        self.assertIsNone(media_icon_rgb565a8("unknown", side))


class ConfigTests(unittest.TestCase):
    def test_shortcuts_are_opt_in_and_ignore_legacy_key(self) -> None:
        from espdesktop_companion.config import Config
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "config.json"
            self.assertFalse(Config.load(path).shortcuts_enabled)
            path.write_text('{"shortcuts_enabled": true}', encoding="utf-8")
            self.assertFalse(Config.load(path).shortcuts_enabled)
            path.write_text('{"allow_keyboard_shortcuts": true}', encoding="utf-8")
            self.assertTrue(Config.load(path).shortcuts_enabled)
            config = Config.load(path)
            config.save()
            self.assertTrue(Config.load(path).shortcuts_enabled)


# -- safety fixes: every external tool below is a recording fake ------------


def completed(argv: list[str], stdout: str = "", returncode: int = 0) -> subprocess.CompletedProcess:
    return subprocess.CompletedProcess(argv, returncode, stdout, "")


def environment(hyprland_session: bool) -> dict[str, str]:
    """The current environment as a systemd user service sees it: no XDG_SESSION_ID."""
    values = {key: value for key, value in os.environ.items()
              if key not in ("XDG_SESSION_ID", "HYPRLAND_INSTANCE_SIGNATURE")}
    if hyprland_session:
        values["HYPRLAND_INSTANCE_SIGNATURE"] = "test"
    return values


class FakeTools:
    """Stands in for hyprctl (``hyprland._hyprctl``) and loginctl (``session._run``)."""

    def __init__(self, hyprctl: dict[tuple[str, ...], object] | None = None,
                 loginctl: dict[tuple[str, ...], object] | None = None) -> None:
        self.hyprctl_answers = hyprctl or {}
        self.loginctl_answers = loginctl or {}
        self.calls: list[tuple[str, ...]] = []

    @staticmethod
    def _answer(answers: dict, key: tuple[str, ...], argv: list[str]) -> subprocess.CompletedProcess:
        if key not in answers:
            raise AssertionError(f"unexpected command: {argv}")
        answer = answers[key]
        if isinstance(answer, list):  # successive answers; the last one repeats
            answer = answer.pop(0) if len(answer) > 1 else answer[0]
        return answer if isinstance(answer, subprocess.CompletedProcess) else completed(argv, str(answer))

    def hyprctl(self, *args: str, timeout: float = 2.0) -> subprocess.CompletedProcess:
        key = args if args[0] != "dispatch" else ("dispatch",)
        self.calls.append(("hyprctl", *args))
        return self._answer(self.hyprctl_answers, key, ["hyprctl", *args])

    def run(self, argv: list[str], timeout: float = 2.0) -> subprocess.CompletedProcess:
        self.calls.append(tuple(argv))
        return self._answer(self.loginctl_answers, tuple(argv), argv)

    def patch(self, test: unittest.TestCase, hyprland_session: bool) -> None:
        for patcher in (mock.patch.dict(os.environ, environment(hyprland_session), clear=True),
                        mock.patch.object(hyprland, "_hyprctl", self.hyprctl),
                        mock.patch.object(session, "_run", self.run)):
            patcher.start()
            test.addCleanup(patcher.stop)


SHOW_HINT = ("loginctl", "show-session", "auto", "-p", "LockedHint", "--value")
LOCK = ("loginctl", "lock-session", "auto")


class LockStateTests(unittest.TestCase):
    def test_user_service_asks_logind_for_the_display_session(self) -> None:
        tools = FakeTools(loginctl={SHOW_HINT: "yes\n"})
        tools.patch(self, hyprland_session=False)
        self.assertIs(session.lock_state(), True)
        self.assertTrue(session.is_locked())
        self.assertEqual(set(tools.calls), {SHOW_HINT})  # system bus via loginctl, never the session bus
        tools.loginctl_answers[SHOW_HINT] = "no\n"
        self.assertIs(session.lock_state(), False)

    def test_unreadable_lock_state_is_unknown(self) -> None:
        tools = FakeTools(loginctl={SHOW_HINT: completed(list(SHOW_HINT), "", 1)})
        tools.patch(self, hyprland_session=False)
        self.assertIsNone(session.lock_state())
        self.assertFalse(session.is_locked())

    def test_hyprland_lock_comes_from_the_compositor(self) -> None:
        tools = FakeTools(hyprctl={("-j", "locked"): '{"locked": true}'})
        tools.patch(self, hyprland_session=True)
        self.assertIs(session.lock_state(), True)
        tools.hyprctl_answers[("-j", "locked")] = '{"locked": false}'
        self.assertIs(session.lock_state(), False)
        self.assertNotIn(SHOW_HINT, tools.calls)

    def test_hyprland_without_compositor_answer_is_not_called_unlocked(self) -> None:
        tools = FakeTools(hyprctl={("-j", "locked"): "unknown request"}, loginctl={SHOW_HINT: "no\n"})
        tools.patch(self, hyprland_session=True)
        self.assertIsNone(session.lock_state())  # Hyprland lockers never set LockedHint
        tools.loginctl_answers[SHOW_HINT] = "yes\n"
        self.assertIs(session.lock_state(), True)


class LockSessionTests(unittest.TestCase):
    def setUp(self) -> None:
        patcher = mock.patch.object(session, "LOCK_CONFIRM_SECONDS", 0.3)
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_unregistered_lock_global_falls_back_to_logind_and_reports_failure(self) -> None:
        tools = FakeTools(hyprctl={("-j", "globalshortcuts"): '[{"name": "other:thing"}]',
                                   ("-j", "locked"): '{"locked": false}'},
                          loginctl={LOCK: ""})
        tools.patch(self, hyprland_session=True)
        self.assertFalse(hyprland.lock_screen())
        self.assertFalse(session.lock_session())  # nothing locked: not "performed"
        self.assertIn(LOCK, tools.calls)
        self.assertNotIn(("dispatch",), [call[1:2] for call in tools.calls])

    def test_registered_lock_global_is_confirmed_before_success(self) -> None:
        tools = FakeTools(hyprctl={("-j", "globalshortcuts"): '[{"name": "quickshell:lock"}]',
                                   ("dispatch",): "ok",
                                   ("-j", "locked"): ['{"locked": false}', '{"locked": true}']})
        tools.patch(self, hyprland_session=True)
        self.assertTrue(session.lock_session())
        self.assertIn(("hyprctl", "dispatch", 'hl.dsp.global("quickshell:lock")'), tools.calls)
        self.assertNotIn(LOCK, tools.calls)

    def test_other_desktops_lock_the_display_session_through_logind(self) -> None:
        tools = FakeTools(loginctl={LOCK: ""})
        tools.patch(self, hyprland_session=False)
        self.assertTrue(session.lock_session())
        self.assertEqual(tools.calls, [LOCK])


class ReplaySafetyTests(unittest.TestCase):
    def setUp(self) -> None:
        self.chrome = app("linux.google-chrome", "google-chrome.desktop", "Google Chrome",
                          ("/usr/bin/google-chrome-stable",))
        self.sent: list[list[int]] = []
        for patcher in (mock.patch.object(shortcuts, "send_chord", side_effect=self._send),
                        mock.patch.object(shortcuts, "localize", side_effect=lambda strokes: strokes)):
            patcher.start()
            self.addCleanup(patcher.stop)

    def _send(self, chord: list[int]) -> bool:
        self.sent.append(chord)
        return True

    def windows(self, *answers: set[str] | None, running: bool = True) -> None:
        for patcher in (mock.patch.object(hyprland, "active_window_classes", side_effect=list(answers)),
                        mock.patch.object(hyprland, "running", return_value=running)):
            patcher.start()
            self.addCleanup(patcher.stop)

    def test_unconfirmed_front_app_is_refused(self) -> None:
        self.windows(None, running=False)  # KDE: the compositor cannot be asked
        status, _ = shortcuts.perform("shortcut.scoped.control+w", self.chrome, True)
        self.assertEqual(status, "not_found")
        self.assertEqual(self.sent, [])

    def test_slow_compositor_answer_counts_as_not_in_front(self) -> None:
        with mock.patch.object(hyprland, "active_window_classes", return_value=None), \
                mock.patch.object(hyprland, "running", return_value=True):
            self.assertIsNone(shortcuts.wait_for_active(self.chrome, 0.1))

    def test_focus_lost_after_first_stroke_stops_the_sequence(self) -> None:
        self.windows({"google-chrome"}, {"kitty"})
        status, _ = shortcuts.perform("shortcut.scoped.control+k~control+s", self.chrome, True)
        self.assertEqual(status, "not_found")
        self.assertEqual(self.sent, [[29, 37]])

    def test_lock_during_a_sequence_stops_it(self) -> None:
        self.windows({"google-chrome"}, {"google-chrome"}, {"google-chrome"})
        allowed = iter([True, False])
        status, _ = shortcuts.perform("shortcut.scoped.control+k~control+s", self.chrome, True,
                                      lambda: next(allowed))
        self.assertEqual(status, "not_allowed")
        self.assertEqual(self.sent, [[29, 37]])

    def test_lock_before_the_first_stroke_sends_nothing(self) -> None:
        status, _ = shortcuts.perform("shortcut.control+t", None, False, lambda: False)
        self.assertEqual(status, "not_allowed")
        self.assertEqual(self.sent, [])

    def test_concurrent_replays_never_overlap(self) -> None:
        active: list[int] = []
        overlaps: list[int] = []

        def slow_send(chord: list[int]) -> bool:
            active.append(1)
            if len(active) > 1:
                overlaps.append(1)
            time.sleep(0.03)
            active.pop()
            self.sent.append(chord)
            return True

        with mock.patch.object(shortcuts, "send_chord", side_effect=slow_send):
            threads = [threading.Thread(target=shortcuts.perform, args=(action, None, False))
                       for action in ("shortcut.control+shift+t", "shortcut.control+w", "shortcut.escape-twice")]
            for thread in threads:
                thread.start()
            for thread in threads:
                thread.join(5)
        self.assertEqual(overlaps, [])
        self.assertEqual(len(self.sent), 4)


class KeyReleaseTests(unittest.TestCase):
    def test_timeout_releases_the_pressed_keys(self) -> None:
        calls: list[list[str]] = []
        masks: list[set] = []

        def fake_run(argv, **kwargs):
            calls.append(argv)
            masks.append(signal.pthread_sigmask(signal.SIG_BLOCK, []))
            if len(calls) == 1:
                raise subprocess.TimeoutExpired(argv, kwargs.get("timeout"))
            return completed(argv)

        before = signal.pthread_sigmask(signal.SIG_BLOCK, [])
        with mock.patch.object(shortcuts.subprocess, "run", side_effect=fake_run):
            self.assertFalse(shortcuts.send_chord([29, 17]))
        self.assertEqual(calls[0], ["ydotool", "key", "29:1", "17:1", "17:0", "29:0"])
        self.assertEqual(calls[1], ["ydotool", "key", "17:0", "29:0"])
        # A service stop (SIGTERM to the cgroup) cannot cut ydotool between key-down and key-up.
        self.assertTrue(all(signal.SIGTERM in mask for mask in masks))
        self.assertEqual(signal.pthread_sigmask(signal.SIG_BLOCK, []), before)

    def test_successful_chord_needs_no_release(self) -> None:
        with mock.patch.object(shortcuts.subprocess, "run", return_value=completed([])) as run:
            self.assertTrue(shortcuts.send_chord([29, 20]))
        self.assertEqual(run.call_count, 1)


class KeyboardLayoutTests(unittest.TestCase):
    def setUp(self) -> None:
        if keymap.compile_keymap(layout="us") is None:
            self.skipTest("libxkbcommon or its layout data is not available")

    def localized(self, action: str, layout: str, index: int = 0):
        active = keymap.ActiveLayout(layout.split(","), [], index, keymap.compile_keymap(layout=layout))
        with mock.patch.object(keymap, "active_layout", return_value=active):
            return shortcuts.localize(shortcuts.shortcut_strokes(action))

    def test_letters_follow_the_active_layout(self) -> None:
        self.assertEqual(self.localized("shortcut.control+a", "fr"), [[29, 16]])  # not Ctrl+Q
        self.assertEqual(self.localized("shortcut.control+z", "de"), [[29, 21]])  # not Ctrl+Y
        self.assertEqual(self.localized("shortcut.control+shift+t", "gb,us"), [[29, 42, 20]])
        self.assertEqual(self.localized("shortcut.control+a", "ru,us"), [[29, 30]])  # first Latin layout

    def test_punctuation_follows_the_active_layout_or_is_refused(self) -> None:
        self.assertEqual(self.localized("shortcut.control+keybackslash", "gb,us"), [[29, 86]])
        self.assertEqual(self.localized("shortcut.control+keybackslash", "gb,us", index=1), [[29, 43]])
        self.assertIsNone(self.localized("shortcut.control+keyslash", "fr"))  # needs Shift there

    def test_digits_and_named_keys_keep_their_position(self) -> None:
        with mock.patch.object(keymap, "active_layout", side_effect=AssertionError("not needed")):
            self.assertEqual(shortcuts.localize(shortcuts.shortcut_strokes("shortcut.1")), [[2]])
            self.assertEqual(shortcuts.localize(shortcuts.shortcut_strokes("shortcut.escape-twice")), [[1], [1]])

    def test_unreadable_layout(self) -> None:
        strokes = shortcuts.shortcut_strokes("shortcut.control+a")
        with mock.patch.object(keymap, "active_layout", return_value=None):
            self.assertEqual(shortcuts.localize(strokes), strokes)  # not Hyprland: US positions
        with mock.patch.object(keymap, "active_layout", return_value=keymap.ActiveLayout(["fr"], [], 0, None)):
            self.assertIsNone(shortcuts.localize(strokes))
        with mock.patch.object(keymap, "active_layout", return_value=keymap.ActiveLayout(["us"], [], 0, None)):
            self.assertEqual(shortcuts.localize(strokes), strokes)

    def test_reads_the_ydotool_keyboard_from_hyprland(self) -> None:
        devices = {"keyboards": [
            {"name": "main-keyboard", "layout": "us", "variant": "", "options": "", "active_layout_index": 0,
             "main": True},
            {"name": "ydotoold-virtual-device", "rules": "", "model": "", "layout": "gb,de", "variant": ",",
             "options": "grp:alt_shift_toggle", "active_layout_index": 1, "main": False},
        ]}
        with mock.patch.object(hyprland, "running", return_value=True), \
                mock.patch.object(hyprland, "query", return_value=devices):
            layout = keymap.active_layout()
        self.assertEqual((layout.layouts, layout.index), (["gb", "de"], 1))
        self.assertIsNotNone(layout.keymap)
        self.assertEqual(layout.keymap.code_for("z", layout.index), 21)


class FocusTests(unittest.TestCase):
    def test_reports_approved_apps_matching_the_active_window(self) -> None:
        chrome = app("linux.google-chrome", "google-chrome.desktop", "Google Chrome", ("/usr/bin/google-chrome-stable",))
        spotify = app("linux.spotify", "spotify.desktop", "Spotify", ("spotify",), "spotify")
        targets = [(entry.id, shortcuts.app_targets(entry)) for entry in (chrome, spotify)]
        with mock.patch.object(hyprland, "active_window_classes", return_value={"google-chrome"}):
            self.assertEqual(shortcuts.focused_app_ids(targets), ["linux.google-chrome"])
        for answer in (None, set(), {"kitty"}):
            with mock.patch.object(hyprland, "active_window_classes", return_value=answer):
                self.assertEqual(shortcuts.focused_app_ids(targets), [])
        self.assertTrue(valid("focus.changed", actionId="linux.google-chrome", actionIds=["linux.google-chrome"]))

    def test_presets_have_no_double_spaces(self) -> None:
        for template in shortcuts.PresetCatalogue().templates:
            for preset in template.presets:
                self.assertNotIn("  ", preset.label, (template.name, preset.id))


CLIENTS = json.dumps([
    {"address": "0x5a1", "class": "kitty", "initialClass": "kitty", "focusHistoryID": 0},
    {"address": "0x5b2", "class": "obsidian", "initialClass": "obsidian", "focusHistoryID": 3},
    {"address": "0x5c3", "class": "obsidian", "initialClass": "obsidian", "focusHistoryID": 1},
])
OBSIDIAN = app("linux.obsidian", "obsidian.desktop", "Obsidian", ("obsidian",), "obsidian")
NO_WINDOW = app("linux.gimp", "gimp.desktop", "GIMP", ("gimp",), "gimp")


class WindowCloseTests(unittest.TestCase):
    """window.close.<app id>: a fake hyprctl; no real window is touched."""

    def setUp(self) -> None:
        from espdesktop_companion.actions import ActionService
        from espdesktop_companion.config import Config
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        config = Config(path=Path(folder.name) / "config.json")
        config.approved_apps = {OBSIDIAN.id, NO_WINDOW.id}
        self.catalogue = catalogue.Catalogue(config)
        self.catalogue.apps = [OBSIDIAN, NO_WINDOW, app("linux.kitty", "kitty.desktop", "kitty", ("kitty",))]
        self.catalogue.launch = mock.Mock(side_effect=AssertionError("a close must never launch"))
        activator = mock.Mock()
        activator.activate.side_effect = AssertionError("a close must never focus")
        self.service = ActionService(config, self.catalogue, activator=activator)

    def close(self, app_id: str, locked: bool = False) -> tuple[str, str]:
        return self.service.invoke({"kind": "action", "requestId": "r1", "actionId": "window.close." + app_id},
                                   locked=locked)

    def dispatched(self, tools: FakeTools) -> list[tuple[str, ...]]:
        return [call for call in tools.calls if call[1:2] == ("dispatch",)]

    def test_closes_the_apps_most_recently_focused_window(self) -> None:
        tools = FakeTools(hyprctl={("clients", "-j"): CLIENTS, ("dispatch",): "ok"})
        tools.patch(self, hyprland_session=True)
        self.assertEqual(self.close(OBSIDIAN.id)[0], "performed")
        self.assertEqual(self.dispatched(tools),
                         [("hyprctl", "dispatch", 'hl.dsp.window.close({ window = "address:0x5c3" })')])

    def test_app_without_a_window_is_not_found(self) -> None:
        tools = FakeTools(hyprctl={("clients", "-j"): CLIENTS})
        tools.patch(self, hyprland_session=True)
        self.assertEqual(self.close(NO_WINDOW.id)[0], "not_found")
        self.assertEqual(self.dispatched(tools), [])  # never the active window instead

    def test_unknown_or_unapproved_apps_are_not_allowed(self) -> None:
        tools = FakeTools()
        tools.patch(self, hyprland_session=True)
        for app_id in ("linux.kitty", "linux.nothing", "", "window.close.linux.obsidian"):
            with self.subTest(app_id):
                self.assertEqual(self.close(app_id)[0], "not_allowed")
        self.assertEqual(tools.calls, [])

    def test_locked_or_not_hyprland_is_not_allowed(self) -> None:
        tools = FakeTools()
        tools.patch(self, hyprland_session=True)
        self.assertEqual(self.close(OBSIDIAN.id, locked=True)[0], "not_allowed")
        tools.patch(self, hyprland_session=False)
        self.assertEqual(self.close(OBSIDIAN.id), ("not_allowed", "Closing windows works only on Hyprland."))
        self.assertEqual(tools.calls, [])

    def test_hyprland_failures(self) -> None:
        tools = FakeTools(hyprctl={("clients", "-j"): completed(["hyprctl"], "", 1)})
        tools.patch(self, hyprland_session=True)
        self.assertEqual(self.close(OBSIDIAN.id)[0], "failed")
        tools.hyprctl_answers.update({("clients", "-j"): CLIENTS, ("dispatch",): "window not found"})
        self.assertEqual(self.close(OBSIDIAN.id)[0], "failed")

    def test_odd_addresses_never_reach_lua(self) -> None:
        clients = json.dumps([{"address": '0x1" }) hl.dsp.exit() --', "class": "obsidian", "focusHistoryID": 0}])
        tools = FakeTools(hyprctl={("clients", "-j"): clients})
        tools.patch(self, hyprland_session=True)
        self.assertEqual(self.close(OBSIDIAN.id)[0], "not_found")
        self.assertFalse(hyprland.close_window_at("address:0x1"))
        self.assertEqual(self.dispatched(tools), [])

    def test_focus_uses_the_same_matching(self) -> None:
        tools = FakeTools(hyprctl={("clients", "-j"): CLIENTS, ("dispatch",): "ok"})
        tools.patch(self, hyprland_session=True)
        self.assertTrue(hyprland.HyprlandActivator().activate(OBSIDIAN))
        self.assertFalse(hyprland.HyprlandActivator().activate(NO_WINDOW))
        self.assertEqual(self.dispatched(tools),
                         [("hyprctl", "dispatch", 'hl.dsp.focus({ window = "address:0x5c3" })')])

    def test_capability_only_on_hyprland(self) -> None:
        tools = FakeTools()
        tools.patch(self, hyprland_session=True)
        values = capabilities_for(24, True)
        self.assertIn("window_close", values)
        self.assertTrue(valid("capabilities", values=values))
        tools.patch(self, hyprland_session=False)
        self.assertNotIn("window_close", capabilities_for(24, True))
        self.assertNotIn("window_close", capabilities_for(24, True, window_close=False))
        self.assertIn("window_close", capabilities_for(22, False, window_close=True))

    def test_names_match_the_contract(self) -> None:
        from espdesktop_companion import actions, client
        contract = Path(__file__).resolve().parents[2] / "product" / "v2" / "companion_capabilities.json"
        if not contract.is_file():
            self.skipTest("no contract checkout")
        protocol = json.loads(contract.read_text(encoding="utf-8"))["protocol"]
        if "windowCloseCapability" not in protocol:
            self.skipTest("this contract has no window close yet")
        self.assertEqual(protocol["windowCloseCapability"], client.WINDOW_CLOSE_CAPABILITY)
        self.assertEqual(protocol["windowCloseActionPrefix"], actions.WINDOW_CLOSE_PREFIX)


class ClientSafetyTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        from PyQt6.QtGui import QGuiApplication
        cls.qt = QGuiApplication.instance() or QGuiApplication([])

    def setUp(self) -> None:
        from espdesktop_companion import client as client_module
        from espdesktop_companion.config import Config
        self.client_module = client_module
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        config = Config(path=Path(folder.name) / "config.json")  # never the user's real config
        config.shortcuts_enabled = True
        self.client = client_module.CompanionClient(config)
        self.addCleanup(self.client.shutdown)
        self.client.state = "connected"
        self.client.capability_version = 24
        self.client._shortcuts_available = True
        self.sent: list[tuple[str, dict]] = []
        self.client._send = lambda fields, message_type, state: self.sent.append((message_type, fields)) or True

    def results(self) -> list[str]:
        return [fields["status"] for message_type, fields in self.sent if message_type == "action.result"]

    def press_and_slide(self) -> None:
        self.client._handle_action({"kind": "action", "requestId": "r1", "actionId": "shortcut.control+t"})
        self.client._handle_value_set({"requestId": "r2", "controlId": "media.output_volume", "value": 40})

    def wait_for_results(self, count: int) -> None:
        from PyQt6.QtCore import QCoreApplication
        deadline = time.monotonic() + 3
        while len(self.results()) < count and time.monotonic() < deadline:
            QCoreApplication.processEvents()
            time.sleep(0.01)

    def test_locked_user_service_session_refuses_shortcuts_and_volume(self) -> None:
        tools = FakeTools(loginctl={SHOW_HINT: "yes\n"})
        tools.patch(self, hyprland_session=False)
        with mock.patch.object(shortcuts, "perform", side_effect=AssertionError("must not replay")), \
                mock.patch.object(audio, "set_value", side_effect=AssertionError("must not change volume")):
            self.client._poll_lock(force=True)
            self.assertTrue(self.client.locked)
            self.assertIn(("session.lock", {"locked": True}), self.sent)
            self.press_and_slide()
        self.assertEqual(self.results(), ["not_allowed", "not_allowed"])

    def test_unknown_lock_state_blocks_shortcuts_and_volume(self) -> None:
        with mock.patch.object(self.client_module, "lock_state", return_value=None), \
                mock.patch.object(shortcuts, "perform", side_effect=AssertionError("must not replay")), \
                mock.patch.object(audio, "set_value", side_effect=AssertionError("must not change volume")):
            self.client._poll_lock(force=True)
            self.assertFalse(self.client.lock_known)
            self.assertIn(("session.lock", {"locked": False}), self.sent)
            self.press_and_slide()
        self.assertEqual(self.results(), ["not_allowed", "not_allowed"])

    def test_replays_use_the_serial_queue_and_recheck_the_lock(self) -> None:
        self.client.lock_known = True
        with mock.patch.object(shortcuts, "perform", return_value=("performed", "")) as perform:
            self.client._handle_action({"kind": "action", "requestId": "r1", "actionId": "shortcut.control+t"})
            self.wait_for_results(1)
        self.assertEqual(self.results(), ["performed"])
        still_allowed = perform.call_args.args[3]
        with mock.patch.object(self.client_module, "lock_state", return_value=False):
            self.assertTrue(still_allowed())
        with mock.patch.object(self.client_module, "lock_state", return_value=True):
            self.assertFalse(still_allowed())
        with mock.patch.object(self.client_module, "lock_state", return_value=None):
            self.assertFalse(still_allowed())

    def test_keyboard_queue_runs_one_job_at_a_time_in_order(self) -> None:
        events: list[tuple[str, str]] = []
        finished = threading.Event()

        def job(name: str):
            def work() -> None:
                events.append(("start", name))
                time.sleep(0.03)
                events.append(("end", name))
                if name == "c":
                    finished.set()
            return work

        for name in "abc":
            self.client.keyboard.run(job(name))
        self.assertTrue(finished.wait(3))
        self.assertEqual(events, [(edge, name) for name in "abc" for edge in ("start", "end")])

    def test_lock_card_runs_off_the_qt_thread_and_mirrors_the_lock(self) -> None:
        from espdesktop_companion import actions
        refuse = mock.Mock(side_effect=AssertionError("no real tool may run"))
        with mock.patch.object(actions, "lock_session", return_value=True) as lock, \
                mock.patch.object(session, "_run", refuse), mock.patch.object(hyprland, "_hyprctl", refuse), \
                mock.patch.object(self.client_module, "lock_state", return_value=True):
            self.client._handle_action({"kind": "action", "requestId": "r9",
                                        "actionId": actions.LOCK_ACTION_ID})
            self.wait_for_results(1)
        lock.assert_called_once()
        self.assertEqual(self.results(), ["performed"])
        self.assertIn(("session.lock", {"locked": True}), self.sent)

    def test_window_close_runs_off_the_qt_thread_without_focus_bookkeeping(self) -> None:
        from espdesktop_companion import actions
        self.client.lock_known = True
        self.client.locked = False
        calls: list[tuple[str, str]] = []

        def invoke(message: dict, locked: bool) -> tuple[str, str]:
            calls.append((message["actionId"], threading.current_thread().name))
            return "performed", "Closed a window."

        with mock.patch.object(self.client.actions, "invoke", side_effect=invoke), \
                mock.patch.object(shortcuts, "wait_for_active", side_effect=AssertionError("no focus wait")), \
                mock.patch.object(self.client.now_playing, "invoke_action", side_effect=AssertionError("not Spotify")):
            self.client._handle_action({"kind": "action", "requestId": "r5",
                                        "actionId": actions.WINDOW_CLOSE_PREFIX + "linux.obsidian"})
            self.wait_for_results(1)
        self.assertEqual(self.results(), ["performed"])
        self.assertEqual(calls[0][0], "window.close.linux.obsidian")
        self.assertNotEqual(calls[0][1], threading.main_thread().name)
        self.client.locked = True
        with mock.patch.object(self.client.actions, "invoke", side_effect=AssertionError("locked")):
            self.client._handle_action({"kind": "action", "requestId": "r6",
                                        "actionId": "window.close.linux.obsidian"})
        self.assertEqual(self.results(), ["performed", "not_allowed"])

    def test_ydotool_starting_later_is_advertised(self) -> None:
        self.client._shortcuts_available = False
        with mock.patch.object(shortcuts, "available", return_value=True):
            self.assertTrue(self.client._refresh_shortcuts_available())
            self.assertFalse(self.client._refresh_shortcuts_available())  # no change, no resend
        capabilities = [fields["values"] for message_type, fields in self.sent if message_type == "capabilities"]
        self.assertEqual(len(capabilities), 1)
        self.assertIn("keyboard_shortcuts", capabilities[0])

    def test_focus_is_sent_on_change_and_cleared_while_locked(self) -> None:
        self.client.lock_known = True
        self.client._publish_focus(["linux.google-chrome"])
        self.client._publish_focus(["linux.google-chrome"])
        self.client.locked = True
        self.client._publish_focus(["linux.google-chrome"])
        focus = [fields for message_type, fields in self.sent if message_type == "focus.changed"]
        self.assertEqual(focus, [{"actionId": "linux.google-chrome", "actionIds": ["linux.google-chrome"]},
                                 {"actionId": "", "actionIds": []}])

    def test_presets_are_offered_only_where_the_front_app_can_be_checked(self) -> None:
        with mock.patch.object(hyprland, "running", return_value=False):
            self.assertEqual(self.client._shortcut_apps(), [])


CpuTimes = namedtuple("scputimes", "user nice system idle iowait irq softirq steal guest guest_nice")


class MetricsFixTests(unittest.TestCase):
    def test_zfs_root_still_reports_the_system_disk(self) -> None:
        partitions = [
            Partition("zroot/ROOT/default", "/", "zfs"),
            Partition("zroot/home", "/home", "zfs"),
            Partition("/dev/nvme0n1p1", "/boot", "vfat"),
        ]
        devices = metrics.storage_devices(partitions, lambda mount: Usage(100, 60, 40), uuids={})
        self.assertEqual([(device["id"], device["label"]) for device in devices], [("startup", "System")])
        self.assertEqual(devices[0]["usagePercent"], 60.0)

    def test_root_missing_from_the_partition_list_still_reports_startup(self) -> None:
        devices = metrics.storage_devices([], lambda mount: Usage(100, 25, 75), uuids={})
        self.assertEqual([device["id"] for device in devices], ["startup"])

    def test_cpu_usage_does_not_depend_on_the_sampling_thread(self) -> None:
        if metrics.psutil is None:
            self.skipTest("psutil is not installed")
        samples = iter([CpuTimes(10, 0, 10, 80, 0, 0, 0, 0, 0, 0),
                        CpuTimes(40, 0, 20, 140, 0, 0, 0, 0, 0, 0),    # 40 busy of 100
                        CpuTimes(115, 0, 20, 165, 0, 0, 0, 0, 0, 0)])  # 75 busy of 100
        with mock.patch.object(metrics.psutil, "cpu_times", side_effect=lambda: next(samples)):
            sampler = metrics.MetricsSampler()
            results: list[float] = []
            for _ in range(2):  # each sample on a fresh thread, like the worker pool
                thread = threading.Thread(target=lambda: results.append(sampler._cpu_percent()))
                thread.start()
                thread.join()
        self.assertEqual(results, [40.0, 75.0])


class LaunchTests(unittest.TestCase):
    def test_apps_launch_in_their_own_scope(self) -> None:
        with mock.patch.object(catalogue, "_scope_runner", return_value="/usr/bin/systemd-run"):
            argv = catalogue.detached_argv(["kitty", "--single-instance"], "My App@1")
        self.assertEqual(argv[:5], ["/usr/bin/systemd-run", "--user", "--scope", "--quiet", "--collect"])
        self.assertRegex(argv[5], r"^--unit=app-espdesktop-My_App_1-[0-9a-f]{8}\.scope$")
        self.assertEqual(argv[6:], ["--", "kitty", "--single-instance"])

    def test_without_systemd_the_app_starts_directly(self) -> None:
        with mock.patch.object(catalogue, "_scope_runner", return_value=None):
            self.assertEqual(catalogue.detached_argv(["kitty"], "kitty"), ["kitty"])


class AudioWriteTests(unittest.TestCase):
    def test_default_devices_are_set_with_pactl(self) -> None:
        calls: list[list[str]] = []

        def fake_run(argv, timeout=2.0):
            calls.append(argv)
            return completed(argv)

        snapshot = AudioTests().snapshot()
        with mock.patch.object(audio, "_run", side_effect=fake_run):
            self.assertTrue(audio.set_value("media.output_volume", 40, snapshot))
            self.assertTrue(audio.set_value("media.input_mute", 100, snapshot))
        self.assertEqual(calls, [
            ["pactl", "set-sink-volume", "@DEFAULT_SINK@", "40%"],
            ["pactl", "set-sink-mute", "@DEFAULT_SINK@", "0"],
            ["pactl", "set-source-mute", "@DEFAULT_SOURCE@", "1"],
        ])


if __name__ == "__main__":
    unittest.main()
