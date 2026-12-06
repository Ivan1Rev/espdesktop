"""Runs the info feeds for the connected display and sends what they collect.

The manager is idle until a display that lists ``info:<kind>`` features
authenticates. Then, for each kind it asked for (and that feeds.json has not
switched off):

* the latest state already collected is sent at once, and a collection is
  planned (immediately when there is none or it is old);
* every later collection runs on a worker thread, never on the Qt thread, on
  the feed's interval with a little jitter; a failure is logged once per streak
  and retried with exponential backoff;
* a state is sent when it differs from the last one sent (a ``live`` feed sends
  every sample), each with the next ``generation`` of its kind;
* display requests ``info.<kind>.<verb>`` reach the feed; ``refresh`` collects again.

When the display disconnects everything stops; a stock display never starts it.
One feed failing, hanging or raising never touches the others or the session.
"""
from __future__ import annotations

import copy
import math
import random
import time
from concurrent.futures import Future, ThreadPoolExecutor
from typing import Any, Callable, Iterable

from PyQt6.QtCore import QObject, Qt, QTimer, pyqtSignal

from .base import ACTION_STATUSES, MAX_GENERATION, Feed, FeedError, Logger, default_log, parse_action
from .config import FeedsConfig
from .scheduler import Schedule

CONFIG_CHECK_SECONDS = 5.0  # how often feeds.json is checked for edits while feeds run
MAX_TIMER_SECONDS = 30.0  # the scheduler wakes at least this often while feeds run

Send = Callable[[str, dict], bool]
Validate = Callable[[str, dict], bool]
Done = Callable[[Any, BaseException | None], None]
Runner = Callable[[Callable[[], Any], Done], None]


class _Entry:
    """What the manager keeps per feed."""

    def __init__(self, feed: Feed, schedule: Schedule) -> None:
        self.feed = feed
        self.schedule = schedule
        self.settings: dict | None = None  # the section last handed to the feed
        self.pending: dict | None = None  # a section to hand over once the collector returns
        self.enabled = True
        self.active = False  # the connected display asked for this kind
        self.busy = False  # a collector is running
        self.again = False  # collect once more as soon as the running collector returns
        self.started = 0.0
        self.slow_reported = False
        self.failing = False  # inside a streak of failures (logged once)
        self.generation = 0
        self.state: dict | None = None  # the latest collected fields
        self.state_time = 0.0  # wall clock of that collection
        self.sent: dict | None = None  # the fields last sent to this display
        self.announced = False
        self.send_failed = False


