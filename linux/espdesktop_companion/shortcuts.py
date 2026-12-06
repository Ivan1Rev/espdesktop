"""Keyboard shortcut cards: key parsing, preset catalogue and replay via ydotool.

The display only ever sends key identifiers (``shortcut.control+t``), never
text or command lines. As on Windows, Command and Control both map to Ctrl and
Option maps to Alt, so presets written for either platform keep working.
"""
from __future__ import annotations

import json
import os
import re
import shutil
import signal
import subprocess
import sys
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

from . import hyprland, keymap
from .catalogue import DesktopApp
from .protocol import ROOT, bound, clean_label, utf8_length

SCOPED_PREFIX = "shortcut.scoped."
PREFIX = "shortcut."

KEY_LEFTCTRL = 29
KEY_LEFTALT = 56
KEY_LEFTSHIFT = 42

_MODIFIERS = {"command": KEY_LEFTCTRL, "control": KEY_LEFTCTRL, "option": KEY_LEFTALT, "shift": KEY_LEFTSHIFT}

# Linux input event codes (linux/input-event-codes.h) at their US positions.
# ydotool sends raw codes; on Hyprland, localize() moves letters and
# punctuation to the keys that type them on the active layout.
_LETTERS = dict(zip(
    "abcdefghijklmnopqrstuvwxyz",
    (30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50, 49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44),
))
_DIGITS = {"1": 2, "2": 3, "3": 4, "4": 5, "5": 6, "6": 7, "7": 8, "8": 9, "9": 10, "0": 11}
_NAMED = {
    "space": 57, "enter": 28, "return": 28, "tab": 15, "escape": 1,
    "delete": 14, "backspace": 14, "forwarddelete": 111,
    "left": 105, "right": 106, "up": 103, "down": 108,
    "home": 102, "end": 107, "pageup": 104, "pagedown": 109,
    "keycomma": 51, "keyperiod": 52, "keyslash": 53, "keysemicolon": 39, "keyquote": 40,
    "keybackslash": 43, "keyminus": 12, "keyequal": 13, "keybracketleft": 26,
    "keybracketright": 27, "keybackquote": 41,
}
_SCOPED_ONLY = {
    "insert": 110,
    "keypad0": 82, "keypad1": 79, "keypad2": 80, "keypad3": 81, "keypad4": 75,
    "keypad5": 76, "keypad6": 77, "keypad7": 71, "keypad8": 72, "keypad9": 73,
    "keypadplus": 78, "keypadminus": 74, "keypadmultiply": 55, "keypaddivide": 98,
    "keypaddecimal": 83, "keypadequal": 117, "keypadenter": 96,
}
_FUNCTION_KEYS = {f"f{n}": code for n, code in zip(range(1, 11), range(59, 69))}
_FUNCTION_KEYS.update({"f11": 87, "f12": 88})
_FUNCTION_KEYS.update({f"f{n}": 170 + n for n in range(13, 21)})  # KEY_F13 = 183

# Single keys the firmware sends without a modifier outside an app subpage.
_UNSCOPED_PLAIN = {"tab", "escape", "left", "right", "up", "down", "space", "f6", *"123456789"}
_ALIASES = {"claude-escape": "escape", "escape-twice": "escape~escape"}

_F1_TO_F12 = set(range(59, 69)) | {87, 88}

# Keys whose character depends on the layout: US code -> XKB keysym name.
# Digits stay on the number row, as apps read Ctrl+number by position.
_LAYOUT_LETTERS = {code: letter for letter, code in _LETTERS.items()}
_LAYOUT_SYMBOLS = {
    _NAMED["keycomma"]: "comma", _NAMED["keyperiod"]: "period", _NAMED["keyslash"]: "slash",
    _NAMED["keysemicolon"]: "semicolon", _NAMED["keyquote"]: "apostrophe",
    _NAMED["keybackslash"]: "backslash", _NAMED["keyminus"]: "minus", _NAMED["keyequal"]: "equal",
    _NAMED["keybracketleft"]: "bracketleft", _NAMED["keybracketright"]: "bracketright",
    _NAMED["keybackquote"]: "grave",
}


