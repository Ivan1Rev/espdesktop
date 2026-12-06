"""Speaker, microphone and per-app volume through PipeWire or PulseAudio (pactl).

Control ids match the Windows and macOS companions:

* ``media.output_volume`` / ``media.input_volume``: 0-100 on the default sink/source
* ``media.output_mute`` / ``media.input_mute``: 100 = muted, 0 = live
* ``input.level.<sha256 of the source name>``: one microphone's level
* ``app.volume.<approved app id>``: an approved app's playback streams

Reads and writes call external tools, so run them off the Qt thread.
"""
from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import sys
from dataclasses import dataclass, field
from typing import Callable

from PyQt6.QtCore import QObject, QProcess, QProcessEnvironment, QTimer, pyqtSignal

from .protocol import bound, clean_label, volume_control_id_valid

OUTPUT_VOLUME = "media.output_volume"
OUTPUT_MUTE = "media.output_mute"
INPUT_VOLUME = "media.input_volume"
INPUT_MUTE = "media.input_mute"
INPUT_LEVEL_PREFIX = "input.level."
APP_VOLUME_PREFIX = "app.volume."
MEDIA_IDS = (OUTPUT_VOLUME, OUTPUT_MUTE, INPUT_VOLUME, INPUT_MUTE)
_NORM = 65536  # PA_VOLUME_NORM

# Firmware capability versions that understand each kind of control (as on Windows).
APP_VOLUME_VERSION = 10
INPUT_LEVEL_VERSION = 12


def supported(control_id: str, capability_version: int) -> bool:
    if control_id.startswith(APP_VOLUME_PREFIX):
        return capability_version >= APP_VOLUME_VERSION
    if control_id.startswith(INPUT_LEVEL_PREFIX):
        return capability_version >= INPUT_LEVEL_VERSION
    return control_id in MEDIA_IDS


@dataclass(frozen=True)
class AudioValue:
    id: str
    value: int | None
    no_input_device: bool = False


@dataclass
class AudioSnapshot:
    values: dict[str, AudioValue] = field(default_factory=dict)
    inputs: list[dict] = field(default_factory=list)          # catalogue items for input.level.*
    sources: dict[str, str] = field(default_factory=dict)     # input.level id -> source name
    streams: dict[str, list[int]] = field(default_factory=dict)  # app.volume id -> sink-input indexes
    default_sink: str = ""
    default_source: str = ""


def _environment() -> dict[str, str]:
    environment = dict(os.environ)
    environment["LC_ALL"] = "C"  # pactl localises numbers and labels otherwise
    return environment


def _run(argv: list[str], timeout: float = 2.0) -> subprocess.CompletedProcess[str] | None:
    try:
        return subprocess.run(argv, capture_output=True, text=True, timeout=timeout, check=False,
                              env=_environment())
    except (OSError, subprocess.SubprocessError):
        return None


def _pactl_json(*args: str) -> object | None:
    result = _run(["pactl", "-f", "json", *args])
    if result is None or result.returncode != 0:
        return None
    try:
        return json.loads(result.stdout)
    except json.JSONDecodeError:
        return None


def available() -> bool:
    return shutil.which("pactl") is not None


def percent(volume: object) -> int | None:
    """Average channel volume as 0-100 (values above 100% are clamped)."""
    if not isinstance(volume, dict) or not volume:
        return None
    levels = []
    for channel in volume.values():
        if isinstance(channel, dict) and isinstance(channel.get("value"), (int, float)):
            levels.append(float(channel["value"]))
    if not levels:
        return None
    return max(0, min(100, round(sum(levels) / len(levels) * 100 / _NORM)))


def input_level_id(source_name: str) -> str:
    return INPUT_LEVEL_PREFIX + hashlib.sha256(source_name.encode("utf-8")).hexdigest()


def _is_monitor(source: dict) -> bool:
    properties = source.get("properties") if isinstance(source.get("properties"), dict) else {}
    name = str(source.get("name", ""))
    return properties.get("device.class") == "monitor" or name.endswith(".monitor")


