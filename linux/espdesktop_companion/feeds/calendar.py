"""Calendar feed (``info.calendar``): a month grid with event dots and the next events.

Source: one or more iCalendar links in feeds.json, for example Google
Calendar's "Secret address in iCal format" (Settings > your calendar >
Integrate calendar). Such a link lets anyone who has it read the calendar, so
it is treated as a secret: it is kept only in feeds.json (mode 0600), never
logged (the log names a calendar by a short hash), and only fetched over https.
A local ``.ics`` file (an absolute path, ``~/...`` or ``file://``) works too.

feeds.json section:

    "calendar": {"enabled": true, "ics_urls": [], "interval_seconds": 900}

``ics_urls``: the links or files, one colour per entry (the display's palette
of eight, in order). ``interval_seconds``: how often each link is fetched
(15 minutes at the least). With no link the display still gets the month, with
no events and ``calendars`` 0, and shows its own "not set up" text.

Each calendar is fetched at most every ``interval_seconds`` with a time limit;
the last good copy stays in memory when a fetch fails. Events are read from
VEVENTs: DTSTART / DTEND / DURATION (dates and date-times, UTC, TZID or
floating), SUMMARY, STATUS (cancelled events are left out), RRULE, RDATE,
EXDATE and RECURRENCE-ID overrides. Repeating events need python-dateutil
(``python3-dateutil`` / ``python-dateutil``, usually already installed); without
it a repeating event shows only its first time. Times are shown in this
computer's time zone. A TZID that is not an IANA zone name (some Outlook
exports) is read as this computer's local time.
"""
from __future__ import annotations

import hashlib
import os
import re
import threading
import time
from dataclasses import dataclass, field
from datetime import date, datetime, timedelta, timezone, tzinfo
from pathlib import Path
from typing import Callable, Iterable

from .base import Feed, FeedError, Logger, latin_text
from .fetch import get_bytes

try:  # optional: without it repeating events show only their first time
    from dateutil.rrule import rrulestr as _rrulestr
    from dateutil.rrule import rruleset as _rruleset
except Exception:  # noqa: BLE001 - any import problem means "not available"
    _rrulestr = None
    _rruleset = None

try:
    from zoneinfo import ZoneInfo
except Exception:  # noqa: BLE001
    ZoneInfo = None  # type: ignore[assignment]

REQUEST_TIMEOUT = 20.0
MAX_CALENDAR_BYTES = 8 * 1024 * 1024
MAX_EVENTS_PARSED = 20000
MAX_ITERATIONS = 50000  # occurrences looked at per repeating event before giving up on it
MAX_SOURCES = 8
MIN_FETCH_INTERVAL = 900.0
MAX_FETCH_INTERVAL = 86400.0
RETRY_FIRST = 120.0
EVENTS = 6
TITLE_BYTES = 64
MONTH_HOLD = 600.0  # a month chosen on the display is shown this long
UPCOMING_DAYS = 92
COLORS = 8

_DATE = re.compile(r"(\d{4})(\d{2})(\d{2})")
_DATETIME = re.compile(r"(\d{4})(\d{2})(\d{2})T(\d{2})(\d{2})(\d{2})(Z?)")
_DURATION = re.compile(r"([+-])?P(?:(\d+)W)?(?:(\d+)D)?(?:T(?:(\d+)H)?(?:(\d+)M)?(?:(\d+)S)?)?")
_UNTIL = re.compile(r"(?i)(UNTIL=)([0-9TZ]+)")

Fetch = Callable[[str], bytes]


def source_hash(source: str) -> str:
    """A short name for a calendar link that does not give the link away."""
    return hashlib.sha256(source.encode("utf-8")).hexdigest()[:8]


# -- reading iCalendar text ------------------------------------------------------------


def unfold(text: str) -> list[str]:
    """Content lines with RFC 5545 folding undone."""
    lines: list[str] = []
    for raw in text.replace("\r\n", "\n").replace("\r", "\n").split("\n"):
        if raw[:1] in (" ", "\t") and lines:
            lines[-1] += raw[1:]
        elif raw:
            lines.append(raw)
    return lines


