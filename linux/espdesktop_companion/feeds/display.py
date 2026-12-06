"""Display feed (``info.display``): the monitor's brightness and the night light.

The display can follow the computer's screen: its brightness ("match my
computer screen") and how warm its colours are ("follow computer night
light"). Each value comes from a small probe; the first probe that works on
this desktop is used, and one for another desktop is a new class in the lists
at the bottom.

Brightness
* ``BacklightProbe``: laptop panels, /sys/class/backlight/*/brightness and
  max_brightness (two small file reads).
* ``DdcutilProbe``: external monitors, ``ddcutil getvcp 10 --brief`` (answers
  ``VCP 10 C <current> <maximum>``). Talking to a monitor is slow, so it runs
  at most every ten seconds, with a time limit, and less often while it fails.

Night light
* ``HyprsunsetProbe``: Hyprland's hyprsunset, ``hyprctl hyprsunset
  temperature`` (answers the colour temperature in kelvin). No answer means
  hyprsunset is not running, which is "night light off".

Both commands only read. The probes never pass a value to them
(``hyprctl hyprsunset identity`` and ``temperature <K>`` would change the screen).

Warmth is the share of the way from 6500 K (neutral, 0) to 2500 K (100).

feeds.json section:

    "display": {"enabled": true, "interval_seconds": 5,
                "brightness_interval_seconds": 10, "brightness_source": "auto",
                "night_light_source": "auto", "ddcutil_display": 0}

``brightness_source``: "auto", "backlight", "ddcutil" or "off";
``night_light_source``: "auto", "hyprsunset" or "off"; ``ddcutil_display``: the
monitor number ddcutil should ask (0 = its default, the first one).
"""
from __future__ import annotations

import os
import re
import shutil
import subprocess
import time
from pathlib import Path
from typing import Callable, Mapping

from .base import Feed, FeedError, Logger, percent, whole

NEUTRAL_KELVIN = 6500
WARMEST_KELVIN = 2500
MIN_KELVIN = 1000
MAX_KELVIN = 25000

DDC_MIN_GAP = 10.0  # never ask the monitor more often than this
DDC_TIMEOUT = 6.0
DDC_KEEP_SECONDS = 60.0  # a reading survives failed attempts this long
DDC_SLOW_AFTER = 3  # failures in a row before asking less often
DDC_MAX_GAP = 300.0
HYPRCTL_TIMEOUT = 2.0

Run = Callable[..., "subprocess.CompletedProcess[str]"]

_VCP_BRIGHTNESS = re.compile(r"^VCP\s+10\s+C\s+(\d+)\s+(\d+)\s*$", re.MULTILINE)
_KELVIN = re.compile(r"\d{3,6}")


def warmth_percent(kelvin: float) -> int:
    """6500 K (neutral) -> 0, 2500 K -> 100, in a straight line and clamped."""
    share = (NEUTRAL_KELVIN - kelvin) / (NEUTRAL_KELVIN - WARMEST_KELVIN) * 100.0
    return whole(share, 0, 100) or 0


def parse_ddcutil_brightness(text: str) -> int | None:
    """Percent from ``ddcutil getvcp 10 --brief`` output (``VCP 10 C 60 100`` -> 60)."""
    match = _VCP_BRIGHTNESS.search(text)
    if match is None:
        return None
    return percent(min(int(match.group(1)), int(match.group(2))), int(match.group(2)))


def _run_quietly(run: Run, command: list[str], timeout: float) -> "subprocess.CompletedProcess[str] | None":
    environment = dict(os.environ)
    environment["LC_ALL"] = "C"
    try:
        return run(command, capture_output=True, text=True, timeout=timeout, check=False,
                   stdin=subprocess.DEVNULL, env=environment)
    except (OSError, subprocess.SubprocessError, ValueError):
        return None


# -- brightness --------------------------------------------------------------------


