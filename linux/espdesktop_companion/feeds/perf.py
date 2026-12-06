"""PC performance feed (``info.perf``): the extended stats for the performance sheet.

Sent about every two seconds while a display asks for it. The existing
``system_metrics`` message (stat cards) is separate and unchanged. Every field
is optional and left out when this computer cannot provide it:

* processor: busy share (psutil), temperature (hwmon: k10temp, zenpower,
  coretemp, or a sensor labelled CPU), short name (/proc/cpuinfo);
* graphics card: load, temperature and memory. AMD cards are read from sysfs
  (``gpu_busy_percent``); NVIDIA cards from one long-lived
  ``nvidia-smi --loop`` process, so no program is started per sample.
  Intel graphics expose no load figure in sysfs and are not read yet;
* memory in use and installed (MiB), download and upload rate of the
  default-route interface (KB/s, 1 KB = 1024 bytes), one fan (rpm), system
  disk use.

A sample reads a handful of small files and costs well under a millisecond.

feeds.json section (sensor names are ``<hwmon name>/<input>``, "" = automatic):

    "perf": {"enabled": true, "interval_seconds": 2, "gpu_index": 0,
             "cpu_temp_sensor": "", "fan_sensor": ""}
"""
from __future__ import annotations

import os
import re
import shutil
import subprocess
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

from ..metrics import cpu_busy_percent, default_route_interface
from .base import Feed, FeedError, Logger, latin_text, percent, whole

try:  # psutil is optional, as for the PC stat cards
    import psutil
except ImportError:  # pragma: no cover - depends on the system
    psutil = None  # type: ignore[assignment]

MIB = 1024 * 1024
NAME_BYTES = 32
MAX_TEMPERATURE = 150
MAX_FAN_RPM = 100000
MAX_GPU_MEMORY_MB = 1048576
MAX_MEMORY_MB = 16777216
MAX_NETWORK_KBPS = 100000000
SENSOR_RESCAN_SECONDS = 300.0
DISK_SECONDS = 30.0
GPU_RECHECK_SECONDS = 300.0

FIELD_ORDER = (
    "cpuPercent", "cpuTemp", "cpuName",
    "gpuPercent", "gpuTemp", "gpuMemUsedMb", "gpuMemTotalMb", "gpuName",
    "memUsedMb", "memTotalMb", "netDownKBps", "netUpKBps", "fanRpm", "diskPercent",
)

# -- names -------------------------------------------------------------------------

_MARKS = re.compile(r"\((?:R|TM|C)\)", re.IGNORECASE)


def cpu_short_name(model: str) -> str:
    """"AMD Ryzen 5 5600X 6-Core Processor" -> "Ryzen 5 5600X"."""
    text = _MARKS.sub(" ", model)
    text = re.sub(r"@.*$", "", text)
    text = re.sub(r"\b(?:with|w/)\s+Radeon.*$", "", text, flags=re.IGNORECASE)
    text = re.sub(r"\b\d+(?:st|nd|rd|th)\s+Gen\b", " ", text, flags=re.IGNORECASE)
    text = re.sub(r"\b(?:\d+|Dual|Quad|Six|Eight|Twelve|Sixteen)-Core\b", " ", text, flags=re.IGNORECASE)
    text = re.sub(r"\b(?:CPU|Processor|APU)\b", " ", text, flags=re.IGNORECASE)
    text = re.sub(r"^\s*(?:Genuine\s+)?(?:AMD|Intel)\b", " ", text, flags=re.IGNORECASE)
    return latin_text(text, NAME_BYTES)


def gpu_short_name(name: str) -> str:
    """"NVIDIA GeForce RTX 3060" -> "RTX 3060"."""
    text = _MARKS.sub(" ", name)
    text = re.sub(r"\b(?:NVIDIA|AMD|Intel|Corporation|GeForce|Radeon|Graphics)\b", " ", text, flags=re.IGNORECASE)
    return latin_text(text, NAME_BYTES) or latin_text(_MARKS.sub(" ", name), NAME_BYTES)


