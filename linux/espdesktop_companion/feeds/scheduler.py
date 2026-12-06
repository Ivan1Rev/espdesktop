"""When a feed runs next: interval, jitter, backoff after failures and requested refreshes.

Pure bookkeeping with the clock passed in, so it is tested without waiting.
"""
from __future__ import annotations

import random
from typing import Callable

MAX_DOUBLINGS = 16


class Schedule:
    """Due time of one feed. All times are monotonic seconds supplied by the caller."""

    def __init__(
        self,
        interval: float,
        *,
        jitter: float = 0.1,
        retry_initial: float = 30.0,
        retry_max: float = 1800.0,
        refresh_gap: float = 10.0,
        rng: Callable[[], float] = random.random,
    ) -> None:
        self.interval = interval
        self.jitter = jitter
        self.retry_initial = retry_initial
        self.retry_max = retry_max
        self.refresh_gap = refresh_gap
        self._rng = rng
        self.next_due: float | None = None  # None: nothing planned
        self.last_start: float | None = None
        self.failures = 0

    def tune(self, interval: float, jitter: float, retry_initial: float, retry_max: float, refresh_gap: float) -> None:
        """New timing (the feed's settings changed); the planned run stays as it is."""
        self.interval = interval
        self.jitter = jitter
        self.retry_initial = retry_initial
        self.retry_max = retry_max
        self.refresh_gap = refresh_gap

    def due(self, now: float) -> bool:
        return self.next_due is not None and now >= self.next_due

    def started(self, now: float) -> None:
        self.last_start = now
        self.next_due = None

    def succeeded(self, now: float) -> float:
        """Plan the next regular run, one interval after this one started. Returns the wait."""
        self.failures = 0
        begun = now if self.last_start is None else self.last_start
        self.next_due = max(now, begun + self._spread(self.interval))
        return self.next_due - now

    def failed(self, now: float) -> float:
        """Plan a retry: retry_initial, doubled per failure in a row, up to retry_max. Returns the wait."""
        self.failures += 1
        delay = min(self.retry_max, self.retry_initial * 2 ** min(self.failures - 1, MAX_DOUBLINGS))
        delay = self._spread(delay)
        self.next_due = now + delay
        return delay

    def request(self, now: float, urgent: bool = False) -> None:
        """Run soon: at once when ``urgent`` or never run, otherwise no sooner than
        ``refresh_gap`` after the last start. Never postpones a run already planned."""
        target = now
        if not urgent and self.last_start is not None:
            target = max(now, self.last_start + self.refresh_gap)
        if self.next_due is None or target < self.next_due:
            self.next_due = target

    def plan(self, when: float) -> None:
        self.next_due = when

    def cancel(self) -> None:
        self.next_due = None

    def _spread(self, seconds: float) -> float:
        if self.jitter <= 0:
            return seconds
        return seconds * (1.0 + self.jitter * (2.0 * self._rng() - 1.0))
