"""Info feeds: data for the display's info sheets and widgets (custom firmware only).

A display that can show a kind lists ``info:<kind>`` in the optional
auth.accepted ``features`` field. Only then does the companion collect that
kind and send it as the contract message ``info.<kind>``; a stock display gets
nothing and nothing runs for it.

Layout:

    base.py       Feed base class, names, text and number helpers, contract checks
    scheduler.py  when a feed runs next (interval, jitter, backoff, refresh requests)
    config.py     feeds.json (created with defaults, never overwriting the user's edits)
    manager.py    FeedManager: runs feeds off the Qt thread and sends what changed
    fetch.py      bounded HTTPS GET for collectors
    weather.py    info.weather   Open-Meteo forecast
    perf.py       info.perf      extended PC statistics every two seconds
    display.py    info.display   monitor brightness and night light
    claude_usage.py  info.claude_usage  Claude plan usage saved by linux/tools/claude_usage_statusline.py
    trading.py    info.trading   watchlist candles from Yahoo Finance (unofficial endpoint)
    calendar.py   info.calendar  month grid and next events from iCalendar links

Adding a feed: write ``<kind>.py`` with a ``Feed`` subclass (``kind``,
``DEFAULTS``, timing attributes, ``collect()`` and, for display requests,
``handle_action()``), add it to ``FEED_CLASSES`` below, and make sure the
contract (product/v2/companion_capabilities.json) declares ``info.<kind>``.

Try a collector without a display: ``python3 -m espdesktop_companion.feeds``.
"""
from __future__ import annotations

import importlib

from .base import (
    ACTION_PREFIX,
    FEATURE_PREFIX,
    KINDS,
    MESSAGE_PREFIX,
    Feed,
    FeedError,
    Logger,
    contract_accepts,
    default_log,
    parse_action,
    parse_info_features,
    undeclared_fields,
)
from .config import FILENAME as CONFIG_FILENAME
from .config import FeedsConfig
from .manager import FeedManager
from .scheduler import Schedule

# (module, class) of every feed this companion has. Each is imported on its
# own, so one feed that cannot load never takes the others with it.
FEED_CLASSES: tuple[tuple[str, str], ...] = (
    ("weather", "WeatherFeed"),
    ("perf", "PerfFeed"),
    ("display", "DisplayFeed"),
    ("claude_usage", "ClaudeUsageFeed"),
    ("trading", "TradingFeed"),
    ("calendar", "CalendarFeed"),
)


def default_feeds(logger: Logger | None = None) -> list[Feed]:
    """One instance of every feed. Creating them reads nothing and starts nothing."""
    log = logger or default_log
    feeds: list[Feed] = []
    for module_name, class_name in FEED_CLASSES:
        try:
            module = importlib.import_module(f".{module_name}", __name__)
            feeds.append(getattr(module, class_name)(logger=log))
        except Exception as error:  # noqa: BLE001 - the other feeds still work
            log(f"Info feeds: {module_name} is unavailable: {error!r}")
    return feeds


__all__ = [
    "ACTION_PREFIX",
    "CONFIG_FILENAME",
    "FEATURE_PREFIX",
    "FEED_CLASSES",
    "KINDS",
    "MESSAGE_PREFIX",
    "Feed",
    "FeedError",
    "FeedManager",
    "FeedsConfig",
    "Schedule",
    "contract_accepts",
    "default_feeds",
    "parse_action",
    "parse_info_features",
    "undeclared_fields",
]