def read_cpu_model(cpuinfo: Path = Path("/proc/cpuinfo")) -> str:
    """The processor's model text from /proc/cpuinfo ("" when it has none).

    x86 kernels give a "model name" per processor; some ARM boards only have a
    "Hardware" or "Model" line at the end.
    """
    other = ""
    try:
        with open(cpuinfo, encoding="utf-8", errors="replace") as handle:
            for line in handle:
                key, _, value = line.partition(":")
                key, value = key.strip().lower(), value.strip()
                if key == "model name" and value:
                    return value
                # x86 also has a "model" line, but that is only a number.
                if key in ("hardware", "model") and value and not value.isdigit() and not other:
                    other = value
    except OSError:
        pass
    return other


# -- hwmon sensors -----------------------------------------------------------------


def _read_text(path: Path) -> str:
    try:
        return path.read_text(encoding="utf-8", errors="replace").strip()
    except OSError:
        return ""


def _read_number(path: Path) -> float | None:
    try:
        return float(_read_text(path))
    except ValueError:
        return None


@dataclass(frozen=True)
class Sensor:
    chip: str  # the hwmon "name", for example "k10temp"
    key: str  # "temp1" or "fan1"
    label: str  # lower case; "" when the driver gives none
    path: Path  # the *_input file

    @property
    def name(self) -> str:
        return f"{self.chip}/{self.key}"


def _hwmon_number(folder: Path) -> tuple[int, str]:
    digits = "".join(char for char in folder.name if char.isdigit())
    return (int(digits) if digits else 1 << 30, folder.name)


def scan_hwmon(root: Path = Path("/sys/class/hwmon")) -> list[Sensor]:
    """Every temperature and fan input under /sys/class/hwmon."""
    sensors: list[Sensor] = []
    try:
        folders = sorted(root.iterdir(), key=_hwmon_number)
    except OSError:
        return sensors
    for folder in folders:
        chip = _read_text(folder / "name")
        if not chip:
            continue
        try:
            names = sorted(entry.name for entry in folder.iterdir())
        except OSError:
            continue
        for name in names:
            match = re.fullmatch(r"(temp|fan)(\d+)_input", name)
            if match is None:
                continue
            key = match.group(1) + match.group(2)
            sensors.append(Sensor(chip, key, _read_text(folder / f"{key}_label").lower(), folder / name))
    return sensors


_CPU_CHIPS = ("k10temp", "zenpower", "coretemp", "cpu_thermal", "soc_thermal")
_GPU_CHIPS = ("amdgpu", "radeon", "nouveau", "nvidia", "i915", "xe")


def _named(sensors: list[Sensor], wanted: str, kind: str) -> Sensor | None:
    wanted = wanted.strip().lower()
    for sensor in sensors:
        if sensor.key.startswith(kind) and sensor.name.lower() == wanted:
            return sensor
    return None


def choose_cpu_temperature(sensors: list[Sensor], wanted: str = "") -> Sensor | None:
    """The processor's temperature input: the user's choice, else the best known one."""
    if wanted and (chosen := _named(sensors, wanted, "temp")) is not None:
        return chosen

    def rank(sensor: Sensor) -> int | None:
        if sensor.chip in _CPU_CHIPS:
            if sensor.label in ("tdie", "package id 0"):
                within = 0
            elif sensor.label == "tctl":
                within = 1
            elif sensor.key == "temp1":
                within = 2
            else:
                within = 5
            return _CPU_CHIPS.index(sensor.chip) * 10 + within
        if sensor.chip in _GPU_CHIPS:
            return None
        if "cpu" in sensor.label or "package" in sensor.label:
            return 100
        if sensor.chip == "acpitz":
            return 200
        return None

    best: tuple[int, Sensor] | None = None
    for sensor in sensors:
        if not sensor.key.startswith("temp"):
            continue
        value = rank(sensor)
        if value is not None and (best is None or value < best[0]):
            best = (value, sensor)
    return best[1] if best else None


