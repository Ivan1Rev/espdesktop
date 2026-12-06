"""Info feeds: names, the Feed base class and helpers shared by every feed.

A feed collects one kind of data for the display's info sheets and widgets
(weather, calendar, claude_usage, perf, trading, display) and hands it over as
the fields of the contract message ``info.<kind>``. The display asks for a kind
by listing ``info:<kind>`` in the optional auth.accepted ``features`` field, and
sends requests back as action.invoke ids ``info.<kind>.<verb>[.<arg>...]``.

Rules every feed follows:

* ``collect()`` runs on a worker thread and must bound its own time (network
  and subprocess timeouts). It returns the message fields without ``type``,
  ``protocol`` and ``generation``, or raises (the manager logs the first
  failure of a streak and retries with backoff).
* Everything else (``configure``, ``activate``, ``deactivate``,
  ``handle_action``, ``close``) runs on the Qt thread and must return at once.
* Numbers are whole wherever the contract allows, times are Unix epoch seconds
  and text is Latin, cut to the contract's byte limits.
"""
from __future__ import annotations

import copy
import math
import re
import sys
import unicodedata
from typing import Callable, Iterable

from ..protocol import Protocol, ProtocolError, bound

# Every kind the contract carries. A kind without a feed class is simply never sent.
KINDS = ("weather", "calendar", "claude_usage", "perf", "trading", "display")
FEATURE_PREFIX = "info:"
MESSAGE_PREFIX = "info."
ACTION_PREFIX = "info."
MAX_FEATURES = 16  # auth.accepted "features": at most 16 strings of 1..32 bytes
MAX_FEATURE_BYTES = 32
MAX_GENERATION = 0xFFFFFFFF
MAX_ACTION_BYTES = 96  # action.invoke "actionId"
ACTION_STATUSES = frozenset(("performed", "not_allowed", "not_found", "failed"))

_KIND = re.compile(r"[a-z][a-z0-9_]{0,23}")
_ACTION = re.compile(
    r"info\.(?P<kind>[a-z][a-z0-9_]{0,23})\.(?P<verb>[a-z][a-z0-9_]{0,23})(?P<args>(?:\.[A-Za-z0-9_-]{1,32}){0,4})"
)
_CONTROL = re.compile("[\x00-\x1f\x7f-\x9f]")
_SURROGATES = re.compile("[\ud800-\udfff]")
# Punctuation outside Latin that the display fonts are likely to carry.
_EXTRA_GLYPHS = frozenset("–—‘’“”…•€™")
_LATIN_LIMIT = 0x024F  # Basic Latin .. Latin Extended-B

Logger = Callable[[str], None]


def default_log(message: str) -> None:
    print(f"espdesktop: {message}", file=sys.stderr, flush=True)


class FeedError(Exception):
    """A collector could not produce its data; the text is what the log shows."""


def message_type(kind: str) -> str:
    return MESSAGE_PREFIX + kind


def feature(kind: str) -> str:
    return FEATURE_PREFIX + kind


def parse_info_features(message: object) -> frozenset[str]:
    """Kinds the display asked for in the optional auth.accepted ``features`` list.

    Anything malformed counts as absent, as for the Spotify pop-up, so stock
    firmware (which sends no ``features``) gets nothing.
    """
    raw = message.get("features") if isinstance(message, dict) else None
    if not isinstance(raw, list) or len(raw) > MAX_FEATURES:
        return frozenset()
    kinds: set[str] = set()
    for item in raw:
        if not isinstance(item, str) or len(item) > MAX_FEATURE_BYTES or not item.startswith(FEATURE_PREFIX):
            continue
        kind = item[len(FEATURE_PREFIX):]
        if _KIND.fullmatch(kind):
            kinds.add(kind)
    return frozenset(kinds)


def parse_action(action_id: object) -> tuple[str, str, tuple[str, ...]] | None:
    """Split ``info.<kind>.<verb>[.<arg>...]`` into (kind, verb, args); None when it is not one."""
    if not isinstance(action_id, str) or len(action_id) > MAX_ACTION_BYTES:
        return None
    match = _ACTION.fullmatch(action_id)
    if match is None:
        return None
    args = tuple(part for part in match.group("args").split(".") if part)
    return match.group("kind"), match.group("verb"), args


def index_argument(args: Iterable[str], count: int) -> int | None:
    """The single decimal index argument of an action (0 <= index < count), or None."""
    values = tuple(args)
    if len(values) != 1 or not values[0].isascii() or not values[0].isdigit() or len(values[0]) > 4:
        return None
    index = int(values[0])
    return index if index < count else None


# -- values ------------------------------------------------------------------------


def whole(value: object, minimum: int, maximum: int) -> int | None:
    """Round to the nearest whole number (halves up) and clamp; None when it is not a finite number."""
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    number = float(value)
    if number != number or number in (float("inf"), float("-inf")):
        return None
    return max(minimum, min(maximum, int(math.floor(number + 0.5))))


def percent(part: float, total: float) -> int | None:
    """``part`` of ``total`` as a whole percentage 0..100; None without a total."""
    if total <= 0:
        return None
    return whole(100.0 * part / total, 0, 100)


