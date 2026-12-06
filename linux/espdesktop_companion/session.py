"""Desktop session state helpers used by the display protocol."""
from __future__ import annotations

import os
import subprocess
from pathlib import Path

# How long a Hyprland lock may take to cover the screen before the Lock card
# reports failure (quickshell captures the screen first).
# MacLock starts a fresh process per lock and may take ~6-10 s to engage.
LOCK_CONFIRM_SECONDS = 12.0


def _run(argv: list[str], timeout: float = 2.0) -> subprocess.CompletedProcess[str] | None:
    try:
        return subprocess.run(argv, capture_output=True, text=True, timeout=timeout, check=False)
    except (OSError, subprocess.SubprocessError):
        return None


def session_identifier() -> str | None:
    value = os.environ.get("XDG_SESSION_ID", "").strip()
    return value or None


def _logind_session() -> str:
    # A systemd user service is not part of a login session and has no
    # XDG_SESSION_ID. logind resolves "auto" to the user's graphical session.
    return session_identifier() or "auto"


def _locked_hint() -> bool | None:
    # logind lives on the system bus; loginctl asks it there.
    result = _run(["loginctl", "show-session", _logind_session(), "-p", "LockedHint", "--value"], timeout=1.0)
    if result is not None and result.returncode == 0:
        value = result.stdout.strip().lower()
        if value in ("yes", "no"):
            return value == "yes"
    return None


def lock_state() -> bool | None:
    """True when the screen is locked, False when it is not, None when that cannot be told."""
    from . import hyprland
    if not hyprland.running():
        return _locked_hint()
    state = hyprland.session_locked()
    if state is not None:
        return state
    # ext-session-lock lockers (hyprlock, quickshell) never set LockedHint, so
    # on Hyprland a "no" from logind does not prove the screen is unlocked.
    return True if _locked_hint() else None


def is_locked() -> bool:
    return lock_state() is True


def _logind_lock() -> bool:
    result = _run(["loginctl", "lock-session", _logind_session()])
    return result is not None and result.returncode == 0


def lock_session() -> bool:
    """Lock the screen. On Hyprland this waits for the lock to take effect; run it off the Qt thread."""
    from . import hyprland
    if not hyprland.running():
        return _logind_lock()
    # The shell's own lock screen when one registered it, otherwise logind's
    # Lock signal, which hypridle and other lockers act on.
    if not (hyprland.lock_screen() or _logind_lock()):
        return False
    # Both succeed even when nothing locks, so report success only once
    # Hyprland holds a session lock (or when its lock state cannot be read).
    return hyprland.wait_until_locked(LOCK_CONFIRM_SECONDS) is not False


def timezone_identifier() -> str:
    result = _run(["timedatectl", "show", "-p", "Timezone", "--value"])
    if result is not None and result.returncode == 0:
        value = result.stdout.strip()
        if value:
            return value
    try:
        link = os.readlink("/etc/localtime")
        marker = "zoneinfo/"
        if marker in link:
            value = link.split(marker, 1)[1].strip("/")
            if value:
                return value
    except OSError:
        pass
    return "Etc/UTC"


def config_home() -> Path:
    base = os.environ.get("XDG_CONFIG_HOME")
    return Path(base) if base else Path.home() / ".config"