def choose_fan(
    sensors: list[Sensor],
    wanted: str = "",
    read: Callable[[Path], float | None] = _read_number,
) -> Sensor | None:
    """One fan to show: the user's choice, else the best one that is turning (a
    fan labelled CPU, then any other, then the graphics card's), else one standing still.

    Mainboards list every fan header, connected or not, so a turning fan wins.
    """
    if wanted and (chosen := _named(sensors, wanted, "fan")) is not None:
        return chosen
    best: tuple[int, Sensor] | None = None
    for sensor in sensors:
        if not sensor.key.startswith("fan"):
            continue
        if sensor.chip in _GPU_CHIPS:
            place = 2
        else:
            place = 0 if "cpu" in sensor.label else 1
        turning = (read(sensor.path) or 0) > 0
        value = place if turning else place + 3
        if best is None or value < best[0]:
            best = (value, sensor)
    return best[1] if best else None


# -- graphics cards ----------------------------------------------------------------

NVIDIA_QUERY = "index,name,utilization.gpu,temperature.gpu,memory.used,memory.total"
NVIDIA_STALE_SECONDS = 6.0
NVIDIA_RETRY_SECONDS = 30.0
NVIDIA_RETRY_MAX_SECONDS = 600.0


def parse_nvidia_line(line: str) -> dict | None:
    """One ``nvidia-smi --query-gpu=... --format=csv,noheader,nounits`` line.

    Values the card does not report ("[N/A]") are left out.
    """
    parts = line.strip().rsplit(",", 4)
    if len(parts) != 5:
        return None
    index_text, comma, name = parts[0].partition(",")
    if not comma or not index_text.strip().isdigit():
        return None
    sample: dict = {"index": int(index_text.strip()), "name": name.strip()}
    for key, raw in zip(("percent", "temp", "mem_used", "mem_total"), parts[1:], strict=False):
        try:
            value = float(raw.strip())
        except ValueError:
            continue
        if value == value and value not in (float("inf"), float("-inf")):
            sample[key] = value
    return sample


class NvidiaSmi:
    """Readings of one NVIDIA card from a single long-lived ``nvidia-smi --loop``.

    The process starts on the first read while the feed is wanted and stops when
    it no longer is; a reader thread keeps the newest line. If nvidia-smi keeps
    exiting, starting it is retried ever less often.
    """

    def __init__(
        self,
        index: int = 0,
        interval: float = 2.0,
        *,
        popen: Callable[..., subprocess.Popen] = subprocess.Popen,
        which: Callable[[str], str | None] = shutil.which,
        clock: Callable[[], float] = time.monotonic,
    ) -> None:
        self.index = index
        self.interval = max(1, int(round(interval)))
        self._popen = popen
        self._which = which
        self._clock = clock
        self._lock = threading.Lock()
        self._wanted = False
        self._process: subprocess.Popen | None = None
        self._samples: dict[int, tuple[float, dict]] = {}
        self._started = 0.0
        self._failures = 0
        self._retry_at = 0.0

    def available(self) -> bool:
        return self._which("nvidia-smi") is not None

    def command(self) -> list[str]:
        return [
            "nvidia-smi",
            f"--query-gpu={NVIDIA_QUERY}",
            "--format=csv,noheader,nounits",
            f"--loop={self.interval}",
        ]

    def want(self, wanted: bool) -> None:
        """Allow (or forbid and stop) the helper process. Never blocks: safe on the Qt thread."""
        with self._lock:
            self._wanted = wanted
            process = None if wanted else self._process
            if not wanted:
                self._process = None
                self._samples.clear()
        if process is not None:
            self._stop(process)

    def running(self) -> bool:
        with self._lock:
            return self._process is not None

    def read(self) -> dict:
        """The newest sample of the chosen card ({} while there is none). Worker thread."""
        now = self._clock()
        with self._lock:
            if self._wanted and self._process is None and now >= self._retry_at:
                self._start(now)
            entry = self._samples.get(self.index)
        if entry is None or now - entry[0] > max(NVIDIA_STALE_SECONDS, 3.0 * self.interval):
            return {}
        return dict(entry[1])

    def _start(self, now: float) -> None:
        # Called with the lock held.
        environment = dict(os.environ)
        environment["LC_ALL"] = "C"
        try:
            process = self._popen(
                self.command(),
                stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                text=True,
                bufsize=1,
                env=environment,
            )
        except (OSError, ValueError):
            self._failed(now)
            return
        self._process = process
        self._started = now
        threading.Thread(
            target=self._follow, args=(process,), name="espdesktop-nvidia-smi", daemon=True
        ).start()

    def _failed(self, now: float) -> None:
        self._failures += 1
        wait = min(NVIDIA_RETRY_MAX_SECONDS, NVIDIA_RETRY_SECONDS * 2 ** min(self._failures - 1, 8))
        self._retry_at = now + wait

    def _follow(self, process: subprocess.Popen) -> None:
        """Reader thread: keep the newest line until the process ends."""
        try:
            for line in process.stdout or ():
                sample = parse_nvidia_line(line)
                if sample is None:
                    continue
                with self._lock:
                    if self._process is process:
                        self._samples[sample["index"]] = (self._clock(), sample)
                        self._failures = 0
        except (OSError, ValueError):
            pass
        finally:
            with self._lock:
                if self._process is process:  # it ended on its own: try again later, ever less often
                    self._process = None
                    self._failed(self._clock())
            try:
                if process.poll() is None:
                    process.terminate()
            except OSError:
                pass
            self._reap(process)
            try:  # only this thread reads the pipe, so only it closes it
                if process.stdout is not None:
                    process.stdout.close()
            except (OSError, ValueError):
                pass

    @classmethod
    def _stop(cls, process: subprocess.Popen) -> None:
        """Tell the helper to end and let a short-lived thread collect it (no waiting here)."""
        try:
            process.terminate()
        except OSError:
            return
        try:
            threading.Thread(
                target=cls._reap, args=(process,), name="espdesktop-nvidia-smi-stop", daemon=True
            ).start()
        except RuntimeError:
            pass  # no thread to spare; the reader thread collects it when the pipe closes

    @staticmethod
    def _reap(process: subprocess.Popen) -> None:
        """Wait for the helper to exit; kill it if it does not."""
        try:
            try:
                process.wait(timeout=2.0)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=2.0)
        except (OSError, subprocess.SubprocessError):
            pass