def _key_code(key: str, scoped: bool) -> int | None:
    if len(key) == 1 and key in _LETTERS:
        return _LETTERS[key]
    if len(key) == 1 and key in _DIGITS:
        return _DIGITS[key]
    if key in _NAMED:
        return _NAMED[key]
    if key in _FUNCTION_KEYS:
        return _FUNCTION_KEYS[key]
    if scoped and key in _SCOPED_ONLY:
        return _SCOPED_ONLY[key]
    return None


def _blocked(chord: list[int]) -> bool:
    """Session and compositor shortcuts the display must never trigger."""
    key = chord[-1]
    modifiers = set(chord[:-1])
    if KEY_LEFTALT in modifiers and key in (15, 1, 62):  # Alt+Tab, Alt+Esc, Alt+F4
        return True
    if KEY_LEFTCTRL in modifiers and key == 1:  # Ctrl+Esc
        return True
    if {KEY_LEFTCTRL, KEY_LEFTALT} <= modifiers and (key in (111, 14) or key in _F1_TO_F12):
        return True  # Ctrl+Alt+Del, Ctrl+Alt+Backspace, virtual terminal switches
    return False


def _chord(stroke: str, scoped: bool) -> list[int] | None:
    parts = stroke.split("+")
    if not parts or len(parts) > 5 or len(set(parts)) != len(parts) or "" in parts:
        return None
    chord: list[int] = []
    has_primary = False
    for part in parts[:-1]:
        code = _MODIFIERS.get(part)
        if code is None:
            return None  # includes "function": there is no Fn key event on Linux
        if part != "shift":
            has_primary = True
        if code not in chord:
            chord.append(code)
    key = parts[-1]
    code = _key_code(key, scoped)
    if code is None:
        return None
    if not scoped and not has_primary:
        plain = len(parts) == 1 and key in _UNSCOPED_PLAIN
        shifted = parts in (["shift", "escape"], ["shift", "f6"])
        if not (plain or shifted):
            return None
    chord.append(code)
    return None if _blocked(chord) else chord


def shortcut_strokes(action_id: str) -> list[list[int]] | None:
    """Return the key chords for a shortcut action, or None when it is not allowed."""
    if not isinstance(action_id, str) or utf8_length(action_id) > 96 or not action_id.startswith(PREFIX):
        return None
    scoped = action_id.startswith(SCOPED_PREFIX)
    body = action_id[len(SCOPED_PREFIX if scoped else PREFIX):]
    if not scoped and body in _ALIASES:
        body, scoped = _ALIASES[body], True
    strokes = body.split("~")
    if len(strokes) > 3 or (len(strokes) > 1 and not scoped):
        return None
    result: list[list[int]] = []
    for stroke in strokes:
        chord = _chord(stroke, scoped)
        if chord is None:
            return None
        result.append(chord)
    return result


def localize(strokes: list[list[int]]) -> list[list[int]] | None:
    """Move letters and punctuation to the keys that type them on the active layout.

    On a French keyboard "control+a" must press the key labelled A, which is
    the US Q key. Returns None when a punctuation key cannot be typed without
    Shift or AltGr on the active layout (or the layout cannot be read and is not
    plain US), rather than pressing some other key. Outside Hyprland the layout
    is unknown and the US positions are kept.
    """
    if not any(chord[-1] in _LAYOUT_LETTERS or chord[-1] in _LAYOUT_SYMBOLS for chord in strokes):
        return strokes
    layout = keymap.active_layout()
    if layout is None:
        return strokes
    if layout.keymap is None:
        return strokes if layout.plain_us else None
    result: list[list[int]] = []
    for chord in strokes:
        *modifiers, key = chord
        letter = _LAYOUT_LETTERS.get(key)
        name = letter or _LAYOUT_SYMBOLS.get(key)
        if name is None:
            result.append(chord)
            continue
        code = layout.keymap.code_for(name, layout.index, preferred=key)
        if code is None and letter is not None:
            # Non-Latin layouts: apps read Ctrl+letter from the first layout that has the letter.
            code = next((found for group in range(layout.keymap.layouts)
                         if (found := layout.keymap.code_for(name, group, preferred=key)) is not None), key)
        if code is None:
            return None
        moved = [*modifiers, code]
        if _blocked(moved):
            return None
        result.append(moved)
    return result