def parse_line(line: str) -> tuple[str, dict[str, str], str] | None:
    """``NAME;PARAM=x;P2="y:z":value`` -> (NAME, {PARAM: x, P2: y:z}, value)."""
    quoted = False
    for index, char in enumerate(line):
        if char == '"':
            quoted = not quoted
        elif char == ":" and not quoted:
            head, value = line[:index], line[index + 1:]
            break
    else:
        return None
    parts: list[str] = []
    current, quoted = "", False
    for char in head:
        if char == '"':
            quoted = not quoted
        if char == ";" and not quoted:
            parts.append(current)
            current = ""
        else:
            current += char
    parts.append(current)
    name = parts[0].strip().upper()
    params: dict[str, str] = {}
    for part in parts[1:]:
        key, _, item = part.partition("=")
        params[key.strip().upper()] = item.strip().strip('"')
    return name, params, value


def unescape(value: str) -> str:
    return re.sub(r"\\([\\;,nN])", lambda match: " " if match.group(1) in "nN" else match.group(1), value)


@dataclass
class Event:
    uid: str = ""
    summary: str = ""
    status: str = ""
    start: object = None  # date or datetime (aware, or naive = this computer's local time)
    end: object = None
    duration: timedelta | None = None
    rrule: str = ""
    rdates: list = field(default_factory=list)
    exdates: list = field(default_factory=list)
    recurrence_id: object = None

    @property
    def all_day(self) -> bool:
        return isinstance(self.start, date) and not isinstance(self.start, datetime)


def _zone(name: str) -> tzinfo | None:
    if not name or ZoneInfo is None:
        return None
    candidates = [name.strip()]
    if "/" in name:  # "/mozilla.org/20050126_1/Europe/London" and similar prefixes
        pieces = name.strip("/").split("/")
        candidates += ["/".join(pieces[-2:]), "/".join(pieces[-3:])]
    for candidate in candidates:
        try:
            return ZoneInfo(candidate)
        except Exception:  # noqa: BLE001 - not an IANA name
            continue
    return None


def parse_moment(value: str, params: dict[str, str]) -> object:
    """A DATE (-> date) or DATE-TIME (-> aware datetime, or naive for floating / unknown zones)."""
    value = value.strip()
    if params.get("VALUE", "").upper() == "DATE" or (len(value) == 8 and _DATE.fullmatch(value)):
        match = _DATE.fullmatch(value)
        if match is None:
            return None
        try:
            return date(int(match.group(1)), int(match.group(2)), int(match.group(3)))
        except ValueError:
            return None
    match = _DATETIME.fullmatch(value)
    if match is None:
        return None
    try:
        moment = datetime(*(int(match.group(index)) for index in range(1, 7)))
    except ValueError:
        return None
    if match.group(7):
        return moment.replace(tzinfo=timezone.utc)
    zone = _zone(params.get("TZID", ""))
    return moment.replace(tzinfo=zone) if zone is not None else moment


def parse_moments(value: str, params: dict[str, str]) -> list:
    return [moment for moment in (parse_moment(item, params) for item in value.split(",")) if moment is not None]


def parse_duration(value: str) -> timedelta | None:
    match = _DURATION.fullmatch(value.strip())
    if match is None or not any(match.groups()[1:]):
        return None
    weeks, days, hours, minutes, seconds = (int(part or 0) for part in match.groups()[1:])
    span = timedelta(weeks=weeks, days=days, hours=hours, minutes=minutes, seconds=seconds)
    return -span if match.group(1) == "-" else span


