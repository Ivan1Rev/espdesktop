"""CompanionClient wiring of the Spotify pop-up: feature gating, lock bypass, panel routing,
the shared binary slot and the ProtocolError guard. No real port, token, Spotify or display."""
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

from espdesktop_companion import hyprland, shortcuts  # noqa: E402
from espdesktop_companion.now_playing import Artwork, BinaryTransferSlot  # noqa: E402

ICON = BinaryTransferSlot.ICON
ARTWORK = BinaryTransferSlot.ARTWORK
PANEL_TYPES = ("now_playing", "artwork.begin", "artwork.end", "artwork.abort")


class FakeConnection:
    def __init__(self) -> None:
        self.frames: list[bytes] = []
        self.texts: list[str] = []

    def send_binary(self, data: bytes) -> None:
        self.frames.append(bytes(data))

    def send_text(self, text: str) -> None:
        self.texts.append(text)

    def close(self) -> None:
        pass

    def join(self, timeout: float = 0) -> None:
        pass


class SpotifyWiringTests(unittest.TestCase):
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
        self.folder = Path(folder.name)
        config = Config(path=self.folder / "config.json")
        self.client = client_module.CompanionClient(config)
        self.addCleanup(self.client.shutdown)
        self.client.state = "connected"
        self.client.capability_version = 24
        self.client.connection = FakeConnection()
        self.sent: list[tuple[str, dict]] = []
        self.client._send = lambda fields, message_type, state: self.sent.append((message_type, fields)) or True

    # -- helpers --------------------------------------------------------------------

    def pump(self, seconds: float = 0.1) -> None:
        from PyQt6.QtCore import QCoreApplication
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            QCoreApplication.processEvents()
            time.sleep(0.005)

    def types(self) -> list[str]:
        return [message_type for message_type, _fields in self.sent]

    def results(self) -> list[str]:
        return [fields["status"] for message_type, fields in self.sent if message_type == "action.result"]

    def panel(self, message_type: str, **fields: object) -> None:
        self.client._on_text(json.dumps(self.client.protocol.message(message_type, **fields)))

    def enable_popup(self) -> None:
        self.client._start_now_playing({"type": "auth.accepted", "features": ["now_playing_popup"]})
        self.assertTrue(self.client.now_playing.enabled)

    def start_artwork(self, generation: int = 7, size: int = 30000) -> None:
        art = Artwork(jpeg=b"\xff\xd8" + b"a" * size, sha256="ab" * 32, side=220)
        self.client.now_playing.artwork.after_now_playing(generation, art, True)

    def queue_icon(self, app_id: str = "firefox") -> None:
        self.client._icon_queue.append((app_id, b"p" * 100, "cd" * 32))

    # -- feature gating ---------------------------------------------------------------

    def test_construction_does_not_listen_or_create_the_token(self) -> None:
        self.assertFalse(self.client.spotify.is_listening())
        self.assertFalse(self.client._spotify_started)

    def test_stock_panel_gets_no_now_playing_or_artwork(self) -> None:
        stock = {"type": "auth.accepted", "capabilityVersion": 24}
        with mock.patch.object(self.client_module, "lock_state", return_value=False), \
                mock.patch.object(self.client_module, "timezone_identifier", return_value="Europe/London"), \
                mock.patch.object(hyprland, "running", return_value=False), \
                mock.patch.object(shortcuts, "available", return_value=False):
            self.client.state = "authenticating"
            self.client._authenticated(stock)
            self.pump(0.2)
            self.start_artwork()  # even a stray art transfer must not reach a stock panel
            self.pump(0.05)
        self.assertEqual(self.client.state, "connected")
        self.assertFalse(self.client.now_playing.enabled)
        self.assertFalse(any(t in PANEL_TYPES for t in self.types()), self.types())
        self.assertEqual(self.client.connection.frames, [])
        self.assertFalse(self.client._send_now_playing_message("now_playing", {}))
        self.assertFalse(self.client._send_artwork_frame(b"ARTW"))

    def test_unknown_features_stay_off(self) -> None:
        self.client._start_now_playing({"type": "auth.accepted", "features": ["something_else"]})
        self.assertFalse(self.client.now_playing.enabled)
        self.client._start_now_playing({"type": "auth.accepted", "features": "now_playing_popup"})
        self.assertFalse(self.client.now_playing.enabled)

    def test_popup_panel_gets_now_playing_and_artwork_side(self) -> None:
        self.client._start_now_playing({"type": "auth.accepted", "features": ["now_playing_popup"],
                                        "artworkSide": 180})
        self.pump(0.1)
        self.assertEqual(self.client.now_playing.artwork_side, 180)
        self.assertIn("now_playing", self.types())

    def test_disconnect_ends_the_popup_session(self) -> None:
        self.enable_popup()
        self.client.config.pairing = object()  # only "is not None" is read on close
        with mock.patch.object(self.client, "_schedule_reconnect"):
            self.client._intentional = False
            self.client._on_close()
        self.assertFalse(self.client.now_playing.enabled)
        self.assertIsNone(self.client.binary_slot.owner)

    # -- spotify.* actions --------------------------------------------------------------

    def test_spotify_actions_work_while_locked(self) -> None:
        self.client.locked = True
        self.client.lock_known = True
        calls: list[str] = []

        def transport(action: str, done) -> None:
            calls.append(action)
            done("performed", "")

        with mock.patch.object(self.client.spotify, "transport", side_effect=transport):
            self.client._handle_action({"kind": "action", "requestId": "r1", "actionId": "spotify.play_pause"})
            self.client._handle_action({"kind": "action", "requestId": "r2", "actionId": "spotify.next"})
            self.client._handle_action({"kind": "action", "requestId": "r3", "actionId": "shortcut.control+t"})
        self.assertEqual(calls, ["play_pause", "next"])
        self.assertEqual(self.results(), ["performed", "performed", "not_allowed"])

    def test_seek_works_while_locked_and_stale_seeks_are_answered(self) -> None:
        self.client.locked = True
        self.client.lock_known = True
        calls: list[tuple[int, int]] = []

        def seek(generation: int, position_ms: int, done) -> None:
            calls.append((generation, position_ms))
            done("performed", "")

        with mock.patch.object(self.client.now_playing, "_seek", side_effect=seek):
            self.client._handle_action({"kind": "action", "requestId": "r1", "actionId": "spotify.seek.3.150000"})
        self.assertEqual(calls, [(3, 150000)])
        # Nothing is playing in this test: a real seek is refused, not dropped.
        self.client._handle_action({"kind": "action", "requestId": "r2", "actionId": "spotify.seek.99.1000"})
        self.assertEqual(self.results(), ["performed", "not_found"])

    def test_unknown_spotify_action_and_stale_like_are_answered(self) -> None:
        self.client._handle_action({"kind": "action", "requestId": "r1", "actionId": "spotify.nope"})
        self.client._handle_action({"kind": "action", "requestId": "r2", "actionId": "spotify.like.99"})
        self.assertEqual(self.results(), ["not_allowed", "not_found"])

    def test_a_crashing_spotify_action_still_answers(self) -> None:
        with mock.patch.object(self.client.now_playing, "invoke_action", side_effect=RuntimeError("boom")):
            self.client._handle_action({"kind": "action", "requestId": "r1", "actionId": "spotify.next"})
        self.assertEqual(self.results(), ["failed"])

    # -- panel message routing -------------------------------------------------------

    def test_artwork_ack_abort_request_reach_the_artwork_sender(self) -> None:
        self.enable_popup()
        artwork = self.client.now_playing.artwork
        with mock.patch.object(artwork, "on_ack") as on_ack, \
                mock.patch.object(artwork, "on_abort") as on_abort, \
                mock.patch.object(self.client.now_playing, "_schedule") as schedule, \
                mock.patch.object(self.client, "_icon_ack") as icon_ack, \
                mock.patch.object(self.client, "_icon_abort") as icon_abort:
            generation = self.client.now_playing.generation
            self.panel("artwork.ack", generation=3, nextOffset=0)
            self.panel("artwork.abort", generation=3)
            self.panel("artwork.request", generation=generation)
        on_ack.assert_called_once_with(3, 0)
        on_abort.assert_called_once_with(3)
        schedule.assert_called_with(force_artwork=True)
        icon_ack.assert_not_called()
        icon_abort.assert_not_called()

    def test_artwork_messages_are_ignored_for_a_stock_panel(self) -> None:
        artwork = self.client.now_playing.artwork
        with mock.patch.object(artwork, "on_ack") as on_ack:
            self.panel("artwork.ack", generation=3, nextOffset=0)
        on_ack.assert_not_called()

    # -- shared binary slot ---------------------------------------------------------------

    def test_icon_preempts_artwork_and_artwork_resumes_after(self) -> None:
        self.enable_popup()
        self.sent.clear()
        self.start_artwork(7)
        self.assertEqual(self.client.binary_slot.owner, ARTWORK)
        self.assertEqual(self.types(), ["artwork.begin"])
        self.queue_icon()
        self.client._next_icon()
        self.assertEqual(self.types(), ["artwork.begin", "artwork.abort", "app_icon.begin"])
        self.assertEqual(self.client.binary_slot.owner, ICON)
        self.assertEqual(self.client.now_playing.artwork.deferred_generation, 7)
        # The panel acks the icon through to its end; the slot then goes back to the art.
        transfer = self.client._icon_transfer
        self.client._icon_ack({"generation": transfer["generation"], "nextOffset": 0})
        self.assertIsNone(self.client._icon_transfer)
        self.assertEqual(self.types()[-2:], ["app_icon.end", "artwork.begin"])
        self.assertEqual(self.client.binary_slot.owner, ARTWORK)
        self.assertTrue(self.client.connection.frames[0].startswith(b"ICON"))

    def test_artwork_waits_while_an_icon_is_in_flight(self) -> None:
        self.enable_popup()
        self.queue_icon()
        self.client._next_icon()
        self.sent.clear()
        self.start_artwork(8)
        self.assertEqual(self.types(), [])  # deferred, nothing interleaved
        self.assertEqual(self.client.binary_slot.owner, ICON)
        transfer = self.client._icon_transfer
        self.client._icon_abort({"appId": transfer["app_id"], "generation": transfer["generation"]})
        self.assertEqual(self.types(), ["artwork.begin"])
        self.assertEqual(self.client.binary_slot.owner, ARTWORK)
        self.panel("artwork.ack", generation=8, nextOffset=0)
        self.assertTrue(self.client.connection.frames[-1].startswith(b"ARTW"))

    def test_icon_timeout_and_lock_release_the_slot(self) -> None:
        self.queue_icon()
        self.client._next_icon()
        self.assertEqual(self.client.binary_slot.owner, ICON)
        self.client._icon_timeout()
        self.assertIsNone(self.client.binary_slot.owner)
        self.queue_icon("other")
        self.client._next_icon()
        with mock.patch.object(self.client_module, "lock_state", return_value=True):
            self.client._poll_lock()
        self.assertIsNone(self.client._icon_transfer)
        self.assertIsNone(self.client.binary_slot.owner)

    def test_stock_icon_transfer_is_unchanged(self) -> None:
        self.queue_icon()
        self.client._next_icon()
        transfer = self.client._icon_transfer
        self.client._icon_ack({"generation": transfer["generation"], "nextOffset": 0})
        self.assertEqual(self.types(), ["app_icon.begin", "app_icon.end"])
        self.assertEqual(len(self.client.connection.frames), 1)
        self.assertIsNone(self.client.binary_slot.owner)

    # -- ProtocolError guard ------------------------------------------------------------

    def test_send_never_raises_for_an_unknown_message_type(self) -> None:
        real_send = type(self.client)._send
        self.assertFalse(real_send(self.client, {}, "no.such.message", "connected"))

    def test_now_playing_sender_swallows_errors(self) -> None:
        self.enable_popup()
        self.client._send = mock.Mock(side_effect=RuntimeError("boom"))
        self.assertFalse(self.client._send_now_playing_message("now_playing", {}))
        self.client.connection.send_binary = mock.Mock(side_effect=RuntimeError("closed"))
        self.assertFalse(self.client._send_artwork_frame(b"ARTW"))

    # -- lifetime ---------------------------------------------------------------------------

    def test_start_and_shutdown_open_and_close_the_local_link(self) -> None:
        token = self.folder / "spotify-token"
        with mock.patch.object(self.client.spotify, "token_file", token), \
                mock.patch.object(self.client.spotify, "start", wraps=self.client.spotify.start) as start, \
                mock.patch.object(self.client.spotify.server, "listen", return_value=True), \
                mock.patch.object(self.client.spotify, "stop") as stop:
            self.client.config.pairing = None
            self.client.start()
            self.client.start()  # idempotent
            start.assert_called_once()
            self.assertEqual(token.stat().st_mode & 0o777, 0o600)
            self.client.shutdown()
            stop.assert_called_once()

    def test_a_failing_bridge_start_does_not_stop_the_companion(self) -> None:
        with mock.patch.object(self.client.spotify, "start", side_effect=RuntimeError("busy")), \
                mock.patch.object(self.client, "connect_saved") as connect:
            self.client.config.pairing = object()
            self.client.start()
        connect.assert_called_once()


if __name__ == "__main__":
    unittest.main()
