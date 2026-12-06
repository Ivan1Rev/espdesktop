"""Hyprland support: focus or close an app's window, lock the screen, read the lock state.

Used instead of KWin scripting and loginctl when the companion runs inside a
Hyprland session (HYPRLAND_INSTANCE_SIGNATURE is set).
"""
from __future__ import annotations

import json
import os
import re
import subprocess
import time
from pathlib import Path

from .catalogue import DesktopApp

# The lock global registered by the quickshell desktop shell (its Super+L action).
LOCK_GLOBAL = "quickshell:lock"
# A window address as hyprctl reports it; it is put into a Lua string, so nothing else passes.
_ADDRESS = re.compile(r"0x[0-9a-fA-F]{1,16}")


def running() -> bool:
    return bool(os.environ.get("HYPRLAND_INSTANCE_SIGNATURE"))


def _hyprctl(*args: str, timeout: float = 2.0) -> subprocess.CompletedProcess[str] | None:
    try:
        return subprocess.run(["hyprctl", *args], capture_output=True, text=True, timeout=timeout, check=False)
    except (OSError, subprocess.SubprocessError):
        return None


def query(*args: str, timeout: float = 2.0) -> object | None:
    """Parsed ``hyprctl -j`` output, or None. hyprctl exits 0 even for an unknown request."""
    result = _hyprctl("-j", *args, timeout=timeout)
    if result is None or result.returncode != 0:
        return None
    try:
        return json.loads(result.stdout)
    except json.JSONDecodeError:
        return None


def _dispatch(lua: str) -> bool:
    result = _hyprctl("dispatch", lua)
    if result is None or result.returncode != 0:
        return False
    out = (result.stdout + result.stderr).strip().lower()
    return out.startswith("ok") or out == ""


def session_locked() -> bool | None:
    """Whether Hyprland holds a session lock (any ext-session-lock locker); None if unknown.

    hyprlock and quickshell lock screens never set logind's LockedHint, so this
    is the reliable lock state on Hyprland.
    """
    value = query("locked", timeout=1.0)
    locked = value.get("locked") if isinstance(value, dict) else None
    return locked if isinstance(locked, bool) else None


def wait_until_locked(seconds: float) -> bool | None:
    """Poll the session lock: True once locked, False if it never locked, None if unknown."""
    deadline = time.monotonic() + seconds
    while True:
        state = session_locked()
        if state is None or state:
            return state
        if time.monotonic() >= deadline:
            return False
        time.sleep(0.1)


def global_registered(name: str) -> bool:
    entries = query("globalshortcuts")
    return isinstance(entries, list) and any(isinstance(entry, dict) and entry.get("name") == name
                                             for entry in entries)


def lock_screen() -> bool:
    """Lock with the shell's own lock screen (the Super+L action), if a shell registered it.

    Hyprland answers "ok" to a global shortcut that nobody registered, so this
    checks the registration first and returns False when nothing would lock.
    """
    return global_registered(LOCK_GLOBAL) and _dispatch(f'hl.dsp.global("{LOCK_GLOBAL}")')


def active_window_classes(timeout: float = 1.0) -> set[str] | None:
    """Lower-case class and initialClass of the active window; None when Hyprland cannot be asked."""
    if not running():
        return None
    window = query("activewindow", timeout=timeout)
    if window is None:
        return None
    if not isinstance(window, dict):
        return set()
    return {str(window.get(key, "")).strip().lower() for key in ("class", "initialClass")} - {""}


def app_window(app: DesktopApp, timeout: float = 1.5) -> str | None:
    """Address of the app's most recently focused window: "" when it has none, None when
    Hyprland cannot be asked. Matches class/initialClass against the app's targets."""
    if not running():
        return None
    targets = HyprlandActivator._targets(app)
    if not targets:
        return ""
    result = _hyprctl("clients", "-j", timeout=timeout)
    if result is None or result.returncode != 0:
        return None
    try:
        clients = json.loads(result.stdout)
    except json.JSONDecodeError:
        return None
    if not isinstance(clients, list):
        return None
    clients = [client for client in clients if isinstance(client, dict)]
    # Most recently focused first, so a second press returns to the same window.
    clients.sort(key=lambda c: c.get("focusHistoryID", 1 << 30) if isinstance(c.get("focusHistoryID"), int)
                 else 1 << 30)
    for target in targets:
        for client in clients:
            ids = {str(client.get(k, "")).lower() for k in ("class", "initialClass")}
            address = str(client.get("address", ""))
            if target in ids and _ADDRESS.fullmatch(address):
                return address
    return ""


def close_window_at(address: str) -> bool:
    """Ask the window at ``address`` to close (as its close button would). Never any other window."""
    if not _ADDRESS.fullmatch(address):
        return False
    return _dispatch(f'hl.dsp.window.close({{ window = "address:{address}" }})')


def close_app_window(app: DesktopApp) -> str:
    """Close the app's most recently focused window.

    Returns "performed", "not_found" (the app has no window), "not_allowed" (not
    Hyprland) or "failed" (Hyprland could not be asked or refused).
    """
    if not running():
        return "not_allowed"
    address = app_window(app)
    if address is None:
        return "failed"
    if not address:
        return "not_found"
    return "performed" if close_window_at(address) else "failed"


class HyprlandActivator:
    """Find and focus an existing window; returns False when no window matches."""

    def available(self) -> bool:
        return running()

    def activate(self, app: DesktopApp, timeout_ms: int = 1500) -> bool:
        address = app_window(app, timeout_ms / 1000)
        if not address:
            return False
        return _dispatch(f'hl.dsp.focus({{ window = "address:{address}" }})')

    @staticmethod
    def _targets(app: DesktopApp) -> list[str]:
        targets: list[str] = []

        def add(value: str | None) -> None:
            if value:
                candidate = value.strip().lower()
                if candidate and candidate not in targets:
                    targets.append(candidate)

        add(app.wm_class)
        stem = app.desktop_id[:-8] if app.desktop_id.endswith(".desktop") else app.desktop_id
        add(stem)
        add(app.name)
        if app.exec_argv:
            add(Path(app.exec_argv[0]).name)
        return targets[:8]