def parse_calendar(text: str) -> list[Event]:
    """Every VEVENT of an iCalendar text (alarms and other components ignored)."""
    events: list[Event] = []
    stack: list[str] = []
    event: Event | None = None
    for line in unfold(text):
        parsed = parse_line(line)
        if parsed is None:
            continue
        name, params, value = parsed
        if name == "BEGIN":
            stack.append(value.strip().upper())
            if stack[-1] == "VEVENT":
                event = Event()
            continue
        if name == "END":
            component = value.strip().upper()
            if component == "VEVENT" and event is not None and stack and stack[-1] == "VEVENT":
                if event.start is not None:
                    events.append(event)
                    if len(events) >= MAX_EVENTS_PARSED:
                        break
                event = None
            if stack and stack[-1] == component:
                stack.pop()
            continue
        if event is None or not stack or stack[-1] != "VEVENT":
            continue  # inside VALARM, VTIMEZONE, ... or outside any event
        if name == "UID":
            event.uid = value.strip()
        elif name == "SUMMARY":
            event.summary = unescape(value)
        elif name == "STATUS":
            event.status = value.strip().upper()
        elif name == "DTSTART":
            event.start = parse_moment(value, params)
        elif name == "DTEND":
            event.end = parse_moment(value, params)
        elif name == "DURATION":
            event.duration = parse_duration(value)
        elif name == "RRULE":
            event.rrule = value.strip()
        elif name == "RDATE" and params.get("VALUE", "").upper() != "PERIOD":
            event.rdates += parse_moments(value, params)
        elif name == "EXDATE":
            event.exdates += parse_moments(value, params)
        elif name == "RECURRENCE-ID":
            event.recurrence_id = parse_moment(value, params)
    return events


# -- occurrences ---------------------------------------------------------------------


@dataclass(frozen=True)
class Occurrence:
    title: str
    start: int  # epoch seconds
    end: int | None
    all_day: bool
    first_day: date  # local dates the occurrence covers: first_day .. last_day
    last_day: date
    color: int


def _local_midnight(day: date) -> int:
    return int(time.mktime((day.year, day.month, day.day, 0, 0, 0, 0, 0, -1)))


def _epoch(moment: datetime) -> int:
    return int(moment.timestamp())  # naive = this computer's local time


def _local_date(epoch: int) -> date:
    return datetime.fromtimestamp(epoch).date()


def _as_rule_time(moment: object, start: object) -> object:
    """``moment`` in the same form as the event's start, so the two compare (dateutil needs that)."""
    if isinstance(start, datetime) and start.tzinfo is not None:
        if isinstance(moment, datetime):
            return moment if moment.tzinfo is not None else moment.replace(tzinfo=start.tzinfo)
        return datetime.combine(moment, start.timetz())
    if isinstance(moment, datetime):
        if moment.tzinfo is not None:
            moment = moment.astimezone().replace(tzinfo=None)
        return moment if isinstance(start, datetime) else datetime.combine(moment.date(), datetime.min.time())
    if isinstance(start, datetime):
        return datetime.combine(moment, start.time())
    return datetime.combine(moment, datetime.min.time())