class BacklightProbe:
    """A laptop panel's backlight from sysfs."""

    name = "backlight"
    _PREFERRED = ("intel_backlight", "amdgpu_bl", "nvidia_", "apple-panel-bl", "acpi_video")

    def __init__(self, root: Path = Path("/sys/class/backlight")) -> None:
        self._root = root

    def _device(self) -> Path | None:
        try:
            devices = sorted(
                path for path in self._root.iterdir()
                if (path / "brightness").is_file() and (path / "max_brightness").is_file()
            )
        except OSError:
            return None
        for prefix in self._PREFERRED:
            for device in devices:
                if device.name.startswith(prefix):
                    return device
        return devices[0] if devices else None

    def available(self) -> bool:
        return self._device() is not None

    def read(self) -> int | None:
        device = self._device()
        if device is None:
            return None
        try:
            current = int((device / "brightness").read_text(encoding="ascii").strip())
            maximum = int((device / "max_brightness").read_text(encoding="ascii").strip())
        except (OSError, ValueError):
            return None
        return percent(max(0, min(current, maximum)), maximum)


class DdcutilProbe:
    """An external monitor's brightness over DDC/CI, asked sparingly."""

    name = "ddcutil"

    def __init__(
        self,
        display: int = 0,
        minimum_gap: float = DDC_MIN_GAP,
        *,
        run: Run = subprocess.run,
        which: Callable[[str], str | None] = shutil.which,
        clock: Callable[[], float] = time.monotonic,
    ) -> None:
        self.display = display
        self.minimum_gap = max(DDC_MIN_GAP, minimum_gap)
        self._run = run
        self._which = which
        self._clock = clock
        self._asked: float | None = None
        self._value: int | None = None
        self._value_time = 0.0
        self._failures = 0

    def available(self) -> bool:
        return self._which("ddcutil") is not None

    def command(self) -> list[str]:
        # getvcp reads feature 0x10 (brightness); nothing here ever writes to the monitor.
        command = ["ddcutil", "getvcp", "10", "--brief"]
        if self.display > 0:
            command += ["--display", str(self.display)]
        return command

    def gap(self) -> float:
        """Seconds between questions: the minimum, stretched while the monitor does not answer."""
        if self._failures < DDC_SLOW_AFTER:
            return self.minimum_gap
        return min(DDC_MAX_GAP, self.minimum_gap * 2 ** min(self._failures - DDC_SLOW_AFTER + 1, 8))

    def read(self) -> int | None:
        now = self._clock()
        if self._asked is None or now - self._asked >= self.gap():
            self._asked = now
            result = _run_quietly(self._run, self.command(), DDC_TIMEOUT)
            value = parse_ddcutil_brightness(result.stdout) if result is not None and result.returncode == 0 else None
            if value is None:
                self._failures += 1
            else:
                self._failures = 0
                self._value, self._value_time = value, now
        if self._value is not None and now - self._value_time <= max(DDC_KEEP_SECONDS, 2 * self.minimum_gap):
            return self._value
        return None


# -- night light -------------------------------------------------------------------


class HyprsunsetProbe:
    """Hyprland's night light (hyprsunset), through hyprctl."""

    name = "hyprsunset"
    # Without a value this prints the temperature. Never add an argument: with
    # one it would set the temperature, and "identity" switches the filter off.
    COMMAND = ("hyprctl", "hyprsunset", "temperature")

    def __init__(
        self,
        *,
        run: Run = subprocess.run,
        which: Callable[[str], str | None] = shutil.which,
        environment: Mapping[str, str] | None = None,
    ) -> None:
        self._run = run
        self._which = which
        self._environment = os.environ if environment is None else environment

    def available(self) -> bool:
        return bool(self._environment.get("HYPRLAND_INSTANCE_SIGNATURE")) \
            and self._which("hyprctl") is not None and self._which("hyprsunset") is not None

    def read(self) -> dict | None:
        """{"active", "warmth"[, "kelvin"]}; None when hyprctl cannot be asked."""
        result = _run_quietly(self._run, list(self.COMMAND), HYPRCTL_TIMEOUT)
        if result is None:
            return None
        text = result.stdout.strip()
        if result.returncode != 0 or _KELVIN.fullmatch(text) is None:
            return {"active": False, "warmth": 0}  # hyprsunset is not running: no night light
        kelvin = max(MIN_KELVIN, min(MAX_KELVIN, int(text)))
        return {"active": kelvin < NEUTRAL_KELVIN, "kelvin": kelvin, "warmth": warmth_percent(kelvin)}