class FeedManager(QObject):
    _finished = pyqtSignal(object)

    def __init__(
        self,
        feeds: Iterable[Feed],
        config: FeedsConfig,
        send: Send,
        *,
        validate: Validate | None = None,
        logger: Logger | None = None,
        clock: Callable[[], float] = time.monotonic,
        wall: Callable[[], float] = time.time,
        rng: Callable[[], float] = random.random,
        runner: Runner | None = None,
        parent: QObject | None = None,
    ) -> None:
        super().__init__(parent)
        self._config = config
        self._send = send
        self._validate = validate
        self._log: Logger = logger or default_log
        self._clock = clock
        self._wall = wall
        self._runner: Runner = runner or self._run_in_pool
        self._pool: ThreadPoolExecutor | None = None
        self._closed = False
        self._session_open = False
        self._advertised: frozenset[str] = frozenset()
        self._config_checked = 0.0
        self._entries: dict[str, _Entry] = {}
        for feed in feeds:
            if not feed.kind or feed.kind in self._entries:
                self._log(f"Info feeds: ignoring a feed without its own kind ({type(feed).__name__})")
                continue
            schedule = Schedule(
                feed.interval,
                jitter=feed.jitter,
                retry_initial=feed.retry_initial,
                retry_max=feed.retry_max,
                refresh_gap=feed.refresh_gap,
                rng=rng,
            )
            entry = _Entry(feed, schedule)
            self._entries[feed.kind] = entry
            config.register(feed.kind, feed.DEFAULTS)
            try:
                feed.bind_store(lambda key, value, entry=entry: self._remember(entry, key, value))
            except Exception as error:  # noqa: BLE001 - the feed still works, its choices are just not saved
                self._log(f"Info feed {feed.kind}: cannot save its choices: {error!r}")
        self._finished.connect(self._deliver, Qt.ConnectionType.QueuedConnection)
        self._timer = QTimer(self)
        self._timer.setSingleShot(True)
        self._timer.setTimerType(Qt.TimerType.PreciseTimer)
        self._timer.timeout.connect(self._tick)

    # -- what is going on ------------------------------------------------------------

    @property
    def kinds(self) -> tuple[str, ...]:
        """Kinds this companion has a feed for."""
        return tuple(self._entries)

    @property
    def active(self) -> tuple[str, ...]:
        """Kinds running for the connected display."""
        return tuple(kind for kind, entry in self._entries.items() if entry.active)

    def sends(self, message_type: str) -> bool:
        """True while the connected display wants this ``info.<kind>`` message."""
        return any(entry.active and entry.feed.message_type == message_type for entry in self._entries.values())

    def state(self, kind: str) -> dict | None:
        entry = self._entries.get(kind)
        return copy.deepcopy(entry.state) if entry is not None and entry.state is not None else None

    def generation(self, kind: str) -> int:
        entry = self._entries.get(kind)
        return entry.generation if entry is not None else 0

    # -- lifetime ----------------------------------------------------------------------

    def start(self) -> None:
        """Read feeds.json (creating it the first time) and hand each feed its settings.

        Nothing is collected until a display asks for a kind.
        """
        if self._closed:
            return
        try:
            self._config.load()
        except Exception as error:  # noqa: BLE001 - the defaults still work
            self._log(f"Info feeds: could not read the settings: {error!r}")
        self._apply_settings()

    def start_session(self, advertised: Iterable[str]) -> tuple[str, ...]:
        """A display authenticated; ``advertised`` are the kinds from its ``info:<kind>``
        features. Returns the kinds now running."""
        self.end_session()
        wanted = frozenset(advertised) & frozenset(self._entries)
        if self._closed or not wanted:
            return ()
        if not self._config.loaded:
            self.start()
        self._advertised = wanted
        self._session_open = True
        self._check_config(force=True)
        now = self._clock()
        for entry in self._entries.values():
            if entry.feed.kind in wanted and entry.enabled and not entry.active:
                self._activate(entry, now)
        self._arm()
        return self.active

    def end_session(self) -> None:
        """The display is gone: stop collecting. A collector still running finishes unseen."""
        self._timer.stop()
        self._session_open = False
        self._advertised = frozenset()
        for entry in self._entries.values():
            if entry.active:
                self._deactivate(entry)

    def shutdown(self) -> None:
        if self._closed:
            return
        self.end_session()
        self._closed = True
        if self._pool is not None:
            self._pool.shutdown(wait=False, cancel_futures=True)
            self._pool = None
        for entry in self._entries.values():
            try:
                entry.feed.close()
            except Exception as error:  # noqa: BLE001 - quitting must not fail
                self._log(f"Info feed {entry.feed.kind}: could not close: {error!r}")

    # -- display requests ------------------------------------------------------------

    def refresh(self, kind: str, urgent: bool = False) -> bool:
        """Collect ``kind`` again soon (at once when ``urgent``). False when it is not running."""
        entry = self._entries.get(kind)
        if entry is None or not entry.active:
            return False
        if entry.busy:
            # The running collection answers a plain refresh; an urgent one (the
            # request changed what to collect) needs a fresh run after it.
            entry.again = entry.again or urgent
        else:
            entry.schedule.request(self._clock(), urgent)
        self._arm()
        return True

    def handle_action(self, action_id: str, locked: bool = False) -> tuple[str, str]:
        """Answer an ``info.<kind>.<verb>[.<arg>...]`` request with an action.result status."""
        parsed = parse_action(action_id)
        if parsed is None:
            return "not_found", ""
        kind, verb, args = parsed
        entry = self._entries.get(kind)
        if entry is None or not entry.active:
            return "not_allowed", ""  # the display never asked for this kind
        if verb == "refresh" and not args:
            try:
                entry.feed.requested()
            except Exception as error:  # noqa: BLE001 - the refresh still happens
                self._log(f"Info feed {kind}: could not note a request: {error!r}")
            self.refresh(kind)
            return "performed", ""
        try:
            status = entry.feed.handle_action(verb, args, locked)
        except Exception as error:  # noqa: BLE001 - a bad request must not drop the session
            self._log(f"Info feed {kind}: {action_id} failed: {error!r}")
            return "failed", ""
        if status is None:
            return "not_found", ""
        if status not in ACTION_STATUSES:
            return "failed", ""
        if status == "performed":
            self.refresh(kind, urgent=True)
        return status, ""

    # -- settings ----------------------------------------------------------------------

    def _remember(self, entry: _Entry, key: str, value: object) -> bool:
        """Save a choice a feed made on the display's request (Qt thread)."""
        if self._closed:
            return False
        saved = self._config.set(entry.feed.kind, key, value)
        if saved:
            # The feed already uses this value: do not treat the saved file as a settings change.
            for settings in (entry.settings, entry.pending):
                if settings is not None:
                    settings[key] = copy.deepcopy(value)
        return saved

    def _check_config(self, force: bool = False) -> None:
        now = self._clock()
        if not force and now - self._config_checked < CONFIG_CHECK_SECONDS:
            return
        self._config_checked = now
        try:
            changed = self._config.reload_if_changed()
        except Exception as error:  # noqa: BLE001 - keep the settings in use
            self._log(f"Info feeds: could not re-read the settings: {error!r}")
            return
        if changed:
            self._log("Info feeds: the settings file changed; applying it")
            self._apply_settings()

    def _apply_settings(self) -> None:
        """Hand changed sections to their feeds and start or stop feeds switched on or off."""
        now = self._clock()
        for entry in self._entries.values():
            kind = entry.feed.kind
            try:
                settings = self._config.section(kind)
            except Exception as error:  # noqa: BLE001
                self._log(f"Info feed {kind}: could not read its settings: {error!r}")
                continue
            current = entry.pending if entry.pending is not None else entry.settings
            changed = settings != current
            if changed:
                if entry.busy:
                    entry.pending = settings
                else:
                    self._configure(entry, settings)
            entry.enabled = settings.get("enabled") is not False
            wanted = self._session_open and kind in self._advertised and entry.enabled
            if wanted and not entry.active:
                self._activate(entry, now)
            elif not wanted and entry.active:
                self._deactivate(entry)
            elif entry.active and changed and current is not None:
                if entry.busy:
                    entry.again = True
                else:
                    entry.schedule.request(now, urgent=True)
        if self._session_open:
            self._arm()

    def _configure(self, entry: _Entry, settings: dict) -> None:
        entry.settings = settings
        feed = entry.feed
        try:
            feed.configure(copy.deepcopy(settings))
        except Exception as error:  # noqa: BLE001 - a bad value must not stop the feed
            self._log(f"Info feed {feed.kind}: could not apply its settings: {error!r}")
        entry.schedule.tune(feed.interval, feed.jitter, feed.retry_initial, feed.retry_max, feed.refresh_gap)

    # -- running -----------------------------------------------------------------------

    def _activate(self, entry: _Entry, now: float) -> None:
        entry.active = True
        entry.sent = None
        entry.announced = False
        entry.send_failed = False
        try:
            entry.feed.activate()
        except Exception as error:  # noqa: BLE001 - the feed may still collect
            self._log(f"Info feed {entry.feed.kind}: could not start: {error!r}")
        if entry.state is not None and not entry.feed.live:
            self._publish(entry)  # what is known already, straight away
            age = max(0.0, self._wall() - entry.state_time)
            if age < entry.schedule.interval and not entry.failing:
                entry.schedule.plan(now + entry.schedule.interval - age)
                return
        # A reconnecting display must not turn into a burst of requests: this
        # waits out refresh_gap since the last collection began.
        entry.schedule.request(now)

    def _deactivate(self, entry: _Entry) -> None:
        entry.active = False
        entry.again = False
        entry.sent = None
        entry.schedule.cancel()
        try:
            entry.feed.deactivate()
        except Exception as error:  # noqa: BLE001
            self._log(f"Info feed {entry.feed.kind}: could not stop: {error!r}")

    def _arm(self) -> None:
        """Wake at the earliest planned collection (and regularly while anything runs)."""
        if self._closed or not any(entry.active for entry in self._entries.values()):
            self._timer.stop()
            return
        now = self._clock()
        wait = MAX_TIMER_SECONDS
        for entry in self._entries.values():
            due = entry.schedule.next_due
            if entry.active and not entry.busy and due is not None:
                wait = min(wait, max(0.0, due - now))
        self._timer.start(math.ceil(wait * 1000))

    def _tick(self) -> None:
        if self._closed:
            return
        self._check_config()
        now = self._clock()
        for entry in list(self._entries.values()):
            if not entry.active:
                continue
            if entry.busy:
                if not entry.slow_reported and now - entry.started > entry.feed.slow_after:
                    entry.slow_reported = True
                    self._log(f"Info feed {entry.feed.kind}: still collecting after {int(now - entry.started)} s")
            elif entry.schedule.due(now):
                self._dispatch(entry, now)
        self._arm()

    def _dispatch(self, entry: _Entry, now: float) -> None:
        entry.busy = True
        entry.started = now
        entry.slow_reported = False
        entry.schedule.started(now)
        try:
            self._runner(entry.feed.collect, lambda result, error: self._collected(entry, result, error))
        except Exception as error:  # noqa: BLE001 - e.g. the pool is shutting down
            self._collected(entry, None, error)

    def _run_in_pool(self, work: Callable[[], Any], done: Done) -> None:
        if self._pool is None:
            # One worker per feed: a collector that hangs never delays another feed.
            self._pool = ThreadPoolExecutor(
                max_workers=max(2, len(self._entries)), thread_name_prefix="espdesktop-feed"
            )
        future = self._pool.submit(work)
        future.add_done_callback(lambda finished: self._hand_over(done, finished))

    def _hand_over(self, done: Done, future: Future) -> None:
        # Worker thread: pass the result to the Qt thread.
        try:
            self._finished.emit((done, future))
        except RuntimeError:
            pass  # the manager was deleted while a collector ran

    def _deliver(self, payload: object) -> None:
        done, future = payload  # type: ignore[misc]
        try:
            result, error = future.result(), None
        except Exception as caught:  # noqa: BLE001 - includes a job cancelled at shutdown
            result, error = None, caught
        try:
            done(result, error)
        except Exception as caught:  # noqa: BLE001 - PyQt aborts on exceptions escaping a slot
            self._log(f"Info feeds: could not handle a result: {caught!r}")

    def _collected(self, entry: _Entry, result: Any, error: BaseException | None) -> None:
        """A collector returned (Qt thread)."""
        entry.busy = False
        if self._closed:
            return
        now = self._clock()
        kind = entry.feed.kind
        if error is None and not isinstance(result, dict):
            error = FeedError("the collector returned no data")
        if error is None and self._validate is not None:
            try:
                accepted = bool(self._validate(entry.feed.message_type, {"generation": 1, **result}))
            except Exception as caught:  # noqa: BLE001
                accepted, error = True, caught
            if not accepted:
                error = FeedError("the collected data does not fit the contract, so it is not sent")
        if error is None:
            if entry.failing:
                entry.failing = False
                self._log(f"Info feed {kind}: working again")
            entry.state = copy.deepcopy(result)
            entry.state_time = self._wall()
            try:
                interval = float(entry.feed.next_interval())
                if interval > 0 and math.isfinite(interval):
                    entry.schedule.interval = interval
            except Exception as error:  # noqa: BLE001 - keep the interval in use
                self._log(f"Info feed {kind}: could not plan its next run: {error!r}")
            entry.schedule.succeeded(now)
            if entry.active:
                self._publish(entry)
        else:
            wait = entry.schedule.failed(now)
            if not entry.failing:
                entry.failing = True
                text = str(error) if isinstance(error, FeedError) else repr(error)
                self._log(f"Info feed {kind}: {text}; trying again in {max(1, round(wait))} s, then less often")
        if entry.pending is not None:
            settings, entry.pending = entry.pending, None
            self._configure(entry, settings)
        if not entry.active:
            entry.schedule.cancel()
        elif entry.again:
            entry.again = False
            entry.schedule.request(now, urgent=True)
        self._arm()

    def _publish(self, entry: _Entry) -> bool:
        fields = entry.state
        if fields is None or not entry.active:
            return False
        if not entry.feed.live and entry.sent == fields:
            return False  # nothing changed since the last message
        generation = entry.generation % MAX_GENERATION + 1
        try:
            sent = bool(self._send(entry.feed.message_type, {"generation": generation, **fields}))
        except Exception as error:  # noqa: BLE001 - the sender must never break a feed
            if not entry.send_failed:  # once per display session, not once per sample
                entry.send_failed = True
                self._log(f"Info feed {entry.feed.kind}: could not send: {error!r}")
            sent = False
        if not sent:
            return False
        entry.generation = generation
        entry.sent = fields
        if not entry.announced:
            entry.announced = True
            pace = f" every {entry.schedule.interval:g} s" if entry.feed.live else ""
            self._log(f"Info feed {entry.feed.kind}: sending{pace}")
        return True
