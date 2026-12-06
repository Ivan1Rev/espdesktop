"""feeds.json: the user's settings for the info feeds.

The file lives next to the companion's config.json
(``~/.config/espdesktop-companion/feeds.json``) and holds one section per feed:

    {"version": 1, "weather": {"enabled": true, "label": "London", ...}, ...}

It is written with the defaults the first time the companion starts, and a
section is added when a feed is new. Apart from that the file belongs to the
user: values and keys the companion does not know are never changed or
removed, a file that is not valid JSON is left alone (the defaults apply until
it is fixed), and edits are picked up while the companion runs.
"""
from __future__ import annotations

import copy
import json
import os
import tempfile
from pathlib import Path

from .base import Logger, default_log

FILENAME = "feeds.json"
VERSION = 1
MAX_BYTES = 262144


def _merged(defaults: dict, values: object) -> dict:
    """``defaults`` with the user's values laid over them (nested sections merge)."""
    result = copy.deepcopy(defaults)
    if not isinstance(values, dict):
        return result
    for key, value in values.items():
        if isinstance(value, dict) and isinstance(result.get(key), dict):
            result[key] = _merged(result[key], value)
        else:
            result[key] = copy.deepcopy(value)
    return result


class FeedsConfig:
    def __init__(self, path: str | os.PathLike[str], logger: Logger | None = None) -> None:
        self.path = Path(path)
        self._log: Logger = logger or default_log
        self._defaults: dict[str, dict] = {}
        self._data: dict = {}
        self._stamp: tuple[int, int] | None = None  # (mtime_ns, size) of the file as last read
        self._loaded = False
        self._broken = False  # the file exists but cannot be used; never write over it
        self._complained = ""

    @property
    def loaded(self) -> bool:
        return self._loaded

    def register(self, kind: str, defaults: dict) -> None:
        """Declare a feed's section and its default values."""
        self._defaults[kind] = copy.deepcopy(defaults)

    def section(self, kind: str) -> dict:
        """The feed's settings: its defaults with the user's values laid over them.

        ``"weather": false`` is short for ``"weather": {"enabled": false}``.
        """
        values = self._data.get(kind)
        if values is False:
            values = {"enabled": False}
        return _merged(self._defaults.get(kind, {}), values)

    # -- reading -----------------------------------------------------------------

    def load(self, create: bool = True) -> None:
        """Read the file; create it, or add the sections of new feeds, when needed.

        With ``create`` false nothing is ever written (a missing file just means defaults).
        """
        self._loaded = True
        self._read()
        if self._broken or not create:
            return
        # Only a section that is absent is added; whatever the user put there stays.
        missing = [kind for kind in self._defaults if kind not in self._data]
        if self._stamp is not None and not missing:
            return
        data = dict(self._data)
        data.setdefault("version", VERSION)
        for kind in missing:
            data[kind] = copy.deepcopy(self._defaults[kind])
        if self._write(data):
            created = self._stamp is None
            self._data = data
            self._stamp = self._stat()
            self._log(f"Info feeds: {'created' if created else 'added ' + ', '.join(missing) + ' to'} {self.path}")

    def reload_if_changed(self) -> bool:
        """Re-read the file when it changed on disk. True when the settings may differ now."""
        if not self._loaded or self._stat() == self._stamp:
            return False
        before = self._data
        self._read()
        return self._data != before

    def _stat(self) -> tuple[int, int] | None:
        try:
            status = self.path.stat()
        except OSError:
            return None
        return status.st_mtime_ns, status.st_size

    def _read(self) -> None:
        stamp = self._stat()
        self._stamp = stamp
        self._broken = False
        if stamp is None:
            self._data = {}
            return
        problem = ""
        data: object = None
        try:
            if stamp[1] > MAX_BYTES:
                problem = "is too large"
            else:
                data = json.loads(self.path.read_text(encoding="utf-8"))
                if not isinstance(data, dict):
                    problem = "does not hold a JSON object"
        except (OSError, ValueError) as error:
            problem = f"cannot be read ({error})"
        if problem:
            self._broken = True
            self._data = {}
            if problem != self._complained:
                self._complained = problem
                self._log(f"Info feeds: {self.path} {problem}; using the default settings until it is fixed")
            return
        if self._complained:
            self._complained = ""
            self._log(f"Info feeds: {self.path} is readable again")
        self._data = data  # type: ignore[assignment]

    # -- writing -----------------------------------------------------------------

    def set(self, kind: str, key: str, value: object) -> bool:
        """Save one value (a choice made on the display). Everything else in the file is kept."""
        if not self._loaded:
            self.load()
        if self._stat() != self._stamp:
            self._read()  # the user edited the file meanwhile: keep those edits
        if self._broken:
            return False
        data = copy.deepcopy(self._data)
        data.setdefault("version", VERSION)
        section = data.get(kind)
        if kind in data and not isinstance(section, dict):
            return False  # the user replaced the section with something else: leave it
        if section is None:
            section = copy.deepcopy(self._defaults.get(kind, {}))
            data[kind] = section
        if key in section and section[key] == value:
            return True
        section[key] = copy.deepcopy(value)
        if not self._write(data):
            return False
        self._data = data
        self._stamp = self._stat()
        return True

    def _write(self, data: dict) -> bool:
        try:
            self.path.parent.mkdir(parents=True, exist_ok=True)
            try:
                self.path.parent.chmod(0o700)
            except OSError:
                pass
            text = json.dumps(data, indent=2, ensure_ascii=False) + "\n"
            descriptor, temporary = tempfile.mkstemp(prefix=".feeds-", dir=self.path.parent)
            try:
                with os.fdopen(descriptor, "w", encoding="utf-8") as handle:
                    handle.write(text)
                    handle.flush()
                    os.fsync(handle.fileno())
                os.chmod(temporary, 0o600)  # later feeds keep private calendar links here
                os.replace(temporary, self.path)
            except BaseException:
                try:
                    os.unlink(temporary)
                except OSError:
                    pass
                raise
            return True
        except (OSError, TypeError, ValueError) as error:
            self._log(f"Info feeds: could not write {self.path}: {error}")
            return False
