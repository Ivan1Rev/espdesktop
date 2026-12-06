"""Spicetify link: token file, strict message parsing, hello auth, commands and fallback."""
from __future__ import annotations

import json
import os
import shutil
import stat
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import spotify_support as support

from espdesktop_companion import spotify_bridge  # noqa: E402
from espdesktop_companion.local_ws import CLOSE_GOING_AWAY, CLOSE_POLICY_VIOLATION, LocalWebSocketServer  # noqa: E402
from espdesktop_companion.spotify_bridge import (  # noqa: E402
    CLOSE_UNAUTHORIZED,
    MessageError,
    SpotifyBridge,
    SpotifyQueue,
    SpotifyState,
    command_status,
    decode_message,
    load_or_create_token,
    parse_hello,
    parse_queue,
    parse_result,
    parse_state,
    read_token,
)


def mode(path: Path) -> int:
    return stat.S_IMODE(os.stat(path).st_mode)


class TokenTests(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / "config" / "spotify-token"

    def test_created_private_on_first_use_and_stable(self) -> None:
        token = load_or_create_token(self.path)
        self.assertRegex(token, r"^[0-9a-f]{64}$")
        self.assertEqual(mode(self.path), 0o600)
        self.assertEqual(mode(self.path.parent), 0o700)
        self.assertEqual(self.path.read_text(), token + "\n")
        self.assertEqual(load_or_create_token(self.path), token)
        self.assertEqual(read_token(self.path), token)
        self.assertEqual(os.listdir(self.path.parent), ["spotify-token"])  # no temporary files left

    def test_loose_permissions_are_tightened(self) -> None:
        token = load_or_create_token(self.path)
        os.chmod(self.path, 0o644)
        self.assertEqual(load_or_create_token(self.path), token)
        self.assertEqual(mode(self.path), 0o600)

    def test_corrupt_or_missing_token(self) -> None:
        self.assertIsNone(read_token(self.path))
        self.path.parent.mkdir(parents=True)
        for content in ("", "abc", "G" * 64, "A" * 64, "a" * 63, "é" * 64):
            with self.subTest(content=content):
                self.path.write_text(content, encoding="utf-8")
                self.assertIsNone(read_token(self.path))
        token = load_or_create_token(self.path)
        self.assertRegex(token, r"^[0-9a-f]{64}$")
        self.assertEqual(read_token(self.path), token)

    def test_concurrent_creation_keeps_the_first_token(self) -> None:
        winner = "b" * 64

        def link(source, target):
            Path(target).write_text(winner + "\n")
            raise FileExistsError(target)

        with mock.patch("os.link", side_effect=link):
            self.assertEqual(load_or_create_token(self.path), winner)
        self.assertEqual(read_token(self.path), winner)


class ParsingTests(unittest.TestCase):
    def state(self, **overrides) -> SpotifyState:
        return parse_state(support.state_message(**overrides), 1_700_000_000_500.0, 42.0)

    def test_decode_message_is_strict(self) -> None:
        self.assertEqual(decode_message('{"type":"state"}'), {"type": "state"})
        for text in ('{"type":"a","type":"b"}', '{"type":"state","n":NaN}', '{"type":"x","n":-Infinity}',
                     "[1]", '"hello"', "{}", '{"type":5}', "not json", "[" * 100000 + "]" * 100000,
                     '{"type":"x","n":' + "9" * 5000 + "}", ""):
            with self.subTest(text=text[:40]):
                with self.assertRaises(MessageError):
                    decode_message(text)

    def test_valid_state(self) -> None:
        state = self.state(liked=None, imageUrl=None)
        self.assertEqual(state.uri, "spotify:track:aaaaaaaaaaaaaaaaaaaaaa")
        self.assertEqual((state.title, state.artist, state.album), ("Song A", "Artist A", "Album A"))
        self.assertEqual((state.duration_ms, state.position_ms), (200000.0, 1000.0))
        self.assertTrue(state.is_playing)
        self.assertIsNone(state.liked)
        self.assertIsNone(state.image_url)
        self.assertEqual(state.sampled_at_ms, 1_700_000_000_000)
        self.assertEqual((state.received_wall_ms, state.received), (1_700_000_000_500.0, 42.0))

    def test_state_normalisation(self) -> None:
        self.assertEqual(self.state(uri="").uri, "")
        self.assertEqual(self.state(uri=None).uri, "")
        self.assertEqual(self.state(mediaType="podcast-chapter").media_type, "unknown")
        self.assertEqual(self.state(mediaType="episode").media_type, "episode")
        self.assertEqual(self.state(durationMs=10**12).duration_ms, 86_400_000)
        self.assertEqual(self.state(title="a\x00b\nc‮").title, "a b c‮")
        self.assertEqual(self.state(title="x\ud800y").title, "x�y")
        self.assertEqual(self.state(uri="spotify:local:Artist:Album:T%C3%ADtulo:210", isLocal=True).is_local, True)

    def test_state_rejections(self) -> None:
        cases = {
            "http uri": {"uri": "https://open.spotify.com/track/x"},
            "uri with space": {"uri": "spotify:track:a b"},
            "uri too long": {"uri": "spotify:track:" + "a" * 1100},
            "uri type": {"uri": 5},
            "playing as number": {"isPlaying": 1},
            "local missing": {"isLocal": None},
            "liked as string": {"liked": "yes"},
            "duration string": {"durationMs": "200000"},
            "duration bool": {"durationMs": True},
            "negative position": {"positionMs": -1},
            "huge number": {"positionMs": 1e400},
            "ts string": {"ts": "now"},
            "title too long": {"title": "x" * 5000},
            "title bytes too long": {"title": "€" * 1500},
            "title type": {"title": ["x"]},
            "image type": {"imageUrl": 7},
            "media type type": {"mediaType": 3},
        }
        for name, change in cases.items():
            with self.subTest(name):
                with self.assertRaises(MessageError):
                    self.state(**change)
        for field in ("uri", "title", "artist", "album", "durationMs", "positionMs", "isPlaying", "liked",
                      "imageUrl", "mediaType", "isLocal", "ts"):
            with self.subTest(missing=field):
                message = support.state_message()
                del message[field]
                with self.assertRaises(MessageError):
                    parse_state(message, 0.0, 0.0)

    def test_queue(self) -> None:
        queue = parse_queue(support.queue_message(3))
        self.assertEqual(queue.uri, "spotify:track:aaaaaaaaaaaaaaaaaaaaaa")
        self.assertEqual([item.title for item in queue.items], ["Song 0", "Song 1", "Song 2"])
        self.assertEqual(queue.items[1].uid, "uid-1")
        self.assertEqual(queue.total, 3)
        self.assertEqual(parse_queue(support.queue_message(2, total=1)).total, 2)
        self.assertEqual(parse_queue(support.queue_message(2, total=10**9)).total, 100000)
        message = support.queue_message(1)
        message["items"][0]["uid"] = None
        message["items"][0]["durationMs"] = None
        item = parse_queue(message).items[0]
        self.assertEqual((item.uid, item.duration_ms), ("", None))
        self.assertEqual(parse_queue(support.queue_message(0, uri=None)).items, ())

    def test_queue_rejections(self) -> None:
        bad_items = [
            {"title": "no uri", "uid": "u", "artist": "a", "uri": None},
            {"uri": "spotify:track:x", "uid": "u", "artist": "a"},
            {"uri": "spotify:track:x", "uid": "ü", "title": "t", "artist": "a"},
            {"uri": "spotify:track:x", "uid": "u", "title": "t", "artist": "a", "durationMs": -5},
            "not an object",
        ]
        for item in bad_items:
            with self.subTest(item=item):
                with self.assertRaises(MessageError):
                    parse_queue(support.queue_message(0, items=[item]))
        for change in ({"items": "x"}, {"total": True}, {"total": -1}, {"total": 1.5}):
            with self.subTest(change=change):
                with self.assertRaises(MessageError):
                    parse_queue(support.queue_message(1, **change))
        with self.assertRaises(MessageError):
            parse_queue(support.queue_message(11))

    def test_result_and_hello(self) -> None:
        self.assertEqual(parse_result({"type": "result", "id": 3, "ok": True}), (3, True, ""))
        self.assertEqual(parse_result({"type": "result", "id": 3, "ok": False, "error": "stale_uri"}),
                         (3, False, "stale_uri"))
        for message in ({"type": "result", "id": 0, "ok": True}, {"type": "result", "id": True, "ok": True},
                        {"type": "result", "id": 1}, {"type": "result", "id": 1, "ok": 1},
                        {"type": "result", "id": 1, "ok": False, "error": "x" * 600}):
            with self.subTest(message=message):
                with self.assertRaises(MessageError):
                    parse_result(message)
        hello = parse_hello({"type": "hello", "token": "ab", "version": 1, "spotifyVersion": "1.3.4"})
        self.assertEqual((hello.token, hello.version, hello.spotify_version), ("ab", 1, "1.3.4"))
        for message in ({"type": "state"}, {"type": "hello", "version": 1}, {"type": "hello", "token": "é", "version": 1},
                        {"type": "hello", "token": "a b", "version": 1}, {"type": "hello", "token": "ab", "version": "1"},
                        {"type": "hello", "token": "x" * 300, "version": 1}):
            with self.subTest(message=message):
                with self.assertRaises(MessageError):
                    parse_hello(message)

    def test_command_status(self) -> None:
        self.assertEqual(command_status(True, "", "next")[0], "performed")
        self.assertEqual(command_status(False, "stale_uri", "like")[0], "not_found")
        self.assertEqual(command_status(False, "premium_required", "play_queue_item")[0], "not_allowed")
        self.assertEqual(command_status(False, "timeout", "next")[0], "failed")
        self.assertEqual(command_status(False, "", "")[0], "failed")
        self.assertEqual(command_status(True, "", "seek"), ("performed", "Spotify: seek"))
        # What an extension answers to a command it does not know yet.
        self.assertEqual(command_status(False, "unknown_action", "seek")[0], "not_allowed")


class BridgeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.app = support.application()

    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.token_file = Path(self.directory.name) / "spotify-token"
        self.logs: list[str] = []
        self.clock = support.FakeClock()
        self.bridge = self.make_bridge()
        self.states: list[object] = []
        self.queues: list[object] = []
        self.connections: list[bool] = []
        self.bridge.stateChanged.connect(self.states.append)
        self.bridge.queueChanged.connect(self.queues.append)
        self.bridge.connectionChanged.connect(self.connections.append)
        self.assertTrue(self.bridge.start())
        self.token = read_token(self.token_file)
        self.clients: list[support.RawClient] = []

    def tearDown(self) -> None:
        for client in self.clients:
            client.close()
        self.bridge.stop()
        support.spin(0.02)
        self.bridge.deleteLater()

    def make_bridge(self, **kwargs) -> SpotifyBridge:
        server = LocalWebSocketServer(port=0, logger=self.logs.append, close_timeout_ms=300)
        options = dict(server=server, hello_timeout_ms=300, command_timeout_ms=300, unavailable_grace_ms=150,
                       logger=self.logs.append, wall_ms=self.clock.wall_ms, monotonic=self.clock.monotonic)
        options.update(kwargs)
        return SpotifyBridge(self.token_file, **options)

    def connect(self, token: str | None = None, version: object = 1) -> support.RawClient:
        client = support.RawClient(self.bridge.server.port)
        self.clients.append(client)
        self.assertEqual(client.handshake()[0], 101)
        client.send_json({"type": "hello", "token": token or self.token, "version": version,
                          "spotifyVersion": "1.3.4.258"})
        return client

    def authenticated(self) -> support.RawClient:
        client = self.connect()
        self.assertEqual(client.next_json(), {"type": "welcome", "version": 1})
        self.assertTrue(support.wait_until(self.bridge.is_connected))
        return client

    def test_token_created_by_start(self) -> None:
        self.assertRegex(self.token, r"^[0-9a-f]{64}$")
        self.assertEqual(mode(self.token_file), 0o600)

    def test_hello_welcome_state_and_queue(self) -> None:
        client = self.authenticated()
        self.assertEqual(self.connections, [True])
        self.assertEqual(self.bridge.spotify_version, "1.3.4.258")
        client.send_json(support.state_message(ts=self.clock.wall - 250))
        client.send_json(support.queue_message(2))
        self.assertTrue(support.wait_until(lambda: self.states and self.queues))
        state = self.states[0]
        self.assertIsInstance(state, SpotifyState)
        self.assertEqual(state.sampled_at_ms, self.clock.wall - 250)
        self.assertEqual(state.received, self.clock.now)
        self.assertIs(self.bridge.state, state)
        self.assertIsInstance(self.queues[0], SpotifyQueue)
        self.assertEqual(len(self.bridge.queue.items), 2)

    def test_wrong_token_closes_4001(self) -> None:
        client = self.connect(token="0" * 64)
        self.assertEqual(client.expect_close(), CLOSE_UNAUTHORIZED)
        self.assertFalse(self.bridge.is_connected())
        self.assertEqual(self.connections, [])
        self.assertTrue(any("wrong token" in line for line in self.logs))

    def test_wrong_version_closes_4001(self) -> None:
        self.assertEqual(self.connect(version=2).expect_close(), CLOSE_UNAUTHORIZED)

    def test_first_message_must_be_hello(self) -> None:
        for payload in (json.dumps(support.state_message()), "not json", json.dumps({"type": "hello"})):
            with self.subTest(payload=payload[:30]):
                client = support.RawClient(self.bridge.server.port)
                self.clients.append(client)
                self.assertEqual(client.handshake()[0], 101)
                client.send_text(payload)
                self.assertEqual(client.expect_close(), CLOSE_UNAUTHORIZED)
                client.close()
                self.assertTrue(support.wait_until(lambda: self.bridge.server.connection_count() == 0))
        self.assertEqual(self.states, [])

    def test_hello_deadline(self) -> None:
        client = support.RawClient(self.bridge.server.port)
        self.clients.append(client)
        self.assertEqual(client.handshake()[0], 101)
        self.assertEqual(client.expect_close(timeout=2.0), CLOSE_UNAUTHORIZED)  # hello_timeout_ms is 300

    def test_reinstalled_token_is_used_without_restart(self) -> None:
        new_token = "c" * 64
        self.token_file.write_text(new_token + "\n")
        self.assertEqual(self.connect(token=self.token).expect_close(), CLOSE_UNAUTHORIZED)
        client = self.connect(token=new_token)
        self.assertEqual(client.next_json(), {"type": "welcome", "version": 1})

    def test_commands_results_and_timeouts(self) -> None:
        client = self.authenticated()
        results: list[tuple[bool, str]] = []
        command_id = self.bridge.send_command("next", lambda ok, error: results.append((ok, error)))
        self.assertEqual(client.next_json(), {"type": "command", "id": command_id, "action": "next"})
        client.send_json({"type": "result", "id": command_id, "ok": True})
        self.assertTrue(support.wait_until(lambda: results))
        self.assertEqual(results, [(True, "")])

        like_id = self.bridge.send_command("like", lambda ok, error: results.append((ok, error)),
                                           uri="spotify:track:bbbbbbbbbbbbbbbbbbbbbb")
        self.assertEqual(client.next_json(), {"type": "command", "id": like_id, "action": "like",
                                              "uri": "spotify:track:bbbbbbbbbbbbbbbbbbbbbb"})
        client.send_json({"type": "result", "id": like_id, "ok": False, "error": "stale_uri"})
        self.assertTrue(support.wait_until(lambda: len(results) == 2))
        self.assertEqual(results[1], (False, "stale_uri"))

        queue_id = self.bridge.send_command("play_queue_item", lambda ok, error: results.append((ok, error)),
                                            item_uri="spotify:track:cccccccccccccccccccccc", uid="uid-3", index=3)
        self.assertEqual(client.next_json(), {"type": "command", "id": queue_id, "action": "play_queue_item",
                                              "itemUri": "spotify:track:cccccccccccccccccccccc", "uid": "uid-3",
                                              "index": 3})
        self.assertTrue(support.wait_until(lambda: len(results) == 3, timeout=2.0))  # no answer: 300 ms timeout
        self.assertEqual(results[2], (False, "timeout"))
        # A late answer for the timed-out command is ignored.
        client.send_json({"type": "result", "id": queue_id, "ok": True})
        support.spin(0.05)
        self.assertEqual(len(results), 3)

        seek_id = self.bridge.send_command("seek", lambda ok, error: results.append((ok, error)), position_ms=150000)
        self.assertEqual(client.next_json(), {"type": "command", "id": seek_id, "action": "seek",
                                              "positionMs": 150000})
        client.send_json({"type": "result", "id": seek_id, "ok": True})
        self.assertTrue(support.wait_until(lambda: len(results) == 4))
        self.assertEqual(results[3], (True, ""))
        start_id = self.bridge.send_command("seek", position_ms=0)
        self.assertEqual(client.next_json(), {"type": "command", "id": start_id, "action": "seek", "positionMs": 0})

    def test_invalid_commands_are_not_sent(self) -> None:
        self.authenticated()
        self.assertIsNone(self.bridge.send_command("like"))
        self.assertIsNone(self.bridge.send_command("like", uri="https://evil"))
        self.assertIsNone(self.bridge.send_command("play_queue_item", item_uri="spotify:track:x", index=-1))
        self.assertIsNone(self.bridge.send_command("play_queue_item", item_uri="spotify:track:x", index=True))
        self.assertIsNone(self.bridge.send_command("shell", uri="spotify:track:x"))
        for position in (None, -1, 1.5, "5", True, 86_400_001):
            with self.subTest(position=position):
                self.assertIsNone(self.bridge.send_command("seek", position_ms=position))

    def test_request_state(self) -> None:
        client = self.authenticated()
        self.assertTrue(self.bridge.request_state())
        self.assertEqual(client.next_json(), {"type": "request_state"})

    def test_disconnect_fails_pending_and_marks_unavailable_after_grace(self) -> None:
        client = self.authenticated()
        client.send_json(support.state_message())
        self.assertTrue(support.wait_until(lambda: self.states))
        results: list[tuple[bool, str]] = []
        self.bridge.send_command("play_pause", lambda ok, error: results.append((ok, error)))
        client.close()
        self.assertTrue(support.wait_until(lambda: results))
        self.assertEqual(results, [(False, "disconnected")])
        self.assertEqual(self.connections, [True, False])
        self.assertIsNotNone(self.bridge.state)  # still inside the grace period
        self.assertTrue(support.wait_until(lambda: self.states[-1] is None, timeout=2.0))
        self.assertIsNone(self.bridge.state)

    def test_reconnect_inside_grace_keeps_state(self) -> None:
        first = self.authenticated()
        first.send_json(support.state_message())
        self.assertTrue(support.wait_until(lambda: self.states))
        first.close()
        self.assertTrue(support.wait_until(lambda: self.connections == [True, False]))
        self.authenticated()
        support.spin(0.3)
        self.assertNotIn(None, self.states)
        self.assertEqual(self.connections, [True, False, True])

    def test_newest_peer_wins_and_the_older_takes_over(self) -> None:
        old = self.authenticated()
        new = self.authenticated()
        self.assertEqual(self.connections, [True])
        old.send_json(support.state_message(title="from old"))
        new.send_json(support.state_message(title="from new"))
        self.assertTrue(support.wait_until(lambda: self.states))
        support.spin(0.05)
        self.assertEqual([state.title for state in self.states], ["from new"])
        self.bridge.send_command("next")
        self.assertEqual(new.next_json()["action"], "next")
        new.close()
        self.assertEqual(old.next_json(), {"type": "request_state"})
        self.assertTrue(self.bridge.is_connected())
        self.assertEqual(self.connections, [True])

    def test_invalid_messages_are_ignored_then_the_peer_is_dropped(self) -> None:
        client = self.authenticated()
        client.send_json({"type": "future_feature", "x": 1})  # unknown types are fine
        client.send_json({"type": "result", "id": 999, "ok": True})  # unknown ids are fine
        for _ in range(5):
            client.send_json(support.state_message(isPlaying="yes"))
        client.send_json(support.state_message())
        self.assertTrue(support.wait_until(lambda: self.states))
        for _ in range(21):
            client.send_json(support.state_message(durationMs=-1))
        self.assertEqual(client.expect_close(), CLOSE_POLICY_VIOLATION)

    def test_stop_closes_with_going_away(self) -> None:
        client = self.authenticated()
        self.bridge.stop()
        self.assertEqual(client.expect_close(), CLOSE_GOING_AWAY)
        self.assertFalse(self.bridge.is_listening())


class TransportTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.app = support.application()

    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.record = self.root / "argv"

    def fake_playerctl(self, body: str) -> str:
        script = self.root / "playerctl"
        script.write_text(f"#!/bin/sh\nprintf '%s\\n' \"$@\" > '{self.record}'\n{body}\n")
        script.chmod(0o755)
        return str(script)

    def bridge(self, program: str, **kwargs) -> SpotifyBridge:
        bridge = SpotifyBridge(self.root / "token", server=LocalWebSocketServer(port=0, logger=lambda line: None),
                               playerctl_program=program, logger=lambda line: None, **kwargs)
        self.addCleanup(bridge.deleteLater)
        return bridge

    def run_transport(self, bridge: SpotifyBridge, action: str) -> tuple[str, str]:
        results: list[tuple[str, str]] = []
        bridge.transport(action, lambda status, detail: results.append((status, detail)))
        self.assertTrue(support.wait_until(lambda: results, timeout=5.0))
        self.assertEqual(len(results), 1)
        return results[0]

    def test_fallback_runs_playerctl_with_an_argv_list(self) -> None:
        bridge = self.bridge(self.fake_playerctl("exit 0"))
        for action, verb in (("play_pause", "play-pause"), ("next", "next"), ("previous", "previous")):
            with self.subTest(action=action):
                self.assertEqual(self.run_transport(bridge, action)[0], "performed")
                self.assertEqual(self.record.read_text().splitlines(), ["-p", "spotify", verb])

    def test_fallback_reports_spotify_not_running(self) -> None:
        bridge = self.bridge(self.fake_playerctl("echo 'No players found' >&2; exit 1"))
        self.assertEqual(self.run_transport(bridge, "next")[0], "not_found")
        bridge = self.bridge(self.fake_playerctl("echo 'Something else' >&2; exit 1"))
        self.assertEqual(self.run_transport(bridge, "next")[0], "failed")

    def test_fallback_timeout_and_missing_program(self) -> None:
        bridge = self.bridge(self.fake_playerctl("exec sleep 5"), playerctl_timeout_ms=200)
        self.assertEqual(self.run_transport(bridge, "play_pause")[0], "failed")
        bridge = self.bridge(str(self.root / "missing-playerctl"))
        self.assertEqual(self.run_transport(bridge, "play_pause")[0], "failed")
        bridge = self.bridge("espdesktop-no-such-playerctl")
        self.assertEqual(self.run_transport(bridge, "play_pause")[0], "failed")

    def test_unknown_transport_action(self) -> None:
        bridge = self.bridge(self.fake_playerctl("exit 0"))
        self.assertEqual(self.run_transport(bridge, "seek")[0], "not_allowed")
        self.assertFalse(self.record.exists())

    def test_extension_is_preferred_over_playerctl(self) -> None:
        bridge = self.bridge(self.fake_playerctl("exit 0"))
        bridge.start()
        self.addCleanup(bridge.stop)
        client = support.RawClient(bridge.server.port)
        self.addCleanup(client.close)
        self.assertEqual(client.handshake()[0], 101)
        client.send_json({"type": "hello", "token": read_token(self.root / "token"), "version": 1})
        self.assertEqual(client.next_json()["type"], "welcome")
        results: list[tuple[str, str]] = []
        bridge.transport("next", lambda status, detail: results.append((status, detail)))
        command = client.next_json()
        self.assertEqual(command["action"], "next")
        client.send_json({"type": "result", "id": command["id"], "ok": True})
        self.assertTrue(support.wait_until(lambda: results))
        self.assertEqual(results[0][0], "performed")
        self.assertFalse(self.record.exists())


@unittest.skipUnless(shutil.which("node"), "node is needed for the WHATWG client check")
class NodeExtensionTests(unittest.TestCase):
    """A Node WHATWG client playing the extension's side of the link."""

    SCRIPT = r"""
const [port, token] = process.argv.slice(1);
const uri = "spotify:track:aaaaaaaaaaaaaaaaaaaaaa";
const ws = new WebSocket(`ws://127.0.0.1:${port}/spotify`, { headers: { Origin: "https://xpui.app.spotify.com" } });
ws.onopen = () => ws.send(JSON.stringify({ type: "hello", token, version: 1, spotifyVersion: "1.3.4.258" }));
ws.onmessage = (event) => {
  const message = JSON.parse(event.data);
  console.log("got " + message.type);
  if (message.type === "welcome") {
    ws.send(JSON.stringify({ type: "state", uri, title: "Song A", artist: "Artist", album: "Album",
      durationMs: 200000, positionMs: 1000, isPlaying: true, liked: false, imageUrl: null,
      mediaType: "track", isLocal: false, ts: Date.now() }));
    ws.send(JSON.stringify({ type: "queue", uri, total: 1, items: [{ uri: "spotify:track:bbbbbbbbbbbbbbbbbbbbbb",
      uid: "u1", title: "Song B", artist: "B", durationMs: 1000 }] }));
  } else if (message.type === "command") {
    ws.send(JSON.stringify({ type: "result", id: message.id, ok: true }));
  }
};
ws.onclose = (event) => { console.log("closed " + event.code); process.exit(0); };
setTimeout(() => process.exit(3), 8000);
"""

    @classmethod
    def setUpClass(cls) -> None:
        cls.app = support.application()

    def test_node_extension_session(self) -> None:
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        bridge = SpotifyBridge(Path(directory.name) / "token", server=LocalWebSocketServer(port=0, logger=lambda l: None),
                               logger=lambda line: None)
        states: list[object] = []
        bridge.stateChanged.connect(states.append)
        self.assertTrue(bridge.start())
        token = read_token(Path(directory.name) / "token")
        process = subprocess.Popen(["node", "-e", self.SCRIPT, str(bridge.server.port), token],
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        try:
            self.assertTrue(support.wait_until(lambda: states and bridge.queue is not None, timeout=8.0))
            results: list[tuple[bool, str]] = []
            bridge.send_command("next", lambda ok, error: results.append((ok, error)))
            self.assertTrue(support.wait_until(lambda: results, timeout=3.0))
            self.assertEqual(results, [(True, "")])
            bridge.stop()
            self.assertTrue(support.wait_until(lambda: process.poll() is not None, timeout=8.0))
        finally:
            if process.poll() is None:
                process.kill()
            output, _ = process.communicate(timeout=5)
        self.assertEqual(states[0].title, "Song A")
        self.assertEqual(bridge.queue, None)  # cleared by stop()
        self.assertIn("got welcome", output)
        self.assertIn("got command", output)
        self.assertIn("closed 1001", output)


if __name__ == "__main__":
    unittest.main()