# -- the feed ----------------------------------------------------------------------


class DisplayFeed(Feed):
    kind = "display"
    DEFAULTS = {
        "enabled": True,
        "interval_seconds": 5,
        "brightness_interval_seconds": 10,
        "brightness_source": "auto",
        "night_light_source": "auto",
        "ddcutil_display": 0,
    }
    interval = 5.0
    jitter = 0.0
    retry_initial = 10.0
    retry_max = 300.0
    refresh_gap = 2.0
    slow_after = 30.0

    def __init__(
        self,
        logger: Logger | None = None,
        *,
        brightness_probes: Callable[["DisplayFeed"], list] | None = None,
        night_light_probes: Callable[["DisplayFeed"], list] | None = None,
    ) -> None:
        super().__init__(logger)
        self._make_brightness_probes = brightness_probes or (
            lambda feed: [BacklightProbe(), DdcutilProbe(feed.ddcutil_display, feed.brightness_interval)]
        )
        self._make_night_light_probes = night_light_probes or (lambda feed: [HyprsunsetProbe()])
        self.brightness_interval = DDC_MIN_GAP
        self.brightness_source = "auto"
        self.night_light_source = "auto"
        self.ddcutil_display = 0
        self._brightness_probes: list | None = None
        self._night_light_probes: list | None = None
        self.configure(self.settings)

    def configure(self, settings: dict) -> None:
        self.settings = settings
        self.interval = self._number_setting("interval_seconds", 2.0, 3600.0)
        self.brightness_interval = self._number_setting("brightness_interval_seconds", DDC_MIN_GAP, 3600.0)
        self.ddcutil_display = int(self._number_setting("ddcutil_display", 0, 16))
        self.brightness_source = self._choice("brightness_source", ("auto", "backlight", "ddcutil", "off"))
        self.night_light_source = self._choice("night_light_source", ("auto", "hyprsunset", "off"))
        # Build the probes again with the new settings (on the next collection).
        self._brightness_probes = None
        self._night_light_probes = None

    def _choice(self, key: str, allowed: tuple[str, ...]) -> str:
        value = self.settings.get(key)
        if isinstance(value, str) and value.strip().lower() in allowed:
            return value.strip().lower()
        return allowed[0]

    @staticmethod
    def _usable(probes: list, source: str) -> list:
        if source == "off":
            return []
        return [probe for probe in probes if source in ("auto", probe.name) and probe.available()]

    def collect(self) -> dict:
        if self._brightness_probes is None:
            self._brightness_probes = self._make_brightness_probes(self)
        if self._night_light_probes is None:
            self._night_light_probes = self._make_night_light_probes(self)
        brightness_probes = self._usable(self._brightness_probes, self.brightness_source)
        night_light_probes = self._usable(self._night_light_probes, self.night_light_source)
        if not brightness_probes and not night_light_probes:
            raise FeedError("this desktop has no monitor brightness or night light the companion can read")
        fields: dict = {}
        for probe in brightness_probes:
            value = probe.read()
            if value is not None:
                fields["brightness"] = value
                break
        for probe in night_light_probes:
            state = probe.read()
            if state is None:
                continue
            fields["nightLightActive"] = bool(state.get("active"))
            kelvin = whole(state.get("kelvin"), MIN_KELVIN, MAX_KELVIN)
            if kelvin is not None and fields["nightLightActive"]:
                fields["nightLightKelvin"] = kelvin
            fields["nightLightWarmth"] = whole(state.get("warmth"), 0, 100) or 0
            break
        return fields
