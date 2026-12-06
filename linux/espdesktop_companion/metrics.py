"""PC stats for the display's Companion stat cards (``system_metrics``).

Fields follow the Windows companion: CPU, memory, the system disk, other local
disks, battery when present, throughput of the default-route interface and the
addresses of interfaces that are up.
"""
from __future__ import annotations

import hashlib
import ipaddress
import os
import socket
import time
from pathlib import Path

from .protocol import bound

try:  # psutil is optional; without it the display shows the stats as unavailable.
    import psutil
except ImportError:  # pragma: no cover - depends on the system
    psutil = None  # type: ignore[assignment]

_SKIPPED_FILESYSTEMS = {"squashfs", "iso9660", "udf", "tmpfs", "devtmpfs", "overlay", "ramfs", "efivarfs"}
_SKIPPED_MOUNTS = ("/boot", "/efi", "/snap/", "/var/lib/", "/var/snap/")
_VIRTUAL_INTERFACES = ("lo", "docker", "veth", "br-", "virbr", "vnet", "tailscale", "zt", "wg", "tun", "tap")


def _percent(used: float, total: float) -> float:
    if total <= 0:
        return 0.0
    return round(max(0.0, min(100.0, 100.0 * used / total)), 1)


def default_route_interface(route_table: str | None = None) -> str | None:
    """Interface of the IPv4 default route from /proc/net/route."""
    if route_table is None:
        try:
            route_table = Path("/proc/net/route").read_text(encoding="ascii", errors="replace")
        except OSError:
            return None
    best: tuple[int, str] | None = None
    for line in route_table.splitlines()[1:]:
        fields = line.split()
        if len(fields) < 7 or fields[1] != "00000000":
            continue
        try:
            metric = int(fields[6])
        except ValueError:
            continue
        if best is None or metric < best[0]:
            best = (metric, fields[0])
    return best[1] if best else None


def _uuid_by_device() -> dict[str, str]:
    result: dict[str, str] = {}
    folder = Path("/dev/disk/by-uuid")
    try:
        for link in folder.iterdir():
            try:
                result[os.path.realpath(link)] = link.name
            except OSError:
                continue
    except OSError:
        pass
    return result


def storage_devices(partitions: list, usage, uuids: dict[str, str] | None = None) -> list[dict]:
    """One entry per local disk device, the system disk first with id ``startup``."""
    uuids = uuids if uuids is not None else _uuid_by_device()
    # The system disk always comes from statfs("/"), whatever backs it: a ZFS
    # dataset or composefs root is not a /dev device, and without "startup"
    # the display would lose every PC stat.
    root_device = next((part.device for part in partitions if part.mountpoint == "/"), "/")
    chosen: dict[str, tuple[str, str]] = {root_device: ("/", "")}  # device -> (mountpoint, fstype)
    for part in partitions:
        device, mount, fstype = part.device, part.mountpoint, part.fstype
        # Other mounts of the root device (btrfs subvolumes) are the system disk again.
        if device == root_device or fstype in _SKIPPED_FILESYSTEMS or not device.startswith("/dev/"):
            continue
        if mount.startswith(_SKIPPED_MOUNTS) or mount in ("/boot", "/efi"):
            continue
        previous = chosen.get(device)
        # Btrfs subvolumes share one device; keep the shortest mount point.
        if previous is None or len(mount) < len(previous[0]):
            chosen[device] = (mount, fstype)
    devices: list[dict] = []
    for device, (mount, _) in chosen.items():
        try:
            stats = usage(mount)
        except OSError:
            continue
        if not stats.total:
            continue
        system = mount == "/"
        if system:
            identifier, label = "startup", "System"
        else:
            key = uuids.get(os.path.realpath(device), device)
            identifier = "disk-" + hashlib.sha256(key.encode("utf-8")).hexdigest()[:24]
            label = os.path.basename(mount.rstrip("/")) or mount
        devices.append({
            "id": identifier,
            "label": bound(label, 96) or "Disk",
            "usagePercent": _percent(stats.used, stats.used + stats.free),
            "_system": system,
        })
    devices.sort(key=lambda item: (not item["_system"], item["label"].casefold()))
    return devices[:16]