def _mute_value(device: dict) -> int | None:
    mute = device.get("mute")
    return (100 if mute else 0) if isinstance(mute, bool) else None


def parse_snapshot(
    info: object,
    sinks: object,
    sources: object,
    sink_inputs: object,
    identify: Callable[[dict], str | None],
) -> AudioSnapshot:
    snapshot = AudioSnapshot()
    info = info if isinstance(info, dict) else {}
    snapshot.default_sink = str(info.get("default_sink_name") or "")
    snapshot.default_source = str(info.get("default_source_name") or "")
    sinks = [item for item in sinks if isinstance(item, dict)] if isinstance(sinks, list) else []
    sources = [item for item in sources if isinstance(item, dict)] if isinstance(sources, list) else []
    sink_inputs = [item for item in sink_inputs if isinstance(item, dict)] if isinstance(sink_inputs, list) else []

    sink = next((item for item in sinks if item.get("name") == snapshot.default_sink), None)
    snapshot.values[OUTPUT_VOLUME] = AudioValue(OUTPUT_VOLUME, percent(sink.get("volume")) if sink else None)
    snapshot.values[OUTPUT_MUTE] = AudioValue(OUTPUT_MUTE, _mute_value(sink) if sink else None)

    microphones = [item for item in sources if not _is_monitor(item)]
    source = next((item for item in microphones if item.get("name") == snapshot.default_source), None)
    no_input = source is None
    snapshot.values[INPUT_VOLUME] = AudioValue(INPUT_VOLUME, percent(source.get("volume")) if source else None)
    snapshot.values[INPUT_MUTE] = AudioValue(INPUT_MUTE, _mute_value(source) if source else None, no_input)

    inputs = []
    for item in microphones:
        name = str(item.get("name") or "")
        level = percent(item.get("volume"))
        if not name or level is None:
            continue
        control = input_level_id(name)
        label = bound(clean_label(str(item.get("description") or name)), 96)
        inputs.append({"id": control, "label": label})
        snapshot.sources[control] = name
        snapshot.values[control] = AudioValue(control, level)
    inputs.sort(key=lambda entry: (entry["label"].casefold(), entry["id"]))
    snapshot.inputs = inputs[:16]
    kept = {entry["id"] for entry in snapshot.inputs}
    for control in list(snapshot.sources):
        if control not in kept:
            snapshot.sources.pop(control)
            snapshot.values.pop(control, None)

    best: dict[str, tuple[bool, int]] = {}
    for stream in sink_inputs:
        properties = stream.get("properties") if isinstance(stream.get("properties"), dict) else {}
        app_id = identify(properties)
        index = stream.get("index")
        level = percent(stream.get("volume"))
        if not app_id or not isinstance(index, int) or level is None:
            continue
        control = APP_VOLUME_PREFIX + app_id
        if not volume_control_id_valid(control):
            continue
        snapshot.streams.setdefault(control, []).append(index)
        active = not stream.get("corked", False)
        previous = best.get(control)
        # A single app may have several streams; prefer a playing one, then the loudest.
        if previous is None or (active != previous[0] and active) or (active == previous[0] and level > previous[1]):
            best[control] = (active, level)
    for control, (_, level) in best.items():
        snapshot.values[control] = AudioValue(control, level)
    return snapshot


def read_snapshot(identify: Callable[[dict], str | None]) -> AudioSnapshot | None:
    info = _pactl_json("info")
    if info is None:
        return None
    return parse_snapshot(info, _pactl_json("list", "sinks"), _pactl_json("list", "sources"),
                          _pactl_json("list", "sink-inputs"), identify)


def _ok(argv: list[str]) -> bool:
    result = _run(argv)
    return result is not None and result.returncode == 0


