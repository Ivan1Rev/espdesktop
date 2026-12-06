"""PC performance feed: sensors from a made-up sysfs tree, nvidia-smi lines
recorded on the development PC, fake psutil counters. Nothing real is read or started."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from collections import namedtuple
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from espdesktop_companion import feeds  # noqa: E402
from espdesktop_companion.feeds import FeedError  # noqa: E402
from espdesktop_companion.feeds import perf  # noqa: E402
from espdesktop_companion.feeds.perf import (  # noqa: E402
    AmdSysfs,
    NvidiaSmi,
    PerfFeed,
    choose_cpu_temperature,
    choose_fan,
    cpu_short_name,
    gpu_short_name,
    parse_nvidia_line,
    read_cpu_model,
    scan_hwmon,
)
from espdesktop_companion.protocol import Protocol  # noqa: E402

# `nvidia-smi --query-gpu=index,name,utilization.gpu,temperature.gpu,memory.used,memory.total
#  --format=csv,noheader,nounits` on the development PC, 2026-12-02.
NVIDIA_LINE = "0, NVIDIA GeForce RTX 3060, 86, 79.38, 3050, 12288\n"

# The development PC's /sys/class/hwmon (AMD desktop, ASUS board), values in sysfs units.
DESKTOP = [
    ("nvme", {"temp1": ("Composite", 58850), "temp2": ("Sensor 1", 58850)}),
    ("nvme", {"temp1": ("Composite", 60850)}),
    ("k10temp", {"temp1": ("Tctl", 81750), "temp4": ("Tccd2", 74500)}),
    ("asusec", {"fan1": ("Chipset", 2819), "temp1": ("Chipset", 76000), "temp2": ("CPU", 71000),
                "temp3": ("Motherboard", 48000), "temp4": ("T_Sensor", "")}),
    ("jc42", {"temp1": (None, 55500)}),
    ("iwlwifi_1", {"temp1": (None, 58000)}),
]
LAPTOP = [
    ("acpitz", {"temp1": (None, 40000)}),
    ("coretemp", {"temp1": ("Package id 0", 45400), "temp2": ("Core 0", 43000), "temp3": ("Core 1", 47000)}),
    ("thinkpad", {"fan1": (None, 2400), "fan2": (None, 0), "temp1": ("CPU", 46000)}),
]

CpuTimes = namedtuple("scputimes", "user nice system idle iowait irq softirq steal guest guest_nice")
Memory = namedtuple("svmem", "total available")
NetIO = namedtuple("snetio", "bytes_sent bytes_recv")
DiskUsage = namedtuple("sdiskusage", "total used free")
MIB = 1024 * 1024


def make_hwmon(root: Path, chips: list) -> Path:
    for index, (name, sensors) in enumerate(chips):
        folder = root / f"hwmon{index}"
        folder.mkdir(parents=True)
        (folder / "name").write_text(name + "\n", encoding="ascii")
        (folder / "uevent").write_text("", encoding="ascii")
        for key, (label, value) in sensors.items():
            if label is not None:
                (folder / f"{key}_label").write_text(label + "\n", encoding="ascii")
            (folder / f"{key}_input").write_text(f"{value}\n", encoding="ascii")
    return root


def write_cpuinfo(path: Path, model: str) -> Path:
    path.write_text(
        f"processor\t: 0\nvendor_id\t: AuthenticAMD\nmodel name\t: {model}\ncpu MHz\t\t: 3700.0\n\n"
        f"processor\t: 1\nmodel name\t: {model}\n\n",
        encoding="utf-8",
    )
    return path


class FakePsutil:
    """Counters a test moves by hand."""

    def __init__(self) -> None:
        self.cpu = CpuTimes(100.0, 0.0, 50.0, 850.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0)
        self.memory = Memory(31994 * MIB, 20525 * MIB)
        self.net = {"enp5s0": NetIO(1_000_000, 50_000_000), "lo": NetIO(5, 5)}
        self.disk = DiskUsage(1000, 640, 360)
        self.disk_calls = 0

    def cpu_times(self):
        return self.cpu

    def virtual_memory(self):
        return self.memory

    def net_io_counters(self, pernic: bool = False):
        assert pernic
        return dict(self.net)

    def disk_usage(self, path: str):
        assert path == "/"
        self.disk_calls += 1
        return self.disk

    def work(self, busy: float, idle: float) -> None:
        self.cpu = self.cpu._replace(user=self.cpu.user + busy, idle=self.cpu.idle + idle)

    def traffic(self, interface: str, received: int, sent: int) -> None:
        current = self.net[interface]
        self.net[interface] = NetIO(current.bytes_sent + sent, current.bytes_recv + received)


class FakeGpu:
    name = "fake"

    def __init__(self, sample: dict | None = None, available: bool = True) -> None:
        self.sample = sample if sample is not None else {
            "index": 0, "name": "NVIDIA GeForce RTX 3060", "percent": 86.0, "temp": 79.38,
            "mem_used": 3050.0, "mem_total": 12288.0,
        }
        self.is_available = available
        self.wanted: list[bool] = []

    def available(self) -> bool:
        return self.is_available

    def want(self, wanted: bool) -> None:
        self.wanted.append(wanted)

    def read(self) -> dict:
        return dict(self.sample)


class NameTests(unittest.TestCase):
    def test_processor_names(self) -> None:
        cases = {
            "AMD Ryzen 5 5600X 6-Core Processor": "Ryzen 5 5600X",
            "AMD Ryzen 7 5800H with Radeon Graphics": "Ryzen 7 5800H",
            "AMD Ryzen 9 7950X3D 16-Core Processor": "Ryzen 9 7950X3D",
            "AMD Ryzen Threadripper 3970X 32-Core Processor": "Ryzen Threadripper 3970X",
            "AMD EPYC 7742 64-Core Processor": "EPYC 7742",
            "AMD FX(tm)-8350 Eight-Core Processor": "FX -8350",
            "Intel(R) Core(TM) i7-9700K CPU @ 3.60GHz": "Core i7-9700K",
            "13th Gen Intel(R) Core(TM) i7-13700K": "Core i7-13700K",
            "Intel(R) Core(TM) Ultra 7 155H": "Core Ultra 7 155H",
            "Intel(R) Xeon(R) CPU E5-2680 v4 @ 2.40GHz": "Xeon E5-2680 v4",
            "Intel(R) Celeron(R) N5105 @ 2.00GHz": "Celeron N5105",
            "Genuine Intel(R) CPU 0000 @ 2.40GHz": "0000",
            "": "",
        }
        for model, short in cases.items():
            with self.subTest(model):
                self.assertEqual(cpu_short_name(model), short)
        self.assertLessEqual(len(cpu_short_name("X" * 200).encode("utf-8")), 32)

    def test_graphics_card_names(self) -> None:
        cases = {
            "NVIDIA GeForce RTX 3060": "RTX 3060",
            "NVIDIA GeForce GTX 1660 SUPER": "GTX 1660 SUPER",
            "GeForce RTX 4070 Ti": "RTX 4070 Ti",
            "NVIDIA RTX A4000": "RTX A4000",
            "Quadro P2000": "Quadro P2000",
            "AMD Radeon RX 6800 XT": "RX 6800 XT",
            "Intel(R) UHD Graphics 630": "UHD 630",
            "Intel(R) Arc(TM) A770 Graphics": "Arc A770",
            "AMD Radeon Graphics": "AMD Radeon Graphics",  # nothing would be left: keep it
            "Radeon": "Radeon",
            "": "",
        }
        for name, short in cases.items():
            with self.subTest(name):
                self.assertEqual(gpu_short_name(name), short)

    def test_cpu_model_from_cpuinfo(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            path = write_cpuinfo(Path(folder) / "cpuinfo", "AMD Ryzen 5 5600X 6-Core Processor")
            self.assertEqual(read_cpu_model(path), "AMD Ryzen 5 5600X 6-Core Processor")
            (Path(folder) / "arm").write_text(
                "processor\t: 0\nBogoMIPS\t: 108.00\nmodel\t\t: 1\n\nHardware\t: BCM2835\nModel\t\t: Raspberry Pi 4\n",
                encoding="utf-8")
            self.assertEqual(read_cpu_model(Path(folder) / "arm"), "BCM2835")  # a bare model number is not a name
            (Path(folder) / "board").write_text("processor\t: 0\nBogoMIPS\t: 108.00\n\nHardware\t: BCM2835\n",
                                                encoding="utf-8")
            self.assertEqual(read_cpu_model(Path(folder) / "board"), "BCM2835")
            self.assertEqual(read_cpu_model(Path(folder) / "missing"), "")


class HwmonTests(unittest.TestCase):
    def setUp(self) -> None:
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)

    def test_scan_lists_temperatures_and_fans_in_hwmon_order(self) -> None:
        sensors = scan_hwmon(make_hwmon(self.root / "hwmon", DESKTOP))
        self.assertEqual([sensor.name for sensor in sensors], [
            "nvme/temp1", "nvme/temp2", "nvme/temp1", "k10temp/temp1", "k10temp/temp4",
            "asusec/fan1", "asusec/temp1", "asusec/temp2", "asusec/temp3", "asusec/temp4",
            "jc42/temp1", "iwlwifi_1/temp1",
        ])
        tctl = sensors[3]
        self.assertEqual((tctl.label, tctl.path.name, tctl.path.parent.name), ("tctl", "temp1_input", "hwmon2"))
        self.assertEqual(sensors[10].label, "")
        self.assertEqual(scan_hwmon(self.root / "nothing here"), [])

    def test_hwmon10_comes_after_hwmon9(self) -> None:
        chips = [(f"chip{index}", {"temp1": (None, 1000 * index)}) for index in range(12)]
        sensors = scan_hwmon(make_hwmon(self.root / "hwmon", chips))
        self.assertEqual([sensor.chip for sensor in sensors], [f"chip{index}" for index in range(12)])

    def test_processor_temperature_choice(self) -> None:
        desktop = scan_hwmon(make_hwmon(self.root / "desktop", DESKTOP))
        self.assertEqual(choose_cpu_temperature(desktop).name, "k10temp/temp1")  # Tctl, not a core or the board
        laptop = scan_hwmon(make_hwmon(self.root / "laptop", LAPTOP))
        self.assertEqual(choose_cpu_temperature(laptop).name, "coretemp/temp1")  # the package
        labelled = scan_hwmon(make_hwmon(self.root / "labelled", [
            ("nvme", {"temp1": ("Composite", 40000)}),
            ("acpitz", {"temp1": (None, 30000)}),
            ("asusec", {"temp1": ("Chipset", 60000), "temp2": ("CPU", 50000)}),
        ]))
        self.assertEqual(choose_cpu_temperature(labelled).name, "asusec/temp2")
        only_acpi = scan_hwmon(make_hwmon(self.root / "acpi", [("nvme", {"temp1": (None, 1)}),
                                                              ("acpitz", {"temp1": (None, 30000)})]))
        self.assertEqual(choose_cpu_temperature(only_acpi).name, "acpitz/temp1")
        zen = scan_hwmon(make_hwmon(self.root / "zen", [("k10temp", {"temp1": ("Tctl", 70000),
                                                                      "temp2": ("Tdie", 60000)})]))
        self.assertEqual(choose_cpu_temperature(zen).name, "k10temp/temp2")  # Tdie has no offset
        none = scan_hwmon(make_hwmon(self.root / "none", [("nvme", {"temp1": ("Composite", 1)}),
                                                          ("amdgpu", {"temp1": ("edge", 2), "fan1": (None, 900)})]))
        self.assertIsNone(choose_cpu_temperature(none))

    def test_the_users_sensor_choice_wins_and_a_wrong_one_falls_back(self) -> None:
        desktop = scan_hwmon(make_hwmon(self.root / "desktop", DESKTOP))
        self.assertEqual(choose_cpu_temperature(desktop, "asusec/temp2").name, "asusec/temp2")
        self.assertEqual(choose_cpu_temperature(desktop, " ASUSEC/TEMP2 ").name, "asusec/temp2")
        self.assertEqual(choose_cpu_temperature(desktop, "asusec/fan1").name, "k10temp/temp1")
        self.assertEqual(choose_cpu_temperature(desktop, "nope/temp9").name, "k10temp/temp1")
        self.assertEqual(choose_fan(desktop, "asusec/fan1").name, "asusec/fan1")

    def test_fan_choice(self) -> None:
        desktop = scan_hwmon(make_hwmon(self.root / "desktop", DESKTOP))
        self.assertEqual(choose_fan(desktop).name, "asusec/fan1")
        laptop = scan_hwmon(make_hwmon(self.root / "laptop", LAPTOP))
        self.assertEqual(choose_fan(laptop).name, "thinkpad/fan1")
        board = scan_hwmon(make_hwmon(self.root / "board", [
            ("amdgpu", {"fan1": (None, 1500)}),
            ("nct6798", {"fan1": ("SYS Fan 1", 0), "fan2": ("CPU Fan", 1180), "fan3": ("SYS Fan 2", 900)}),
        ]))
        self.assertEqual(choose_fan(board).name, "nct6798/fan2")  # the CPU fan
        unlabelled = scan_hwmon(make_hwmon(self.root / "unlabelled", [
            ("amdgpu", {"fan1": (None, 1500)}),
            ("nct6798", {"fan1": (None, 0), "fan2": (None, 0), "fan3": (None, 760)}),
        ]))
        self.assertEqual(choose_fan(unlabelled).name, "nct6798/fan3")  # the first one turning
        only_gpu_turns = scan_hwmon(make_hwmon(self.root / "gpu", [
            ("amdgpu", {"fan1": (None, 1500)}),
            ("nct6798", {"fan1": ("CPU Fan", 0)}),
        ]))
        self.assertEqual(choose_fan(only_gpu_turns).name, "amdgpu/fan1")
        all_still = scan_hwmon(make_hwmon(self.root / "still", [
            ("amdgpu", {"fan1": (None, 0)}),
            ("nct6798", {"fan1": (None, 0), "fan2": ("CPU Fan", 0)}),
        ]))
        self.assertEqual(choose_fan(all_still).name, "nct6798/fan2")
        no_fan = scan_hwmon(make_hwmon(self.root / "nofan", [("k10temp", {"temp1": ("Tctl", 1)})]))
        self.assertIsNone(choose_fan(no_fan))


class NvidiaTests(unittest.TestCase):
    def test_recorded_line(self) -> None:
        self.assertEqual(parse_nvidia_line(NVIDIA_LINE), {
            "index": 0, "name": "NVIDIA GeForce RTX 3060", "percent": 86.0, "temp": 79.38,
            "mem_used": 3050.0, "mem_total": 12288.0,
        })

    def test_values_the_card_does_not_report_are_left_out(self) -> None:
        self.assertEqual(parse_nvidia_line("1, Tesla K80, [N/A], 45, [Not Supported], 11441"),
                         {"index": 1, "name": "Tesla K80", "temp": 45.0, "mem_total": 11441.0})
        self.assertEqual(parse_nvidia_line("0, Card, with comma, 5, 40, 100, 200")["name"], "Card, with comma")
        self.assertEqual(parse_nvidia_line("0, X, nan, inf, 1, 2"), {"index": 0, "name": "X", "mem_used": 1.0,
                                                                   "mem_total": 2.0})

    def test_lines_that_are_not_readings(self) -> None:
        for line in ("", "\n", "NVIDIA-SMI has failed because it couldn't communicate with the NVIDIA driver.",
                     "index, name, utilization.gpu [%], temperature.gpu, memory.used [MiB], memory.total [MiB]",
                     "No devices were found", "a, b, c, d, e, f", "0, 1, 2"):
            with self.subTest(line[:30]):
                self.assertIsNone(parse_nvidia_line(line))

    def test_the_command_only_queries(self) -> None:
        probe = NvidiaSmi(index=0, interval=2.0, which=lambda name: "/usr/bin/" + name)
        self.assertEqual(probe.command(), [
            "nvidia-smi",
            "--query-gpu=index,name,utilization.gpu,temperature.gpu,memory.used,memory.total",
            "--format=csv,noheader,nounits",
            "--loop=2",
        ])
        self.assertTrue(probe.available())
        self.assertFalse(NvidiaSmi(which=lambda name: None).available())
        self.assertEqual(NvidiaSmi(interval=0.2).command()[-1], "--loop=1")


class FakeProcess:
    """Stands in for the nvidia-smi child: lines are fed by the test."""

    def __init__(self) -> None:
        self._lines: list[str] = []
        self._condition = threading.Condition()
        self._ended = False
        self.terminated = 0
        self.killed = 0
        self.stdout = self
        self.stdout_closed = False

    # the pipe
    def __iter__(self):
        return self

    def __next__(self) -> str:
        with self._condition:
            while not self._lines and not self._ended:
                self._condition.wait(5.0)
            if self._lines:
                return self._lines.pop(0)
            raise StopIteration

    def close(self) -> None:
        self.stdout_closed = True

    # the process
    def feed(self, line: str) -> None:
        with self._condition:
            self._lines.append(line)
            self._condition.notify_all()

    def end(self) -> None:
        with self._condition:
            self._ended = True
            self._condition.notify_all()

    def poll(self):
        return 0 if self._ended else None

    def terminate(self) -> None:
        self.terminated += 1
        self.end()

    def kill(self) -> None:
        self.killed += 1
        self.end()

    def wait(self, timeout: float | None = None) -> int:
        with self._condition:
            if not self._ended:
                self._condition.wait(timeout)
            if not self._ended:
                raise subprocess.TimeoutExpired("nvidia-smi", timeout)
        return 0


class NvidiaStreamTests(unittest.TestCase):
    def setUp(self) -> None:
        self.now = 100.0
        self.processes: list[FakeProcess] = []
        self.commands: list[list[str]] = []
        self.options: list[dict] = []

    def popen(self, command, **options):
        self.commands.append(list(command))
        self.options.append(options)
        process = FakeProcess()
        self.processes.append(process)
        return process

    def probe(self, **options) -> NvidiaSmi:
        probe = NvidiaSmi(popen=self.popen, which=lambda name: "/usr/bin/" + name, clock=lambda: self.now, **options)
        self.addCleanup(lambda: [process.end() for process in self.processes])
        return probe

    def until(self, predicate, timeout: float = 3.0) -> bool:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if predicate():
                return True
            time.sleep(0.002)
        return predicate()

    def test_nothing_starts_until_the_feed_is_wanted(self) -> None:
        probe = self.probe()
        self.assertEqual(probe.read(), {})
        self.assertEqual(self.processes, [])
        self.assertFalse(probe.running())

    def test_one_long_lived_process_feeds_every_read(self) -> None:
        probe = self.probe()
        probe.want(True)
        self.assertEqual(probe.read(), {})  # started, nothing printed yet
        self.assertEqual(len(self.processes), 1)
        self.assertEqual(self.commands[0], probe.command())
        self.assertIs(self.options[0]["stdin"], subprocess.DEVNULL)
        self.assertIs(self.options[0]["stderr"], subprocess.DEVNULL)
        self.assertEqual(self.options[0]["env"]["LC_ALL"], "C")
        self.processes[0].feed(NVIDIA_LINE)
        self.assertTrue(self.until(lambda: probe.read() != {}))
        self.assertEqual(probe.read()["percent"], 86.0)
        for _ in range(50):
            probe.read()
        self.assertEqual(len(self.processes), 1)  # never a process per sample
        self.processes[0].feed("0, NVIDIA GeForce RTX 3060, 12, 61, 3000, 12288\n")
        self.assertTrue(self.until(lambda: probe.read().get("percent") == 12.0))

    def test_only_the_chosen_card_is_reported(self) -> None:
        probe = self.probe(index=1)
        probe.want(True)
        probe.read()
        self.processes[0].feed(NVIDIA_LINE)
        self.processes[0].feed("1, NVIDIA GeForce GTX 1050, 3, 40, 100, 2048\n")
        self.assertTrue(self.until(lambda: probe.read() != {}))
        self.assertEqual(probe.read()["name"], "NVIDIA GeForce GTX 1050")

    def test_a_reading_goes_stale(self) -> None:
        probe = self.probe()
        probe.want(True)
        probe.read()
        self.processes[0].feed(NVIDIA_LINE)
        self.assertTrue(self.until(lambda: probe.read() != {}))
        self.now += 6.0
        self.assertNotEqual(probe.read(), {})
        self.now += 0.5
        self.assertEqual(probe.read(), {})  # older than three intervals: unknown, not a frozen number

    def test_stopping_ends_the_process_without_waiting_for_it(self) -> None:
        probe = self.probe()
        probe.want(True)
        probe.read()
        process = self.processes[0]
        process.feed(NVIDIA_LINE)
        self.assertTrue(self.until(lambda: probe.read() != {}))
        began = time.monotonic()
        probe.want(False)
        self.assertLess(time.monotonic() - began, 0.5)
        self.assertEqual(process.terminated, 1)
        self.assertFalse(probe.running())
        self.assertEqual(probe.read(), {})  # the old reading is gone and nothing restarts
        self.assertEqual(len(self.processes), 1)
        self.assertTrue(self.until(lambda: process.stdout_closed))
        probe.want(False)  # again: nothing to do
        self.assertEqual(process.terminated, 1)

    def test_a_process_that_dies_is_restarted_ever_less_often(self) -> None:
        probe = self.probe()
        probe.want(True)
        probe.read()
        self.processes[0].end()  # nvidia-smi exits on its own (driver reload, no card)
        self.assertTrue(self.until(lambda: not probe.running()))
        probe.read()
        self.assertEqual(len(self.processes), 1)  # not at once
        self.now += 29.0
        probe.read()
        self.assertEqual(len(self.processes), 1)
        self.now += 1.5
        probe.read()
        self.assertEqual(len(self.processes), 2)  # after 30 s
        self.processes[1].end()
        self.assertTrue(self.until(lambda: not probe.running()))
        self.now += 59.0
        probe.read()
        self.assertEqual(len(self.processes), 2)
        self.now += 1.5
        probe.read()
        self.assertEqual(len(self.processes), 3)  # then 60 s
        self.processes[2].feed(NVIDIA_LINE)  # a reading resets the waiting time
        self.assertTrue(self.until(lambda: probe.read() != {}))
        self.processes[2].end()
        self.assertTrue(self.until(lambda: not probe.running()))
        self.now += 30.5
        probe.read()
        self.assertEqual(len(self.processes), 4)

    def test_a_missing_program_is_not_started_again_right_away(self) -> None:
        attempts = []

        def failing(command, **options):
            attempts.append(command)
            raise FileNotFoundError("nvidia-smi")

        probe = NvidiaSmi(popen=failing, which=lambda name: None, clock=lambda: self.now)
        probe.want(True)
        for _ in range(10):
            self.assertEqual(probe.read(), {})
        self.assertEqual(len(attempts), 1)


class AmdSysfsTests(unittest.TestCase):
    def make_card(self, root: Path, busy: str = "37\n") -> Path:
        device = root / "card1" / "device"
        (device / "hwmon" / "hwmon3").mkdir(parents=True)
        (device / "gpu_busy_percent").write_text(busy, encoding="ascii")
        (device / "mem_info_vram_used").write_text(str(6246 * MIB) + "\n", encoding="ascii")
        (device / "mem_info_vram_total").write_text(str(16368 * MIB) + "\n", encoding="ascii")
        (device / "hwmon" / "hwmon3" / "temp1_input").write_text("71000\n", encoding="ascii")
        (root / "card1-DP-1").mkdir()
        (root / "renderD128").mkdir()
        return root

    def test_reads_load_memory_and_temperature(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            probe = AmdSysfs(self.make_card(Path(folder)))
            self.assertTrue(probe.available())
            self.assertEqual(probe.read(), {"name": "Radeon", "percent": 37.0, "mem_used": 6246.0,
                                            "mem_total": 16368.0, "temp": 71.0})
            probe.want(True)
            probe.want(False)

    def test_a_card_without_the_load_file_is_not_an_amd_card(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "card1" / "device").mkdir(parents=True)  # NVIDIA and Intel cards have no gpu_busy_percent
            probe = AmdSysfs(root)
            self.assertFalse(probe.available())
            self.assertEqual(probe.read(), {})
            self.assertFalse(AmdSysfs(root / "missing").available())

    def test_unreadable_values_are_left_out(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = self.make_card(Path(folder), busy="\n")
            (root / "card1" / "device" / "mem_info_vram_total").unlink()
            self.assertEqual(AmdSysfs(root).read(), {"name": "Radeon", "temp": 71.0})


class PerfFeedTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.protocol = Protocol.load()

    def setUp(self) -> None:
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.now = 500.0
        self.psutil = FakePsutil()
        self.gpu = FakeGpu()
        self.route = "enp5s0"
        self.logs: list[str] = []

    def feed(self, chips=DESKTOP, psutil_module="fake", gpus=None,
             model="AMD Ryzen 5 5600X 6-Core Processor") -> PerfFeed:
        hwmon = make_hwmon(self.root / f"hwmon-{len(list(self.root.iterdir()))}", chips)
        cpuinfo = write_cpuinfo(self.root / "cpuinfo", model)
        probes = [self.gpu] if gpus is None else gpus
        return PerfFeed(
            logger=self.logs.append,
            psutil_module=self.psutil if psutil_module == "fake" else psutil_module,
            hwmon=hwmon,
            cpuinfo=cpuinfo,
            route=lambda: self.route,
            gpu_probes=lambda feed: list(probes),
            clock=lambda: self.now,
        )

    def assert_valid(self, fields: dict) -> None:
        self.assertTrue(feeds.contract_accepts(self.protocol, "info.perf", {"generation": 1, **fields}), fields)
        self.assertEqual(feeds.undeclared_fields(self.protocol, "info.perf", fields), [])

    def test_identity(self) -> None:
        feed = self.feed()
        self.assertEqual((feed.kind, feed.message_type, feed.feature), ("perf", "info.perf", "info:perf"))
        self.assertTrue(feed.live)  # every sample is sent
        self.assertEqual((feed.interval, feed.jitter), (2.0, 0.0))
        self.assertEqual(PerfFeed.DEFAULTS, {"enabled": True, "interval_seconds": 2, "gpu_index": 0,
                                             "cpu_temp_sensor": "", "fan_sensor": ""})

    def test_first_sample_has_everything_but_the_rates(self) -> None:
        feed = self.feed()
        feed.activate()
        fields = feed.collect()
        self.assert_valid(fields)
        self.assertEqual(fields, {
            "cpuTemp": 82,  # k10temp Tctl 81.75
            "cpuName": "Ryzen 5 5600X",
            "gpuPercent": 86,
            "gpuTemp": 79,  # 79.38
            "gpuMemUsedMb": 3050,
            "gpuMemTotalMb": 12288,
            "gpuName": "RTX 3060",
            "memUsedMb": 11469,
            "memTotalMb": 31994,
            "fanRpm": 2819,
            "diskPercent": 64,
        })
        self.assertEqual(self.gpu.wanted, [True])

    def test_second_sample_adds_processor_load_and_network_rates(self) -> None:
        feed = self.feed()
        feed.activate()
        feed.collect()
        self.now += 2.0
        self.psutil.work(busy=0.74, idle=1.26)  # 37 % of two seconds
        self.psutil.traffic("enp5s0", received=26_005_504, sent=1_677_312)  # in two seconds
        fields = feed.collect()
        self.assert_valid(fields)
        self.assertEqual(fields["cpuPercent"], 37)
        self.assertEqual(fields["netDownKBps"], 12698)  # 12.4 MB/s
        self.assertEqual(fields["netUpKBps"], 819)  # 0.8 MB/s
        self.assertEqual(list(fields), ["cpuPercent", "cpuTemp", "cpuName", "gpuPercent", "gpuTemp", "gpuMemUsedMb",
                                        "gpuMemTotalMb", "gpuName", "memUsedMb", "memTotalMb", "netDownKBps",
                                        "netUpKBps", "fanRpm", "diskPercent"])
        size = len(json.dumps({"protocol": 4, "type": "info.perf", "generation": 1, **fields},
                              separators=(",", ":")).encode("utf-8"))
        self.assertLess(size, 330)

    def test_rates_restart_with_every_display_session(self) -> None:
        feed = self.feed()
        feed.activate()
        feed.collect()
        self.now += 2.0
        self.assertIn("cpuPercent", feed.collect())
        feed.deactivate()
        self.now += 3600.0  # an hour without a display
        self.psutil.traffic("enp5s0", received=10 ** 9, sent=10 ** 9)
        feed.activate()
        first = feed.collect()
        self.assertNotIn("cpuPercent", first)  # not an average over the idle hour
        self.assertNotIn("netDownKBps", first)
        self.now += 2.0
        self.assertEqual(feed.collect()["netDownKBps"], 0)
        self.assertEqual(self.gpu.wanted, [True, False, True])

    def test_network_follows_the_default_route(self) -> None:
        feed = self.feed()
        feed.activate()
        feed.collect()
        self.now += 2.0
        self.psutil.net["wlan0"] = NetIO(0, 0)
        self.route = "wlan0"  # the cable was pulled
        self.assertNotIn("netDownKBps", feed.collect())
        self.now += 2.0
        self.psutil.traffic("wlan0", received=2048 * 2, sent=1024 * 2)
        fields = feed.collect()
        self.assertEqual((fields["netDownKBps"], fields["netUpKBps"]), (2, 1))
        self.now += 2.0
        self.route = None  # offline
        self.assertNotIn("netDownKBps", feed.collect())
        self.route = "tun7"  # an interface psutil does not list
        self.now += 2.0
        self.assertNotIn("netDownKBps", feed.collect())

    def test_counters_that_restart_give_no_negative_rate(self) -> None:
        feed = self.feed()
        feed.activate()
        feed.collect()
        self.now += 2.0
        self.psutil.net["enp5s0"] = NetIO(10, 10)  # the interface was reset
        self.assertNotIn("netDownKBps", feed.collect())
        self.now += 2.0
        self.psutil.traffic("enp5s0", received=4096, sent=0)
        self.assertEqual(feed.collect()["netDownKBps"], 2)

    def test_disk_use_is_read_only_now_and_then(self) -> None:
        feed = self.feed()
        feed.activate()
        for _ in range(10):
            feed.collect()
            self.now += 2.0
        self.assertEqual(self.psutil.disk_calls, 1)
        self.now += 30.0
        self.psutil.disk = DiskUsage(1000, 700, 300)
        self.assertEqual(feed.collect()["diskPercent"], 70)
        self.assertEqual(self.psutil.disk_calls, 2)

    def test_laptop_sensors(self) -> None:
        feed = self.feed(chips=LAPTOP, model="13th Gen Intel(R) Core(TM) i7-1365U")
        feed.activate()
        fields = feed.collect()
        self.assert_valid(fields)
        self.assertEqual((fields["cpuTemp"], fields["fanRpm"], fields["cpuName"]), (45, 2400, "Core i7-1365U"))

    def test_sensor_choices_from_the_settings(self) -> None:
        feed = self.feed()
        feed.configure({**PerfFeed.DEFAULTS, "cpu_temp_sensor": "asusec/temp2", "fan_sensor": "asusec/fan1",
                        "interval_seconds": 5, "gpu_index": 1})
        feed.activate()
        self.assertEqual(feed.collect()["cpuTemp"], 71)
        self.assertEqual((feed.interval, feed.gpu_index), (5.0, 1))
        feed.configure({"interval_seconds": 0.01, "gpu_index": "x", "cpu_temp_sensor": 5, "fan_sensor": None})
        self.assertEqual((feed.interval, feed.gpu_index, feed.cpu_temp_sensor, feed.fan_sensor), (1.0, 0, "", ""))
        self.assertEqual(feed.collect()["cpuTemp"], 82)

    def test_everything_is_optional(self) -> None:
        # No psutil, no sensors, no graphics card: only the name is left.
        feed = self.feed(chips=[], psutil_module=None, gpus=[])
        feed.activate()
        fields = feed.collect()
        self.assert_valid(fields)
        self.assertEqual(fields, {"cpuName": "Ryzen 5 5600X"})
        nothing = self.feed(chips=[], psutil_module=None, gpus=[], model="")
        with self.assertRaisesRegex(FeedError, "no PC statistics"):
            nothing.collect()

    def test_no_graphics_card(self) -> None:
        feed = self.feed(gpus=[FakeGpu(available=False)])
        feed.activate()
        fields = feed.collect()
        self.assert_valid(fields)
        self.assertFalse([key for key in fields if key.startswith("gpu")])
        self.assertIn("memTotalMb", fields)

    def test_a_card_that_reports_only_part_is_sent_in_part(self) -> None:
        self.gpu.sample = {"index": 0, "name": "NVIDIA Tesla K80", "temp": 45.0}
        feed = self.feed()
        feed.activate()
        fields = feed.collect()
        self.assert_valid(fields)
        self.assertEqual({key: value for key, value in fields.items() if key.startswith("gpu")},
                         {"gpuTemp": 45, "gpuName": "Tesla K80"})
        self.gpu.sample = {}
        self.assertFalse([key for key in feed.collect() if key.startswith("gpu")])

    def test_the_first_available_probe_is_used(self) -> None:
        amd = FakeGpu({"name": "Radeon", "percent": 10.0})
        feed = self.feed(gpus=[FakeGpu(available=False), amd, self.gpu])
        feed.activate()
        self.assertEqual(feed.collect()["gpuName"], "Radeon")
        self.assertEqual((amd.wanted, self.gpu.wanted), ([True], []))

    def test_one_broken_source_does_not_hide_the_others_and_is_logged_once(self) -> None:
        feed = self.feed()
        self.psutil.virtual_memory = lambda: (_ for _ in ()).throw(RuntimeError("no meminfo"))
        self.gpu.read = lambda: (_ for _ in ()).throw(OSError("driver gone"))
        feed.activate()
        for _ in range(3):
            fields = feed.collect()
            self.now += 2.0
        self.assert_valid(fields)
        self.assertNotIn("memUsedMb", fields)
        self.assertNotIn("gpuPercent", fields)
        self.assertEqual((fields["cpuTemp"], fields["diskPercent"]), (82, 64))
        self.assertEqual(len([line for line in self.logs if "memory unavailable" in line]), 1)
        self.assertEqual(len([line for line in self.logs if "graphics unavailable" in line]), 1)

    def test_a_sensor_that_disappears_is_looked_for_again(self) -> None:
        feed = self.feed()
        feed.activate()
        self.assertEqual(feed.collect()["cpuTemp"], 82)
        chosen = feed._cpu_sensor.path
        chosen.unlink()  # the module was reloaded
        self.assertNotIn("cpuTemp", feed.collect())
        chosen.write_text("65250\n", encoding="ascii")
        self.assertEqual(feed.collect()["cpuTemp"], 65)

    def test_out_of_range_readings_are_clamped_into_the_contract(self) -> None:
        self.gpu.sample = {"index": 0, "name": "N" * 100, "percent": 250.0, "temp": -20.0,
                           "mem_used": 9e9, "mem_total": 9e9}
        feed = self.feed(chips=[("k10temp", {"temp1": ("Tctl", 999000)}), ("nct", {"fan1": (None, 10 ** 7)})])
        feed.activate()
        fields = feed.collect()
        self.assert_valid(fields)
        self.assertEqual((fields["gpuPercent"], fields["gpuTemp"], fields["cpuTemp"], fields["fanRpm"]),
                         (100, 0, 150, 100000))

    def test_stopping_stops_the_graphics_helper(self) -> None:
        feed = self.feed()
        feed.activate()
        feed.collect()
        feed.deactivate()
        feed.close()
        self.assertEqual(self.gpu.wanted, [True, False, False])
        feed.configure(dict(PerfFeed.DEFAULTS))  # a settings change drops the probe (and stops it) too
        self.assertEqual(self.gpu.wanted[-1], False)

    def test_a_display_leaving_during_a_sample_leaves_no_helper_behind(self) -> None:
        feed = self.feed()
        feed.activate()
        feed.collect()
        real_read = self.gpu.read

        def leaving_read() -> dict:
            feed._wanted = False  # deactivate() set this just before its own want(False) was overtaken
            return real_read()

        self.gpu.read = leaving_read
        self.gpu.wanted.clear()
        feed.collect()
        self.assertEqual(self.gpu.wanted, [False])  # the sample itself stops the helper again

    def test_creating_the_feed_reads_nothing(self) -> None:
        class Untouchable:
            def __getattr__(self, name):
                raise AssertionError(f"psutil.{name} used at construction")

        PerfFeed(logger=self.logs.append, psutil_module=Untouchable(), hwmon=self.root / "none",
                 cpuinfo=self.root / "none", gpu_probes=lambda feed: (_ for _ in ()).throw(AssertionError("probed")))

    def test_real_module_defaults(self) -> None:
        self.assertEqual(perf.FIELD_ORDER[0], "cpuPercent")
        fields = set(self.protocol.messages["info.perf"]["fields"]) - {"generation"}
        self.assertEqual(set(perf.FIELD_ORDER), fields)  # every contract field can be filled, none is invented


if __name__ == "__main__":
    unittest.main()