class AmdSysfs:
    """An AMD card through the amdgpu sysfs files (no helper program)."""

    def __init__(self, drm: Path = Path("/sys/class/drm")) -> None:
        self._drm = drm
        self._device: Path | None = None

    def _find(self) -> Path | None:
        try:
            cards = sorted(path for path in self._drm.iterdir() if re.fullmatch(r"card\d+", path.name))
        except OSError:
            return None
        for card in cards:
            if (card / "device" / "gpu_busy_percent").is_file():
                return card / "device"
        return None

    def available(self) -> bool:
        if self._device is None:
            self._device = self._find()
        return self._device is not None

    def want(self, wanted: bool) -> None:
        """Nothing to start or stop."""

    def read(self) -> dict:
        device = self._device or self._find()
        if device is None:
            return {}
        self._device = device
        sample: dict = {"name": "Radeon"}
        busy = _read_number(device / "gpu_busy_percent")
        if busy is not None:
            sample["percent"] = busy
        used = _read_number(device / "mem_info_vram_used")
        total = _read_number(device / "mem_info_vram_total")
        if used is not None and total is not None and total > 0:
            sample["mem_used"] = used / MIB
            sample["mem_total"] = total / MIB
        try:
            inputs = sorted((device / "hwmon").glob("hwmon*/temp1_input"))
        except OSError:
            inputs = []
        if inputs and (millidegrees := _read_number(inputs[0])) is not None:
            sample["temp"] = millidegrees / 1000.0
        return sample


# -- the feed ----------------------------------------------------------------------


def _put(values: dict, key: str, number: int | None) -> None:
    """Set a field only when there is a value: an unknown one is left out, never null."""
    if number is not None:
        values[key] = number