def _address_rank(address: str) -> tuple[int, str]:
    try:
        parsed = ipaddress.ip_address(address)
    except ValueError:
        return (9, address)
    if parsed.version == 4:
        return (0, address)
    return (2 if parsed.is_link_local else 1, address)


def network_interfaces(stats: dict, addresses: dict, primary: str | None) -> list[dict]:
    entries = []
    for name, stat in stats.items():
        if not getattr(stat, "isup", False) or name == "lo" or name.startswith(_VIRTUAL_INTERFACES[1:]):
            continue
        if len(name) > 32:
            continue
        candidates = []
        for item in addresses.get(name, []):
            if item.family in (socket.AF_INET, socket.AF_INET6):
                candidates.append(str(item.address).split("%")[0])
        candidates.sort(key=_address_rank)
        address = candidates[0] if candidates and len(candidates[0]) <= 45 else ""
        entries.append({"id": name, "label": bound(name, 128), "address": address})
    entries.sort(key=lambda item: (item["id"] != primary, item["address"] == "", item["id"]))
    return entries[:32]


def cpu_busy_percent(previous, current) -> float:
    """Busy share of the CPU time between two ``psutil.cpu_times()`` samples, as psutil computes it."""
    def busy_total(times) -> tuple[float, float]:
        total = sum(times) - getattr(times, "guest", 0.0) - getattr(times, "guest_nice", 0.0)
        return total - times.idle - getattr(times, "iowait", 0.0), total

    delta = type(current)(*(max(0.0, after - before) for before, after in zip(previous, current)))
    busy, total = busy_total(delta)
    return _percent(busy, total)


class MetricsSampler:
    """Collects one ``system_metrics`` payload per call (without type/generation)."""

    def __init__(self) -> None:
        self._previous_network: tuple[str, int, float] | None = None
        self._storage: list[dict] | None = None
        self._storage_time = 0.0
        # psutil.cpu_percent() keeps its previous sample per thread, and samples
        # run on whichever worker is free, so keep the previous times here.
        self._previous_cpu = psutil.cpu_times() if psutil is not None else None

    @staticmethod
    def available() -> bool:
        return psutil is not None

    def _cpu_percent(self) -> float:
        current = psutil.cpu_times()
        previous, self._previous_cpu = self._previous_cpu, current
        return cpu_busy_percent(previous, current) if previous is not None else 0.0

    def sample(self) -> dict:
        if psutil is None:
            return {"available": False}
        cpu = self._cpu_percent()
        memory = psutil.virtual_memory()
        now = time.monotonic()
        # Disk usage changes slowly and statfs on a sleeping disk can be slow.
        if self._storage is None or now - self._storage_time >= 30:
            self._storage = storage_devices(psutil.disk_partitions(all=False), psutil.disk_usage)
            self._storage_time = now
        devices = self._storage
        system = next((device for device in devices if device["_system"]), None)
        if system is None:
            return {"available": False}
        fields: dict = {
            "cpuUsagePercent": round(cpu, 1),
            "memoryUsagePercent": _percent(memory.total - min(memory.total, memory.available), memory.total),
            "storageUsagePercent": system["usagePercent"],
            "storageDevices": [{key: value for key, value in device.items() if key != "_system"} for device in devices],
        }
        try:
            battery = psutil.sensors_battery()
        except (OSError, AttributeError, NotImplementedError):
            battery = None
        if battery is not None and battery.percent is not None and 0 <= battery.percent <= 100:
            fields["batteryPercent"] = round(float(battery.percent), 1)

        primary = default_route_interface()
        if primary:
            counters = psutil.net_io_counters(pernic=True).get(primary)
            if counters is not None:
                total = counters.bytes_sent + counters.bytes_recv
                previous = self._previous_network
                if previous and previous[0] == primary and total >= previous[1] and now > previous[2]:
                    rate = (total - previous[1]) / (now - previous[2]) / 1024
                    fields["networkThroughputKBps"] = round(max(0.0, min(1e9, rate)), 1)
                self._previous_network = (primary, total, now)
        else:
            self._previous_network = None
        try:
            fields["networkInterfaces"] = network_interfaces(psutil.net_if_stats(), psutil.net_if_addrs(), primary)
        except OSError:
            pass
        return fields