def latin_text(value: object, maximum_bytes: int, fallback: str = "") -> str:
    """Text the display can draw: Latin letters and common punctuation, single
    spaces, no control characters, at most ``maximum_bytes`` of UTF-8.

    Accented letters outside the Latin blocks lose their accents; anything else
    the fonts cannot show becomes "?". Text with nothing readable left (another
    script altogether) gives ``fallback``.
    """
    if not isinstance(value, str):
        return fallback
    text = _SURROGATES.sub("�", value)
    text = _CONTROL.sub(" ", unicodedata.normalize("NFC", text))
    result: list[str] = []
    kept = replaced = 0
    for char in text:
        if ord(char) <= _LATIN_LIMIT or char in _EXTRA_GLYPHS:
            result.append(char)
            kept += not char.isspace()
            continue
        if char.isspace():
            result.append(" ")
            continue
        if unicodedata.combining(char):
            continue
        plain = "".join(
            part for part in unicodedata.normalize("NFKD", char)
            if not unicodedata.combining(part) and ord(part) <= _LATIN_LIMIT
        )
        if plain.strip():
            result.append(plain)
            kept += 1
        else:
            result.append("?")
            replaced += 1
    if replaced and not kept:
        return fallback
    cleaned = bound(" ".join("".join(result).split()), maximum_bytes).rstrip()
    return cleaned or fallback


# -- contract ----------------------------------------------------------------------


def contract_accepts(protocol: Protocol, kind_message: str, fields: dict) -> bool:
    """True when ``fields`` make a valid ``info.<kind>`` message that fits one text frame."""
    try:
        message = protocol.message(kind_message, **fields)
    except (ProtocolError, TypeError):
        return False
    return protocol.validate(message, "mac_to_panel", "connected") and protocol.encoded_length_ok(message)


def undeclared_fields(protocol: Protocol, kind_message: str, fields: dict) -> list[str]:
    """Field paths the contract does not declare (the validator ignores them; a typo hides here)."""
    rule = protocol.messages.get(kind_message)
    if rule is None:
        return [kind_message]
    found: list[str] = []

    def walk(value: object, declared: dict, path: str) -> None:
        if not isinstance(value, dict):
            return
        for name, item in value.items():
            spec = declared.get(name)
            if spec is None:
                found.append(path + name)
                continue
            if spec.get("type") == "object":
                walk(item, spec.get("fields", {}), f"{path}{name}.")
            elif spec.get("type") == "array" and spec["items"].get("type") == "object" and isinstance(item, list):
                for index, element in enumerate(item):
                    walk(element, spec["items"].get("fields", {}), f"{path}{name}[{index}].")

    walk(fields, rule.get("fields", {}), "")
    return found


# -- the feed ----------------------------------------------------------------------


class Feed:
    """One kind of info data. Subclasses set ``kind`` and implement ``collect``."""

    kind = ""
    # This feed's section of feeds.json. ``enabled`` false keeps it off even
    # when the display asks for it.
    DEFAULTS: dict = {"enabled": True}

    interval = 900.0  # seconds between collections
    jitter = 0.1  # each wait is stretched or shortened by up to this share
    retry_initial = 30.0  # wait after the first failure; doubles up to retry_max
    retry_max = 1800.0
    refresh_gap = 10.0  # a requested refresh runs no sooner than this after the last start
    live = False  # True: every sample is sent (a stream); False: only when the data changed
    slow_after = 60.0  # a collector still running after this long is reported once

    def __init__(self, logger: Logger | None = None) -> None:
        self._log: Logger = logger or default_log
        self.settings: dict = copy.deepcopy(self.DEFAULTS)
        self._store: Callable[[str, object], bool] | None = None

    @property
    def message_type(self) -> str:
        return message_type(self.kind)

    @property
    def feature(self) -> str:
        return feature(self.kind)

    def configure(self, settings: dict) -> None:
        """Take this feed's (already merged) section of feeds.json. Qt thread, never while collecting."""
        self.settings = settings

    def activate(self) -> None:
        """A display that wants this kind connected. Qt thread; must not block."""

    def deactivate(self) -> None:
        """No display wants this kind any more: stop helpers. Qt thread; must not block."""

    def close(self) -> None:
        """The companion is quitting."""
        self.deactivate()

    def collect(self) -> dict:
        """Gather the data and return the message fields. Worker thread; bounded time."""
        raise NotImplementedError

    def requested(self) -> None:
        """The display asked for this kind again (``info.<kind>.refresh``). Qt thread; must not block."""

    def next_interval(self) -> float:
        """Seconds until the next regular collection, asked after each success (default: ``interval``)."""
        return self.interval

    def bind_store(self, store: Callable[[str, object], bool] | None) -> None:
        """The manager hands over a way to save a value in this feed's feeds.json section."""
        self._store = store

    def remember(self, key: str, value: object) -> bool:
        """Save a choice made on the display in feeds.json (Qt thread). False when it could not be saved."""
        self.settings[key] = copy.deepcopy(value)
        if self._store is None:
            return False
        try:
            return bool(self._store(key, value))
        except Exception as error:  # noqa: BLE001 - the choice still holds until the companion restarts
            self._log(f"Info feed {self.kind}: could not save {key}: {error!r}")
            return False

    def handle_action(self, verb: str, args: tuple[str, ...], locked: bool) -> str | None:
        """A display request other than ``refresh``. Return an action.result status
        (``performed`` makes the manager collect again at once) or None for an
        unknown verb. Qt thread: only note the request, never do the work here.
        """
        return None

    # -- settings helpers --------------------------------------------------------

    def _number_setting(self, key: str, minimum: float, maximum: float) -> float:
        """A numeric setting clamped to its range; a missing or wrong-typed value uses the default."""
        value = self.settings.get(key)
        if isinstance(value, bool) or not isinstance(value, (int, float)) or value != value:
            value = self.DEFAULTS.get(key, minimum)
        return max(minimum, min(maximum, float(value)))