def ydotool_arguments(chord: list[int]) -> list[str]:
    return [f"{code}:1" for code in chord] + [f"{code}:0" for code in reversed(chord)]


def _ydotool_environment() -> dict[str, str]:
    environment = dict(os.environ)
    environment["LC_ALL"] = "C"
    if not environment.get("YDOTOOL_SOCKET"):
        runtime = environment.get("XDG_RUNTIME_DIR") or f"/run/user/{os.getuid()}"
        candidate = Path(runtime) / ".ydotool_socket"
        if candidate.exists():
            environment["YDOTOOL_SOCKET"] = str(candidate)
    return environment


def available() -> bool:
    if shutil.which("ydotool") is None:
        return False
    socket = _ydotool_environment().get("YDOTOOL_SOCKET") or "/tmp/.ydotool_socket"
    return Path(socket).exists()


# Stopping the service sends SIGTERM to its whole cgroup, ydotool included.
# The ydotool child inherits these signals blocked, so a stop cannot cut a
# chord between its key-down and key-up events (timeouts still use SIGKILL).
_STOP_SIGNALS = {signal.SIGTERM, signal.SIGINT, signal.SIGHUP}


def _ydotool_key(arguments: list[str], timeout: float) -> subprocess.CompletedProcess[str]:
    previous = signal.pthread_sigmask(signal.SIG_BLOCK, _STOP_SIGNALS)
    try:
        return subprocess.run(["ydotool", "key", *arguments], capture_output=True, text=True,
                              timeout=timeout, check=False, env=_ydotool_environment())
    finally:
        signal.pthread_sigmask(signal.SIG_SETMASK, previous)


def release(chord: list[int]) -> None:
    """Best-effort key-up for every key of a chord; the kernel ignores key-ups for keys that are up."""
    try:
        _ydotool_key([f"{code}:0" for code in reversed(chord)], 1.0)
    except (OSError, subprocess.SubprocessError):
        pass


def send_chord(chord: list[int]) -> bool:
    try:
        result = _ydotool_key(ydotool_arguments(chord), 2.0)
    except subprocess.TimeoutExpired:
        release(chord)  # the killed client may already have pressed some keys
        return False
    except (OSError, subprocess.SubprocessError):
        return False
    if result.returncode < 0:
        release(chord)  # killed part-way by a signal
    return result.returncode == 0


# -- active window ---------------------------------------------------------


def app_targets(app: DesktopApp) -> set[str]:
    targets: set[str] = set()

    def add(value: str | None) -> None:
        if value and value.strip():
            targets.add(value.strip().lower())

    add(app.wm_class)
    stem = app.desktop_id[:-8] if app.desktop_id.endswith(".desktop") else app.desktop_id
    add(stem)
    if "." in stem:
        add(stem.rsplit(".", 1)[-1])
    add(app.name)
    # "Google Chrome (Work)" -> "google chrome" and "google-chrome"
    plain_name = re.sub(r"\s*\(.*\)\s*$", "", app.name or "")
    add(plain_name)
    add(re.sub(r"\s+", "-", plain_name.strip()))
    if app.exec_argv:
        executable = Path(app.exec_argv[0]).name
        if executable == "flatpak":
            # flatpak run [options] org.example.App -> org.example.App and App
            target = next((arg for arg in app.exec_argv[1:] if arg != "run" and not arg.startswith("-")), "")
            add(target)
            if "." in target:
                add(target.rsplit(".", 1)[-1])
        else:
            add(executable)
            if executable.endswith("-stable"):
                add(executable[: -len("-stable")])
    return targets


