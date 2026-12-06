"""Media transport actions (play/pause, next, previous) through MPRIS/playerctl.

Display firmware 1.6 retired the Companion now-playing card and its
``media.play_pause``/``media.next``/``media.previous`` cards. These controls are
offered instead as ordinary Companion actions: they appear in the display
editor's application list (Companion -> App) and run ``playerctl`` on the
player that is playing, or the most recently active one.
"""
from __future__ import annotations

import os
import shutil
import subprocess

# id -> (label, playerctl command). The underscore keeps these ids out of the
# display editor's App Volume list (its app ids allow only letters, digits,
# "." and "-"), while app cards and icons accept it.
ACTIONS: dict[str, tuple[str, str]] = {
    "linux.media.play_pause": ("Play / Pause", "play-pause"),
    "linux.media.next_track": ("Next Track", "next"),
    "linux.media.previous_track": ("Previous Track", "previous"),
}


def available() -> bool:
    return shutil.which("playerctl") is not None


def is_media_action(action_id: str) -> bool:
    return action_id in ACTIONS


def catalogue_items() -> list[dict]:
    if not available():
        return []
    return [{"id": action_id, "label": label} for action_id, (label, _) in ACTIONS.items()]


def icon_kind(action_id: str) -> str | None:
    """The glyph drawn on the card ("play-pause", "next" or "previous"); see icons.media_icon_rgb565a8."""
    entry = ACTIONS.get(action_id)
    return entry[1] if entry else None


def _playerctl(*args: str, timeout: float = 2.0) -> subprocess.CompletedProcess[str] | None:
    environment = dict(os.environ)
    environment["LC_ALL"] = "C"
    try:
        return subprocess.run(["playerctl", *args], capture_output=True, text=True, timeout=timeout,
                              check=False, env=environment)
    except (OSError, subprocess.SubprocessError):
        return None


def choose_player(statuses: list[tuple[str, str]]) -> str | None:
    """Prefer a playing player, then a paused one, then the first listed."""
    for wanted in ("Playing", "Paused"):
        for name, status in statuses:
            if status == wanted:
                return name
    return statuses[0][0] if statuses else None


def player_statuses() -> list[tuple[str, str]]:
    result = _playerctl("-a", "metadata", "--format", "{{playerInstance}}\t{{status}}")
    statuses: list[tuple[str, str]] = []
    if result is not None and result.returncode == 0:
        for line in result.stdout.splitlines():
            name, _, status = line.partition("\t")
            if name and name not in (item[0] for item in statuses):
                statuses.append((name, status.strip()))
    if not statuses:
        # A player without track metadata is still listed by -l.
        listed = _playerctl("-l")
        if listed is not None and listed.returncode == 0:
            statuses = [(line.strip(), "") for line in listed.stdout.splitlines() if line.strip()]
    return statuses


def perform(action_id: str) -> tuple[str, str]:
    """Run a transport command. Blocking; run it off the Qt thread."""
    if action_id not in ACTIONS:
        return "not_allowed", "Unknown media action."
    if not available():
        return "failed", "playerctl is not installed."
    label, command = ACTIONS[action_id]
    player = choose_player(player_statuses())
    if player is None:
        return "not_found", "No media player is running."
    result = _playerctl("-p", player, command)
    if result is None or result.returncode != 0:
        return "failed", f"{player} did not accept {label}."
    return "performed", f"{label} ({player})"