class PerfFeed(Feed):
    kind = "perf"
    DEFAULTS = {
        "enabled": True,
        "interval_seconds": 2,
        "gpu_index": 0,
        "cpu_temp_sensor": "",
        "fan_sensor": "",
    }
    interval = 2.0
    jitter = 0.0  # evenly spaced samples for the history graphs
    retry_initial = 5.0
    retry_max = 300.0
    refresh_gap = 1.0
    live = True  # every sample is sent, also when nothing changed
    slow_after = 20.0

    def __init__(
        self,
        logger: Logger | None = None,
        *,
        psutil_module=psutil,
        hwmon: Path = Path("/sys/class/hwmon"),
        cpuinfo: Path = Path("/proc/cpuinfo"),
        route: Callable[[], str | None] = default_route_interface,
        gpu_probes: Callable[["PerfFeed"], list] | None = None,
        clock: Callable[[], float] = time.monotonic,
    ) -> None:
        super().__init__(logger)
        self._psutil = psutil_module
        self._hwmon = hwmon
        self._cpuinfo = cpuinfo
        self._route = route
        self._make_gpu_probes = gpu_probes or (
            lambda feed: [AmdSysfs(), NvidiaSmi(feed.gpu_index, feed.interval)]
        )
        self._clock = clock
        self.gpu_index = 0
        self.cpu_temp_sensor = ""
        self.fan_sensor = ""
        self._wanted = False
        self._restart = True  # forget the previous counters before the next sample
        self._previous_cpu = None
        self._network: tuple[str, int, int, float] | None = None
        self._disk: tuple[float, int | None] | None = None
        self._sensors: list[Sensor] | None = None
        self._scanned = 0.0
        self._cpu_sensor: Sensor | None = None
        self._fan: Sensor | None = None
        self._cpu_name: str | None = None
        self._gpu = None
        self._gpu_checked: float | None = None
        self._complaints: set[str] = set()
        self.configure(self.settings)

    # -- Qt thread ---------------------------------------------------------------

    def configure(self, settings: dict) -> None:
        self.settings = settings
        self.interval = self._number_setting("interval_seconds", 1.0, 60.0)
        self.gpu_index = int(self._number_setting("gpu_index", 0, 15))
        cpu_sensor = settings.get("cpu_temp_sensor")
        fan_sensor = settings.get("fan_sensor")
        self.cpu_temp_sensor = cpu_sensor if isinstance(cpu_sensor, str) else ""
        self.fan_sensor = fan_sensor if isinstance(fan_sensor, str) else ""
        # Choose sensors and the graphics card again with the new settings.
        self._sensors = None
        self._drop_gpu()

    def activate(self) -> None:
        self._wanted = True
        self._restart = True
        probe = self._gpu
        if probe is not None:
            probe.want(True)

    def deactivate(self) -> None:
        # May run while a sample is being taken on the worker thread; that
        # sample checks _wanted again before it returns.
        self._wanted = False
        probe = self._gpu
        if probe is not None:
            probe.want(False)  # stops the nvidia-smi helper

    def close(self) -> None:
        self.deactivate()

    def _drop_gpu(self) -> None:
        if self._gpu is not None:
            self._gpu.want(False)
        self._gpu = None
        self._gpu_checked = None

    # -- worker thread -----------------------------------------------------------

    def collect(self) -> dict:
        now = self._clock()
        if self._restart:
            self._restart = False
            self._previous_cpu = None
            self._network = None
        values: dict = {}
        for part in (self._processor, self._memory, self._network_rates, self._system_disk,
                     self._hwmon_sensors, self._graphics):
            try:
                part(values, now)
            except Exception as error:  # noqa: BLE001 - one unreadable source must not hide the others
                self._complain(part.__name__, error)
        if not values:
            raise FeedError("no PC statistics can be read on this computer")
        return {key: values[key] for key in FIELD_ORDER if key in values}

    def _complain(self, source: str, error: Exception) -> None:
        if source not in self._complaints:
            self._complaints.add(source)
            self._log(f"Info feed perf: {source.strip('_').replace('_', ' ')} unavailable: {error!r}")

    def _processor(self, values: dict, now: float) -> None:
        if self._cpu_name is None:
            self._cpu_name = cpu_short_name(read_cpu_model(self._cpuinfo))
        if self._cpu_name:
            values["cpuName"] = self._cpu_name
        if self._psutil is None:
            return
        current = self._psutil.cpu_times()
        previous, self._previous_cpu = self._previous_cpu, current
        if previous is not None:
            busy = whole(cpu_busy_percent(previous, current), 0, 100)
            if busy is not None:
                values["cpuPercent"] = busy

    def _memory(self, values: dict, now: float) -> None:
        if self._psutil is None:
            return
        memory = self._psutil.virtual_memory()
        total = int(memory.total)
        if total <= 0:
            return
        used = total - min(total, int(memory.available))
        _put(values, "memUsedMb", whole(used / MIB, 0, MAX_MEMORY_MB))
        _put(values, "memTotalMb", whole(total / MIB, 0, MAX_MEMORY_MB))

    def _network_rates(self, values: dict, now: float) -> None:
        if self._psutil is None:
            return
        interface = self._route()
        if not interface:
            self._network = None  # no default route: nothing to measure
            return
        counters = self._psutil.net_io_counters(pernic=True).get(interface)
        if counters is None:
            self._network = None
            return
        received, sent = int(counters.bytes_recv), int(counters.bytes_sent)
        previous, self._network = self._network, (interface, received, sent, now)
        if previous is None or previous[0] != interface or now <= previous[3]:
            return
        if received < previous[1] or sent < previous[2]:
            return  # the counters restarted
        seconds = now - previous[3]
        _put(values, "netDownKBps", whole((received - previous[1]) / seconds / 1024, 0, MAX_NETWORK_KBPS))
        _put(values, "netUpKBps", whole((sent - previous[2]) / seconds / 1024, 0, MAX_NETWORK_KBPS))

    def _system_disk(self, values: dict, now: float) -> None:
        if self._psutil is None:
            return
        # Disk use changes slowly, and statfs on a sleeping disk can be slow.
        if self._disk is None or now - self._disk[0] >= DISK_SECONDS:
            usage = self._psutil.disk_usage("/")
            self._disk = (now, percent(usage.used, usage.used + usage.free))
        if self._disk[1] is not None:
            values["diskPercent"] = self._disk[1]

    def _hwmon_sensors(self, values: dict, now: float) -> None:
        if self._sensors is None or now - self._scanned >= SENSOR_RESCAN_SECONDS:
            self._sensors = scan_hwmon(self._hwmon)
            self._scanned = now
            self._cpu_sensor = choose_cpu_temperature(self._sensors, self.cpu_temp_sensor)
            self._fan = choose_fan(self._sensors, self.fan_sensor)
        if self._cpu_sensor is not None:
            millidegrees = _read_number(self._cpu_sensor.path)
            if millidegrees is None:
                self._sensors = None  # the sensor went away: look again next time
            elif (temperature := whole(millidegrees / 1000.0, 0, MAX_TEMPERATURE)) is not None:
                values["cpuTemp"] = temperature
        if self._fan is not None:
            rpm = _read_number(self._fan.path)
            if rpm is None:
                self._sensors = None
            elif (speed := whole(rpm, 0, MAX_FAN_RPM)) is not None:
                values["fanRpm"] = speed

    def _graphics(self, values: dict, now: float) -> None:
        if self._gpu is None:
            if self._gpu_checked is not None and now - self._gpu_checked < GPU_RECHECK_SECONDS:
                return
            self._gpu_checked = now
            for probe in self._make_gpu_probes(self):
                if probe.available():
                    self._gpu = probe
                    break
            if self._gpu is None:
                return
            self._gpu.want(self._wanted)
        probe = self._gpu
        sample = probe.read()
        if not self._wanted:
            # The display left while this ran: make sure no helper stays behind.
            probe.want(False)
        if not sample:
            return
        name = gpu_short_name(str(sample.get("name", "")))
        if name:
            values["gpuName"] = name
        for key, source, maximum in (
            ("gpuPercent", "percent", 100),
            ("gpuTemp", "temp", MAX_TEMPERATURE),
            ("gpuMemUsedMb", "mem_used", MAX_GPU_MEMORY_MB),
            ("gpuMemTotalMb", "mem_total", MAX_GPU_MEMORY_MB),
        ):
            number = whole(sample.get(source), 0, maximum)
            if number is not None:
                values[key] = number