def active_window_matches(app: DesktopApp) -> bool | None:
    """True/False on Hyprland; None when the compositor cannot be asked."""
    classes = hyprland.active_window_classes()
    if classes is None:
        return None
    return bool(classes & app_targets(app))


def focused_app_ids(targets: list[tuple[str, set[str]]]) -> list[str]:
    """Approved app ids whose window is active (Hyprland), for ``focus.changed``."""
    classes = hyprland.active_window_classes()
    if not classes:
        return []
    return [app_id for app_id, names in targets if classes & names][:64]


def wait_for_active(app: DesktopApp, seconds: float) -> bool | None:
    """True once ``app`` is the active window; False or None (cannot be asked) at the deadline."""
    deadline = time.monotonic() + seconds
    while True:
        state = active_window_matches(app)
        if state:
            return True
        if state is None and not hyprland.running():
            return None  # no compositor to ask: waiting cannot help
        if time.monotonic() >= deadline:
            return state
        time.sleep(0.05)


# ydotoold merges the events of concurrent clients, so overlapping replays
# would mix their modifiers and keys. One replay at a time.
_REPLAY_LOCK = threading.Lock()


def perform(action_id: str, app: DesktopApp | None, scoped_app_requested: bool,
            still_allowed: Callable[[], bool] | None = None) -> tuple[str, str]:
    """Replay a shortcut. Blocking; run it off the Qt thread.

    ``still_allowed`` (lock state, settings) is asked before every stroke, and
    an app-scoped shortcut needs its app confirmed in front before every stroke.
    """
    strokes = shortcut_strokes(action_id)
    if strokes is None:
        return "not_allowed", "Blocked an unsupported keyboard shortcut."
    scoped = action_id.startswith(SCOPED_PREFIX) or scoped_app_requested
    if scoped and app is None:
        return "not_allowed", "That shortcut's app is not approved."
    strokes = localize(strokes)
    if strokes is None:
        return "not_allowed", "That shortcut's key cannot be typed on the active keyboard layout."
    with _REPLAY_LOCK:
        # The request never chooses a window: the app must already be in front,
        # and an unanswered check counts as "not in front".
        if scoped and wait_for_active(app, 1.0) is not True:
            return "not_found", f"Bring {app.name} to the front and try again."
        for index, chord in enumerate(strokes):
            if index:
                time.sleep(0.04)
            if still_allowed is not None and not still_allowed():
                return "not_allowed", "Stopped the shortcut: the desktop is locked or shortcuts are off."
            if scoped and index and active_window_matches(app) is not True:
                return "not_found", f"{app.name} is no longer in front."
            if not send_chord(chord):
                return "failed", "ydotool could not send the shortcut. Is ydotoold running?"
    return "performed", ""


# -- preset catalogue -------------------------------------------------------

STARTER_SIZE = 7
PAGE_SIZE = 24
INDEX_SIZE = 32
_APP_ID = re.compile(r"^[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)+$")

# Linux names that differ from the Windows executable or template name.
_LINUX_ALIASES = {
    "codium": "visual-studio-code", "vscodium": "visual-studio-code", "code-oss": "visual-studio-code",
    "code": "visual-studio-code", "com.visualstudio.code": "visual-studio-code",
    "google-chrome-stable": "google-chrome", "chromium-browser": "chromium",
    "brave": "brave-browser", "obs": "obs-studio", "com.obsproject.studio": "obs-studio",
    "telegram-desktop": "telegram", "org.telegram.desktop": "telegram", "signal-desktop": "signal",
    "teams-for-linux": "microsoft-teams", "com.wps.office": "wps-office", "wps": "wps-office",
    "org.gimp.gimp": "gimp", "org.inkscape.inkscape": "inkscape", "org.videolan.vlc": "vlc",
    "org.mozilla.firefox": "firefox", "org.mozilla.thunderbird": "thunderbird",
    "md.obsidian.obsidian": "obsidian", "com.spotify.client": "spotify", "com.discordapp.discord": "discord",
    "com.anthropic.claude": "claude-desktop", "claude": "claude-desktop",
    "libreoffice-writer": "libreoffice", "libreoffice-calc": "libreoffice",
    "libreoffice-impress": "libreoffice", "libreoffice-draw": "libreoffice",
    "libreoffice-startcenter": "libreoffice", "org.qbittorrent.qbittorrent": "qbittorrent",
    "audacity": "audacity", "org.audacityteam.audacity": "audacity", "org.blender.blender": "blender",
}
# Windows-only presets whose names could collide with unrelated Linux apps.
_WINDOWS_ONLY = {"file-explorer", "maps", "music", "tv", "notepad", "windows-terminal", "powertoys",
                 "iracing", "itunes", "everything", "ccleaner", "speccy", "autoruns", "process-explorer",
                 "process-monitor", "dell-command-update", "chocolatey-gui", "treesize-free", "wiztree",
                 "windirstat", "veeam-agent", "tortoisegit", "power-bi-desktop", "sql-server-management-studio",
                 "microsoft-access", "microsoft-outlook-classic", "google-drive", "dropbox", "nextcloud"}


