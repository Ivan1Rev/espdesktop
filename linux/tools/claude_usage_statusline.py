#!/usr/bin/env python3
"""Claude Code status line that also hands your plan usage to the EspDesktop companion.

Claude Code runs a status-line command after each reply and passes it a JSON
object on stdin. For claude.ai subscribers that object has ``rate_limits``
(the 5-hour session window and the 7-day window, each with
``used_percentage`` and ``resets_at``), from the first reply of a session on.

This script:

* saves the complete ``rate_limits`` object it received, plus the time, to
  ``$XDG_CACHE_HOME/espdesktop-companion/claude-usage.json`` (default
  ``~/.cache/...``; file mode 0600, written atomically, only when it changed).
  Nothing else from the input is kept: it also holds paths and session details.
* prints one short line for Claude Code to show, e.g. ``5h 42% · week 68%``.

It never fails and never hangs: any problem prints nothing and exits 0, and it
gives up after one second. Add it to ``~/.claude/settings.json``:

    "statusLine": {"type": "command",
                   "command": "python3 -I /path/to/linux/tools/claude_usage_statusline.py"}

The companion's ``claude_usage`` feed reads the saved file. Nothing is sent
anywhere by this script.
"""
import json
import os
import signal
import sys
import tempfile
import time

MAX_INPUT_BYTES = 1_048_576
MAX_SAVED_BYTES = 16_384
FILENAME = "claude-usage.json"
VERSION = 1


def cache_path():
    base = os.environ.get("XDG_CACHE_HOME") or os.path.join(os.path.expanduser("~"), ".cache")
    return os.path.join(base, "espdesktop-companion", FILENAME)


def _give_up(signum, frame):  # noqa: ARG001 - signal handler signature
    raise TimeoutError


def _percent(window):
    if not isinstance(window, dict):
        return None
    value = window.get("used_percentage")
    if isinstance(value, bool) or not isinstance(value, (int, float)) or value != value:
        return None
    return max(0, min(100, int(value + 0.5)))


def status_text(limits):
    parts = []
    for key, label in (("five_hour", "5h"), ("seven_day", "week")):
        value = _percent(limits.get(key))
        if value is not None:
            parts.append(f"{label} {value}%")
    return " · ".join(parts)


def save(limits, path, now):
    """Write {"version", "written_at", "rate_limits"} atomically, 0600. Skipped when unchanged."""
    try:
        with open(path, encoding="utf-8") as handle:
            old = json.loads(handle.read(MAX_SAVED_BYTES + 1))
        if isinstance(old, dict) and old.get("rate_limits") == limits:
            return False
    except (OSError, ValueError):
        pass
    text = json.dumps({"version": VERSION, "written_at": int(now), "rate_limits": limits},
                      separators=(",", ":"), ensure_ascii=True)
    if len(text) > MAX_SAVED_BYTES:
        return False
    folder = os.path.dirname(path)
    os.makedirs(folder, mode=0o700, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(prefix=".claude-usage-", dir=folder)  # mode 0600
    try:
        with os.fdopen(descriptor, "w", encoding="utf-8") as handle:
            handle.write(text)
        os.chmod(temporary, 0o600)
        os.replace(temporary, path)
    except BaseException:
        try:
            os.unlink(temporary)
        except OSError:
            pass
        raise
    return True


def main(stdin=None, path=None, now=None):
    data = json.loads((stdin or sys.stdin).read(MAX_INPUT_BYTES))
    limits = data.get("rate_limits") if isinstance(data, dict) else None
    if not isinstance(limits, dict):
        return ""
    save(limits, path or cache_path(), time.time() if now is None else now)
    return status_text(limits)


if __name__ == "__main__":
    line = ""
    try:
        if hasattr(signal, "SIGALRM"):
            signal.signal(signal.SIGALRM, _give_up)
            signal.alarm(1)
        line = main()
    except BaseException:  # noqa: BLE001 - a status line must never fail
        line = ""
    finally:
        if hasattr(signal, "SIGALRM"):
            try:
                signal.alarm(0)
            except BaseException:  # noqa: BLE001
                pass
    try:
        if line:
            sys.stdout.buffer.write((line + "\n").encode("utf-8"))
            sys.stdout.flush()
    except BaseException:  # noqa: BLE001
        pass
    sys.exit(0)