def _normalise_until(rule: str, start: object) -> str:
    """dateutil wants UNTIL in UTC for a zoned start and without a zone for a floating one."""

    def replace(match: re.Match) -> str:
        text = match.group(2).upper()
        moment = parse_moment(text, {})
        if moment is None:
            return match.group(0)
        if isinstance(start, datetime) and start.tzinfo is not None:
            if not isinstance(moment, datetime):
                moment = datetime.combine(moment, datetime.max.time().replace(microsecond=0), start.tzinfo)
            elif moment.tzinfo is None:
                moment = moment.replace(tzinfo=start.tzinfo)
            return match.group(1) + moment.astimezone(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
        if not isinstance(moment, datetime):
            moment = datetime.combine(moment, datetime.max.time().replace(microsecond=0))
        elif moment.tzinfo is not None:
            moment = moment.astimezone().replace(tzinfo=None)
        return match.group(1) + moment.strftime("%Y%m%dT%H%M%S")

    return _UNTIL.sub(replace, rule)


def _instance_key(moment: object, all_day: bool) -> object:
    if all_day or not isinstance(moment, datetime):
        return moment.date() if isinstance(moment, datetime) else moment
    return _epoch(moment)


def _span(event: Event) -> timedelta | None:
    if event.end is not None and type(event.end) is type(event.start):
        try:
            span = event.end - event.start  # type: ignore[operator]
        except TypeError:
            span = None
        if span is not None and span >= timedelta(0):
            return span
    if event.duration is not None and event.duration >= timedelta(0):
        return event.duration
    return timedelta(days=1) if event.all_day else None


def _occurrence(start: object, span: timedelta | None, all_day: bool, title: str, color: int) -> Occurrence:
    if all_day:
        first = start.date() if isinstance(start, datetime) else start
        days = max(1, (span or timedelta(days=1)).days)
        last = first + timedelta(days=days - 1)
        return Occurrence(title, _local_midnight(first), _local_midnight(last + timedelta(days=1)), True,
                          first, last, color)
    begin = _epoch(start)  # type: ignore[arg-type]
    end = None if span is None else _epoch(start + span)  # type: ignore[operator]
    first = _local_date(begin)
    last = first if end is None or end <= begin else _local_date(end - 1)
    return Occurrence(title, begin, end, False, first, last, color)


class Expander:
    """Occurrences of parsed events inside a time window."""

    def __init__(self, logger: Logger | None = None) -> None:
        self._log = logger
        self.warned: set[str] = set()

    def _warn(self, key: str, text: str) -> None:
        if key not in self.warned:
            self.warned.add(key)
            if self._log is not None:
                self._log(text)

    def occurrences(self, events: Iterable[Event], color: int, low: int, high: int) -> list[Occurrence]:
        """Occurrences overlapping [low, high) (epoch seconds)."""
        events = [event for event in events if event.status != "CANCELLED" or event.recurrence_id is not None]
        overrides: dict[tuple[str, object], Event] = {}
        for event in events:
            if event.recurrence_id is not None and event.uid:
                overrides[(event.uid, _instance_key(event.recurrence_id, event.all_day))] = event
        found: list[Occurrence] = []
        for event in events:
            title = latin_text(event.summary, TITLE_BYTES, "Event")
            if event.recurrence_id is not None:
                if event.status != "CANCELLED":
                    self._add(found, event.start, _span(event), event.all_day, title, color, low, high)
                continue
            if not event.rrule and not event.rdates:
                self._add(found, event.start, _span(event), event.all_day, title, color, low, high)
                continue
            for start in self._starts(event, low, high):
                if (event.uid, _instance_key(start, event.all_day)) in overrides:
                    continue  # this one was moved, changed or cancelled
                self._add(found, start, _span(event), event.all_day, title, color, low, high)
        return found

    def _add(self, found: list, start: object, span, all_day: bool, title: str, color: int,
             low: int, high: int) -> None:
        try:
            item = _occurrence(start, span, all_day, title, color)
        except (OverflowError, OSError, ValueError, TypeError):
            return
        finish = item.end if item.end is not None else item.start + 1
        if finish > low and item.start < high:
            found.append(item)

    def _starts(self, event: Event, low: int, high: int) -> list:
        """Start times of a repeating event that can overlap [low, high)."""
        if _rrulestr is None or _rruleset is None:
            self._warn("dateutil", "Info feed calendar: python-dateutil is not installed, so repeating "
                                   "events show only their first time")
            return [event.start]
        anchor = _as_rule_time(event.start, event.start)
        try:
            rules = _rruleset()
            if event.rrule:
                rules.rrule(_rrulestr(_normalise_until(event.rrule, event.start), dtstart=anchor))
            else:
                rules.rdate(anchor)
            for moment in event.rdates:
                rules.rdate(_as_rule_time(moment, event.start))
            for moment in event.exdates:
                rules.exdate(_as_rule_time(moment, event.start))
        except Exception as error:  # noqa: BLE001 - an odd rule: show the first time only
            self._warn(f"rule {error}", f"Info feed calendar: a repeating event's rule is not understood "
                                        f"({type(error).__name__}); showing its first time only")
            return [event.start]
        span = _span(event) or timedelta(0)
        earliest = low - int(span.total_seconds()) - 86400
        starts = []
        try:
            for count, moment in enumerate(rules):
                if count >= MAX_ITERATIONS:
                    self._warn("iterations", "Info feed calendar: an event repeats too often to show it all")
                    break
                value = _epoch(moment)
                if value >= high:
                    break
                if value >= earliest:
                    starts.append(moment if not event.all_day else moment.date())
        except Exception as error:  # noqa: BLE001
            self._warn(f"iterate {error}", f"Info feed calendar: a repeating event could not be expanded "
                                           f"({type(error).__name__})")
        return starts


# -- the message ---------------------------------------------------------------------


def month_bounds(month: int) -> tuple[date, date]:
    year, number = divmod(month, 100)
    first = date(year, number, 1)
    following = date(year + (number == 12), 1 if number == 12 else number + 1, 1)
    return first, following


def yyyymmdd(day: date) -> int:
    return day.year * 10000 + day.month * 100 + day.day


def build_calendar(occurrences: list[Occurrence], *, now: float, month: int, updated: int,
                   calendars: int = 0) -> dict:
    today = datetime.fromtimestamp(now).date()
    current = today.year * 100 + today.month
    first, following = month_bounds(month)
    days: set[int] = set()
    for item in occurrences:
        day = max(item.first_day, first)
        while day <= item.last_day and day < following:
            days.add(day.day)
            day += timedelta(days=1)
    order = sorted(occurrences, key=lambda item: (item.start, not item.all_day, item.title, item.color))
    if month == current:
        chosen = [item for item in order if (item.end if item.end is not None else item.start + 1) > now]
    else:
        chosen = [item for item in order if item.last_day >= first and item.first_day < following]
    events = []
    seen: set[tuple] = set()
    for item in chosen:
        key = (item.title, item.start, item.end, item.all_day)
        if key in seen:
            continue  # the same event in two calendars
        seen.add(key)
        entry = {"title": item.title, "date": yyyymmdd(item.first_day), "start": max(0, item.start)}
        if item.end is not None and item.end >= item.start:
            entry["end"] = item.end
        entry["allDay"] = item.all_day
        entry["color"] = item.color % COLORS
        events.append(entry)
        if len(events) == EVENTS:
            break
    return {
        "updated": max(0, int(updated)),
        "today": yyyymmdd(today),
        "month": month,
        "eventDays": sorted(days),
        "events": events,
        # How many calendars are set up: 0 lets the display say "not set up" instead of "no events".
        "calendars": max(0, min(MAX_SOURCES, int(calendars))),
    }


# -- the feed ------------------------------------------------------------------------


@dataclass
class _Source:
    name: str  # short hash for the log
    events: list | None = None  # last good parse
    next_fetch: float = 0.0
    failures: int = 0
    fetched_at: float = 0.0  # wall clock of the last good fetch
    error: str = ""


def _source_location(text: str) -> tuple[str, str] | None:
    """('https', url) or ('file', path) for a calendar entry; None for anything else."""
    value = text.strip()
    if value.lower().startswith("webcal://"):
        value = "https://" + value[len("webcal://"):]
    if value.lower().startswith("https://"):
        return "https", value
    if value.lower().startswith("file://"):
        value = value[len("file://"):]
    value = os.path.expanduser(value)
    if os.path.isabs(value):
        return "file", value
    return None


class CalendarFeed(Feed):
    kind = "calendar"
    DEFAULTS = {"enabled": True, "ics_urls": [], "interval_seconds": 900}
    interval = 60.0  # the grid and "next events" follow the clock; links are fetched less often
    jitter = 0.0
    retry_initial = 60.0
    retry_max = 900.0
    refresh_gap = 10.0
    slow_after = 60.0

    def __init__(
        self,
        logger: Logger | None = None,
        *,
        fetch: Fetch | None = None,
        wall: Callable[[], float] = time.time,
        clock: Callable[[], float] = time.monotonic,
    ) -> None:
        super().__init__(logger)
        self._fetch: Fetch = fetch or (lambda url: get_bytes(
            url, timeout=REQUEST_TIMEOUT, max_bytes=MAX_CALENDAR_BYTES, accept="text/calendar"))
        self._wall = wall
        self._clock = clock
        self._lock = threading.Lock()
        self._sources: dict[str, _Source] = {}
        self._entries: list[str] = []
        self._month: tuple[int, float] | None = None  # (yyyymm, chosen at) from the display
        self._since = int(wall())
        self._expander = Expander(self._log)
        self.fetch_interval = 900.0
        self.configure(self.settings)

    def configure(self, settings: dict) -> None:
        self.settings = settings
        self.fetch_interval = self._number_setting("interval_seconds", MIN_FETCH_INTERVAL, MAX_FETCH_INTERVAL)
        values = settings.get("ics_urls")
        entries: list[str] = []
        if isinstance(values, str):
            values = [values]
        if isinstance(values, list):
            for value in values:
                if isinstance(value, str) and value.strip() and value.strip() not in entries:
                    entries.append(value.strip())
        if len(entries) > MAX_SOURCES:
            self._log(f"Info feed calendar: only the first {MAX_SOURCES} calendars are used")
            entries = entries[:MAX_SOURCES]
        with self._lock:
            self._entries = entries
            self._sources = {entry: self._sources.get(entry) or _Source(source_hash(entry)) for entry in entries}

    # -- display requests --------------------------------------------------------------

    def handle_action(self, verb: str, args: tuple[str, ...], locked: bool) -> str | None:
        if verb != "month":
            return None
        if len(args) != 1 or not re.fullmatch(r"\d{6}", args[0]):
            return "not_found"
        month = int(args[0])
        if not 1970 <= month // 100 <= 9999 or not 1 <= month % 100 <= 12:
            return "not_found"
        with self._lock:
            self._month = (month, self._clock())
        return "performed"

    def shown_month(self, today: date) -> int:
        current = today.year * 100 + today.month
        with self._lock:
            chosen = self._month
            if chosen is not None and self._clock() - chosen[1] >= MONTH_HOLD:
                self._month = chosen = None
        return current if chosen is None else chosen[0]

    # -- collecting --------------------------------------------------------------------

    def _load(self, entry: str, source: _Source) -> None:
        """Fetch one calendar when it is due; keep the last good copy when that fails."""
        now = self._clock()
        if source.events is not None and now < source.next_fetch:
            return
        if source.events is None and source.failures and now < source.next_fetch:
            return
        location = _source_location(entry)
        try:
            if location is None:
                raise FeedError("it is neither an https link nor a file path")
            if location[0] == "https":
                body = self._fetch(location[1])
            else:
                path = Path(location[1])
                if path.stat().st_size > MAX_CALENDAR_BYTES:
                    raise FeedError("the file is too large")
                body = path.read_bytes()
            text = body.decode("utf-8", errors="replace")
            if "BEGIN:VCALENDAR" not in text[:4096].upper():
                raise FeedError("the answer is not an iCalendar file")
            events = parse_calendar(text)
        except (FeedError, OSError, ValueError) as error:
            source.failures += 1
            source.next_fetch = now + min(self.fetch_interval, RETRY_FIRST * 2 ** min(source.failures - 1, 8))
            message = str(error) if isinstance(error, FeedError) else type(error).__name__
            if message != source.error:
                source.error = message
                kept = " (showing the last good copy)" if source.events is not None else ""
                self._log(f"Info feed calendar: calendar {source.name} could not be read: {message}{kept}")
            return
        if source.error:
            self._log(f"Info feed calendar: calendar {source.name} works again")
        source.error = ""
        source.failures = 0
        source.events = events
        source.fetched_at = self._wall()
        source.next_fetch = now + self.fetch_interval

    def collect(self) -> dict:
        with self._lock:
            entries = list(self._entries)
            sources = dict(self._sources)
        for entry in entries:
            self._load(entry, sources[entry])
        now = self._wall()
        today = datetime.fromtimestamp(now).date()
        month = self.shown_month(today)
        loaded = [(index, sources[entry]) for index, entry in enumerate(entries) if sources[entry].events is not None]
        if entries and not loaded:
            raise FeedError("no calendar could be read yet")
        first, following = month_bounds(month)
        low = min(_local_midnight(first), int(now))
        high = max(_local_midnight(following), int(now) + UPCOMING_DAYS * 86400)
        occurrences: list[Occurrence] = []
        for index, source in loaded:
            occurrences += self._expander.occurrences(source.events or [], index % COLORS, low, high)
        updated = min(source.fetched_at for _, source in loaded) if loaded else self._since
        return build_calendar(occurrences, now=now, month=month, updated=int(updated), calendars=len(entries))