@dataclass(frozen=True)
class Preset:
    id: str
    label: str
    shortcut: str
    icon: str
    group: str | None

    @property
    def display_shortcut(self) -> str:
        """The ``shortcut`` field the editor turns into ``shortcut.<value>``."""
        parts = self.shortcut.split("+")
        key = parts[-1]
        if "~" in self.shortcut or key == "insert" or key.startswith("keypad") or \
                not any(modifier in ("control", "option", "command") for modifier in parts[:-1]):
            return "scoped." + self.shortcut
        return self.shortcut

    def as_dict(self) -> dict:
        value = {"id": self.id, "label": self.label, "shortcut": self.display_shortcut, "icon": self.icon}
        if self.group:
            value["group"] = self.group
        return value


@dataclass(frozen=True)
class Template:
    name: str
    label: str
    keys: frozenset[str]
    presets: tuple[Preset, ...]
    default_ids: tuple[str, ...] | None


def template_directories() -> tuple[Path, ...]:
    return (
        Path(__file__).resolve().parent / "app_shortcuts",
        ROOT / "product" / "v2" / "app_shortcuts" / "platforms" / "windows",
        Path("/usr/share/espdesktop-companion/app_shortcuts"),
    )


def load_templates(directory: Path | None = None) -> list[Template]:
    folder = directory
    if folder is None:
        folder = next((path for path in template_directories() if path.is_dir()), None)
    if folder is None:
        return []
    templates: list[Template] = []
    for path in sorted(folder.glob("*.json")):
        if path.stem in _WINDOWS_ONLY:
            continue
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            continue
        presets: list[Preset] = []
        for item in data.get("shortcuts", []):
            try:
                # clean_label turns the commas the display rejects into spaces; drop the doubles.
                label = re.sub(r" {2,}", " ", clean_label(str(item["label"])))
                preset = Preset(str(item["id"]), label, str(item["shortcut"]),
                                str(item.get("icon") or "Keyboard"), item.get("group") or None)
            except (KeyError, TypeError):
                continue
            if shortcut_strokes(PREFIX + preset.display_shortcut) is not None:
                presets.append(preset)
        if not presets:
            continue
        keys = {path.stem.lower()}
        for executable in data.get("executables", []) or []:
            name = str(executable).lower()
            keys.add(name[:-4] if name.endswith(".exe") else name)
        defaults = data.get("defaultShortcutIds")
        valid_ids = {preset.id for preset in presets}
        templates.append(Template(
            name=path.stem, label=str(data.get("label") or path.stem), keys=frozenset(keys),
            presets=tuple(presets),
            default_ids=tuple(item for item in defaults if item in valid_ids) if isinstance(defaults, list) else None,
        ))
    return templates


