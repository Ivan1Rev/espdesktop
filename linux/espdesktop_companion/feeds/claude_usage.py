"""Claude usage feed (``info.claude_usage``): how much of your Claude plan is used.

Source: the file ``linux/tools/claude_usage_statusline.py`` writes when Claude
Code runs it as its status line (see linux/README.md for the one setting to
add). Claude Code hands a status line the plan's ``rate_limits`` (documented:
``five_hour`` and ``seven_day``, each ``used_percentage`` and ``resets_at``) for
claude.ai subscribers, after the first reply of a session. The script saves
that object; this feed only reads the saved file. It never reads Claude Code's
credentials, never calls any Anthropic service and never runs ``claude``.

* ``session``: ``five_hour``; ``week``: ``seven_day``.
* The per-model weekly bar (``model_week``, labelled ``model_label``, default
  "Fable") is published only when the saved object has a window for it. Claude
  Code does not document one, so this is UNOFFICIAL and best effort: the window
  key is ``model_key`` when set, otherwise ``seven_day_<model_label in lower
  case>`` (``seven_day_fable``). When it is absent the display says "Not
  available" for that row.
* A window whose ``resets_at`` has passed is dropped (its numbers no longer
  hold), as is everything saved more than eight days ago.

feeds.json section:

    "claude_usage": {"enabled": true, "usage_file": "", "model_label": "Fable",
                     "model_key": ""}

``usage_file``: where the status-line script saves (default
``~/.cache/espdesktop-companion/claude-usage.json``). The file is looked at
every 15 seconds; an unchanged file is not read again.
"""
from __future__ import annotations

import json
import os
import re
import time
from pathlib import Path
from typing import Callable

from .base import Feed, Logger, latin_text, whole

FILENAME = "claude-usage.json"
MAX_FILE_BYTES = 65536
MAX_AGE_SECONDS = 8 * 86400
LABEL_BYTES = 24
MAX_EPOCH = 0xFFFFFFFF
_KEY = re.compile(r"[a-z0-9_]{1,48}")

WINDOWS = (("five_hour", "session"), ("seven_day", "week"))


def default_usage_file() -> Path:
    base = os.environ.get("XDG_CACHE_HOME")
    root = Path(base) if base else Path.home() / ".cache"
    return root / "espdesktop-companion" / FILENAME


def model_key_for(label: str, configured: object) -> str:
    """The rate_limits key of the per-model weekly window."""
    if isinstance(configured, str) and _KEY.fullmatch(configured.strip()):
        return configured.strip()
    slug = re.sub(r"[^a-z0-9]+", "_", label.lower()).strip("_")
    return f"seven_day_{slug}" if slug else ""


def _window(value: object, now: float) -> tuple[int, int | None] | None:
    """(percent, resets_at or None) of one rate-limit window; None when unusable or over."""
    if not isinstance(value, dict):
        return None
    used = whole(value.get("used_percentage"), 0, 100)
    if used is None:
        return None
    resets = value.get("resets_at")
    if isinstance(resets, bool) or not isinstance(resets, (int, float)) or not 0 < resets <= MAX_EPOCH:
        return used, None
    if resets <= now:
        return None  # the window has reset: its numbers no longer hold
    return used, int(resets)


def build_usage(saved: object, *, now: float, model_label: str, model_key: str, fallback_updated: int) -> dict:
    """The ``info.claude_usage`` fields from the saved status-line file (or nothing known)."""
    fields: dict = {"updated": max(0, min(MAX_EPOCH, int(fallback_updated)))}
    if not isinstance(saved, dict):
        return fields
    written = saved.get("written_at")
    if isinstance(written, bool) or not isinstance(written, (int, float)) or not 0 < written <= MAX_EPOCH:
        return fields
    if now - written > MAX_AGE_SECONDS:
        return fields
    fields["updated"] = int(written)
    limits = saved.get("rate_limits")
    if not isinstance(limits, dict):
        return fields
    for key, prefix in WINDOWS:
        window = _window(limits.get(key), now)
        if window is not None:
            fields[f"{prefix}Percent"] = window[0]
            if window[1] is not None:
                fields[f"{prefix}ResetsAt"] = window[1]
    if model_key and model_label:
        window = _window(limits.get(model_key), now)
        if window is not None:
            fields["modelWeekLabel"] = model_label
            fields["modelWeekPercent"] = window[0]
            if window[1] is not None:
                fields["modelWeekResetsAt"] = window[1]
    return fields


class ClaudeUsageFeed(Feed):
    kind = "claude_usage"
    DEFAULTS = {"enabled": True, "usage_file": "", "model_label": "Fable", "model_key": ""}
    interval = 15.0  # how often the file's time stamp is looked at
    jitter = 0.0
    retry_initial = 15.0
    retry_max = 300.0
    refresh_gap = 2.0
    slow_after = 10.0

    def __init__(self, logger: Logger | None = None, *, wall: Callable[[], float] = time.time) -> None:
        super().__init__(logger)
        self._wall = wall
        self._since = int(wall())  # "updated" while nothing is known: stays put, so nothing is re-sent
        self._stamp: tuple | None = None
        self._saved: object = None
        self._problem = ""
        self._model_seen = ""
        self.path = default_usage_file()
        self.model_label = "Fable"
        self.model_key = "seven_day_fable"
        self.configure(self.settings)

    def configure(self, settings: dict) -> None:
        self.settings = settings
        value = settings.get("usage_file")
        self.path = Path(os.path.expanduser(value.strip())) if isinstance(value, str) and value.strip() \
            else default_usage_file()
        self.model_label = latin_text(settings.get("model_label"), LABEL_BYTES, "Fable")
        self.model_key = model_key_for(self.model_label, settings.get("model_key"))
        self._stamp = None

    def _read(self) -> object:
        """The saved file, read again only when it changed. Missing or unreadable: None."""
        try:
            status = self.path.stat()
        except OSError:
            self._stamp, self._saved = None, None
            return None
        stamp = (status.st_mtime_ns, status.st_size)
        if stamp == self._stamp:
            return self._saved
        self._stamp = stamp
        problem = ""
        try:
            if status.st_size > MAX_FILE_BYTES:
                raise ValueError("it is too large")
            with self.path.open("rb") as handle:
                self._saved = json.loads(handle.read(MAX_FILE_BYTES + 1).decode("utf-8"))
        except (OSError, ValueError) as error:
            self._saved = None
            problem = str(error) if isinstance(error, ValueError) and "large" in str(error) else "it cannot be read"
        if problem != self._problem:
            self._problem = problem
            if problem:
                self._log(f"Info feed claude_usage: the usage file is not used ({problem})")
        return self._saved

    def collect(self) -> dict:
        saved = self._read()
        fields = build_usage(saved, now=self._wall(), model_label=self.model_label, model_key=self.model_key,
                             fallback_updated=self._since)
        if "modelWeekPercent" in fields and self._model_seen != self.model_key:
            self._model_seen = self.model_key
            self._log(f"Info feed claude_usage: the {self.model_label} bar comes from rate_limits.{self.model_key}")
        return fields