def set_value(control_id: str, value: int, snapshot: AudioSnapshot | None) -> bool:
    """Apply a value.set request. Raising a level above zero also unmutes, as on Windows."""
    if not isinstance(value, int) or isinstance(value, bool) or not 0 <= value <= 100:
        return False
    # pactl, like the reads, so PulseAudio without WirePlumber works too; its
    # percent matches the volumes read back (and wpctl's scale).
    if control_id in (OUTPUT_MUTE, INPUT_MUTE):
        if value not in (0, 100):
            return False
        kind, target = ("sink", "@DEFAULT_SINK@") if control_id == OUTPUT_MUTE else ("source", "@DEFAULT_SOURCE@")
        if control_id == INPUT_MUTE and snapshot is not None and snapshot.values.get(INPUT_MUTE, AudioValue("", None)).value is None:
            return False
        return _ok(["pactl", f"set-{kind}-mute", target, "1" if value == 100 else "0"])
    if control_id in (OUTPUT_VOLUME, INPUT_VOLUME):
        kind, target = ("sink", "@DEFAULT_SINK@") if control_id == OUTPUT_VOLUME else ("source", "@DEFAULT_SOURCE@")
        if control_id == INPUT_VOLUME and snapshot is not None and snapshot.values.get(INPUT_VOLUME, AudioValue("", None)).value is None:
            return False
        if not _ok(["pactl", f"set-{kind}-volume", target, f"{value}%"]):
            return False
        return value == 0 or _ok(["pactl", f"set-{kind}-mute", target, "0"])
    if snapshot is None:
        return False
    if control_id.startswith(INPUT_LEVEL_PREFIX):
        name = snapshot.sources.get(control_id)
        if not name:
            return False
        if not _ok(["pactl", "set-source-volume", name, f"{value}%"]):
            return False
        return value == 0 or _ok(["pactl", "set-source-mute", name, "0"])
    if control_id.startswith(APP_VOLUME_PREFIX):
        indexes = snapshot.streams.get(control_id, [])
        changed = False
        for index in indexes:
            if _ok(["pactl", "set-sink-input-volume", str(index), f"{value}%"]):
                changed = True
                if value > 0:
                    _ok(["pactl", "set-sink-input-mute", str(index), "0"])
        return changed
    return False


class AudioMonitor(QObject):
    """Emit ``changed`` shortly after PipeWire reports a sink/source/stream change."""

    changed = pyqtSignal()

    def __init__(self, parent: QObject | None = None) -> None:
        super().__init__(parent)
        self._process: QProcess | None = None
        self._buffer = b""
        self._running = False
        self._debounce = QTimer(self)
        self._debounce.setSingleShot(True)
        self._debounce.setInterval(150)
        self._debounce.timeout.connect(self.changed.emit)
        self._restart = QTimer(self)
        self._restart.setSingleShot(True)
        self._restart.setInterval(5000)
        self._restart.timeout.connect(self._spawn)

    @property
    def active(self) -> bool:
        return self._process is not None and self._process.state() == QProcess.ProcessState.Running

    def start(self) -> None:
        if self._running or not available():
            return
        self._running = True
        self._spawn()

    def stop(self) -> None:
        self._running = False
        self._restart.stop()
        self._debounce.stop()
        process, self._process = self._process, None
        if process is not None:
            process.finished.disconnect()
            process.kill()
            process.waitForFinished(500)
            process.deleteLater()

    def _spawn(self) -> None:
        if not self._running or self.active:
            return
        process = QProcess(self)
        environment = QProcessEnvironment.systemEnvironment()
        environment.insert("LC_ALL", "C")
        process.setProcessEnvironment(environment)
        process.setProcessChannelMode(QProcess.ProcessChannelMode.SeparateChannels)
        process.readyReadStandardOutput.connect(self._read)
        process.finished.connect(self._finished)
        self._buffer = b""
        self._process = process
        process.start("pactl", ["subscribe"])

    def _read(self) -> None:
        if self._process is None:
            return
        self._buffer += bytes(self._process.readAllStandardOutput())
        *lines, self._buffer = self._buffer.split(b"\n")
        for line in lines:
            if any(kind in line for kind in (b" sink", b" source", b" server")):
                self._debounce.start()

    def _finished(self) -> None:
        if self._process is not None:
            self._process.deleteLater()
            self._process = None
        if self._running:
            print("espdesktop: pactl subscribe ended; retrying in 5 s", file=sys.stderr, flush=True)
            self._restart.start()
