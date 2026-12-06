"""Shared helpers for the info feed tests: fake clock, fake feeds, a manager that
runs collectors inline. No network, no real tools, offscreen Qt."""
from __future__ import annotations

import json
import os
import sys
import threading
import time
from pathlib import Path
from typing import Callable

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from espdesktop_companion.feeds import Feed, FeedManager, FeedsConfig, contract_accepts  # noqa: E402
from espdesktop_companion.protocol import Protocol  # noqa: E402

FIXTURES = Path(__file__).resolve().parent / "fixtures"


_APPLICATION = None  # kept alive: Qt timers silently never start once the application object is collected


def application():
    """The one Qt application of the test run (a GUI one, as the other tests create)."""
    global _APPLICATION
    from PyQt6.QtGui import QGuiApplication
    if QGuiApplication.instance() is None:
        _APPLICATION = QGuiApplication([])
    return QGuiApplication.instance()


def fixture(name: str) -> object:
    return json.loads((FIXTURES / name).read_text(encoding="utf-8"))


def pump(seconds: float = 0.05) -> None:
    from PyQt6.QtCore import QCoreApplication
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        QCoreApplication.processEvents()
        time.sleep(0.002)


def wait_until(predicate: Callable[[], bool], timeout: float = 3.0) -> bool:
    from PyQt6.QtCore import QCoreApplication
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        QCoreApplication.processEvents()
        if predicate():
            return True
        time.sleep(0.002)
    return predicate()


class FakeClock:
    """Monotonic and wall clocks that only move when a test says so."""

    def __init__(self, monotonic: float = 1000.0, wall: float = 1_796_200_000.0) -> None:
        self.now = monotonic
        self.wall = wall

    def monotonic(self) -> float:
        return self.now

    def time(self) -> float:
        return self.wall

    def advance(self, seconds: float) -> None:
        self.now += seconds
        self.wall += seconds


class FakeFeed(Feed):
    """A feed whose collector returns (or raises) what the test queued."""

    interval = 100.0
    jitter = 0.0
    retry_initial = 30.0
    retry_max = 1800.0
    refresh_gap = 10.0

    def __init__(self, kind: str = "weather", results: list | None = None, live: bool = False,
                 defaults: dict | None = None) -> None:
        self.kind = kind
        self.live = live
        self.DEFAULTS = {"enabled": True, **(defaults or {})}
        super().__init__(logger=lambda message: None)
        self.results: list = list(results or [])
        self.calls = 0
        self.threads: list[str] = []
        self.configured: list[dict] = []
        self.activations = 0
        self.deactivations = 0
        self.closed = 0
        self.actions: list[tuple[str, tuple[str, ...], bool]] = []
        self.action_status: str | None = "performed"
        self.block: threading.Event | None = None  # collect waits for this when set
        self.entered = threading.Event()

    def configure(self, settings: dict) -> None:
        super().configure(settings)
        self.configured.append(settings)
        interval = settings.get("interval_seconds")
        if isinstance(interval, (int, float)) and not isinstance(interval, bool):
            self.interval = float(interval)

    def activate(self) -> None:
        self.activations += 1

    def deactivate(self) -> None:
        self.deactivations += 1

    def close(self) -> None:
        self.closed += 1

    def collect(self) -> dict:
        self.calls += 1
        self.threads.append(threading.current_thread().name)
        self.entered.set()
        if self.block is not None:
            self.block.wait(5.0)
        result = self.results.pop(0) if len(self.results) > 1 else (self.results[0] if self.results else {})
        if isinstance(result, BaseException):
            raise result
        return dict(result) if isinstance(result, dict) else result

    def handle_action(self, verb: str, args: tuple[str, ...], locked: bool) -> str | None:
        self.actions.append((verb, args, locked))
        if verb == "explode":
            raise RuntimeError("boom")
        return self.action_status if verb == "pick" else None


def inline_runner(work, done) -> None:
    """Run the collector at once in the caller's thread (deterministic tests)."""
    try:
        result, error = work(), None
    except Exception as caught:  # noqa: BLE001 - handed to the manager like a worker's error
        result, error = None, caught
    done(result, error)


class Harness:
    """A FeedManager with a fake clock, inline collectors and recorded output."""

    def __init__(self, feeds: list[Feed], folder: Path, *, threaded: bool = False,
                 validate=None, accept: bool = True, clock: FakeClock | None = None) -> None:
        application()
        self.clock = clock or FakeClock()
        self.sent: list[tuple[str, dict]] = []
        self.logs: list[str] = []
        self.accept = accept
        self.path = Path(folder) / "feeds.json"
        self.config = FeedsConfig(self.path, logger=self.logs.append)
        options = {} if threaded else {"clock": self.clock.monotonic, "wall": self.clock.time,
                                       "runner": inline_runner}
        self.manager = FeedManager(
            feeds,
            self.config,
            send=self._send,
            validate=validate,
            logger=self.logs.append,
            rng=lambda: 0.5,  # the middle of the jitter range: no jitter
            **options,
        )

    def _send(self, message_type: str, fields: dict) -> bool:
        if not self.accept:
            return False
        self.sent.append((message_type, json.loads(json.dumps(fields))))
        return True

    def tick(self, advance: float = 0.0) -> None:
        self.clock.advance(advance)
        self.manager._tick()

    def of_type(self, message_type: str) -> list[dict]:
        return [fields for kind, fields in self.sent if kind == message_type]

    def log_lines(self, text: str) -> list[str]:
        return [line for line in self.logs if text in line]

    def entry(self, kind: str):
        return self.manager._entries[kind]


def contract_validator():
    protocol = Protocol.load()
    return lambda message_type, fields: contract_accepts(protocol, message_type, fields)