def _linux_names(app: DesktopApp) -> list[str]:
    names: list[str] = []

    def add(value: str | None) -> None:
        if value:
            candidate = value.strip().lower()
            if candidate and candidate not in names:
                names.append(candidate)

    stem = app.desktop_id[:-8] if app.desktop_id.endswith(".desktop") else app.desktop_id
    add(stem)
    add(app.wm_class)
    if app.exec_argv:
        argv = list(app.exec_argv)
        # flatpak run [options] org.example.App -> org.example.App
        if Path(argv[0]).name == "flatpak":
            argv = [item for item in argv[1:] if item != "run" and not item.startswith("-")][:1] or argv
        add(Path(argv[0]).name)
    if "." in stem:
        add(stem.rsplit(".", 1)[-1])
    add(re.sub(r"[^a-z0-9]+", "-", app.name.lower()).strip("-"))
    return names


class PresetCatalogue:
    """Windows shortcut presets matched to approved Linux apps."""

    def __init__(self, templates: list[Template] | None = None) -> None:
        self._templates = templates
        self.revision = 1

    @property
    def templates(self) -> list[Template]:
        if self._templates is None:
            try:
                self._templates = load_templates()
            except Exception as error:  # noqa: BLE001 - presets are optional
                print(f"espdesktop: could not load shortcut presets: {error}", file=sys.stderr, flush=True)
                self._templates = []
        return self._templates

    def bump(self) -> None:
        self.revision = (self.revision % 0xFFFFFFFE) + 1

    def template_for(self, app: DesktopApp) -> Template | None:
        by_key: dict[str, Template] = {}
        by_name = {template.name: template for template in self.templates}
        for template in self.templates:
            for key in template.keys:
                by_key.setdefault(key, template)
        for name in _linux_names(app):
            alias = _LINUX_ALIASES.get(name)
            if alias and alias in by_name:
                return by_name[alias]
            if name in by_key:
                return by_key[name]
        return None

    def applications(self, apps: list[DesktopApp]) -> list[tuple[DesktopApp, Template]]:
        result = []
        for app in apps:
            if not _APP_ID.fullmatch(app.id) or utf8_length(app.id) > 96:
                continue
            template = self.template_for(app)
            if template is not None:
                result.append((app, template))
        return result

    @staticmethod
    def _label(app: DesktopApp) -> str:
        return bound(clean_label(app.name), 48)

    def starter_definition(self, app: DesktopApp, template: Template) -> str:
        starter = template.presets[:STARTER_SIZE]
        defaults = list(template.default_ids) if template.default_ids else [preset.id for preset in starter]
        return json.dumps({
            "version": 1, "appId": app.id, "label": self._label(app), "catalog": False,
            "defaultShortcutIds": defaults, "shortcuts": [preset.as_dict() for preset in starter],
        }, ensure_ascii=False, separators=(",", ":"))

    def definitions(self, apps: list[DesktopApp]) -> list[str]:
        return [self.starter_definition(app, template) for app, template in self.applications(apps)]

    def page(self, apps: list[DesktopApp], app_id: str, page: int) -> tuple[str | None, bool]:
        entries = self.applications(apps)
        if app_id == "index":
            listed = entries[: INDEX_SIZE * 32][page * INDEX_SIZE: page * INDEX_SIZE + INDEX_SIZE + 1]
            applications = [{"appId": app.id, "label": self._label(app)} for app, _ in listed[:INDEX_SIZE]]
            return (json.dumps({"applications": applications}, ensure_ascii=False, separators=(",", ":")),
                    len(listed) <= INDEX_SIZE)
        entry = next(((app, template) for app, template in entries if app.id == app_id), None)
        if entry is None:
            return None, True
        app, template = entry
        if page == 0:
            return self.starter_definition(app, template), len(template.presets) <= STARTER_SIZE
        start = STARTER_SIZE + (page - 1) * PAGE_SIZE
        if start >= len(template.presets):
            return None, True
        expanded = template.presets[start:start + PAGE_SIZE]
        text = json.dumps({"appId": app_id, "shortcuts": [], "moreShortcuts": [p.as_dict() for p in expanded]},
                          ensure_ascii=False, separators=(",", ":"))
        return text, start + PAGE_SIZE >= len(template.presets)
