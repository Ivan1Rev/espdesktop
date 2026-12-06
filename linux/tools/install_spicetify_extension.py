#!/usr/bin/env python3
"""Install the EspDesktop Spicetify extension with this computer's token and port.

Fills the template linux/spicetify/espdesktop-nowplaying.js (placeholders
__ESPDESKTOP_TOKEN__ and __ESPDESKTOP_PORT__) and writes the result to
~/.config/spicetify/Extensions/espdesktop-nowplaying.js with mode 0600. The
token is the companion's ~/.config/espdesktop-companion/spotify-token, created
here on first use exactly as the companion would create it.

It never runs spicetify and never touches Spotify: it prints the commands to
run yourself, with Spotify closed.

    python3 linux/tools/install_spicetify_extension.py [--dry-run] [--dest FILE]
"""
from __future__ import annotations

import argparse
import os
import re
import sys
import tempfile
from pathlib import Path

LINUX = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(LINUX))

from espdesktop_companion.local_ws import DEFAULT_PATH, DEFAULT_PORT  # noqa: E402
from espdesktop_companion.spotify_bridge import load_or_create_token, read_token, token_path  # noqa: E402

EXTENSION_NAME = "espdesktop-nowplaying.js"
TEMPLATE = LINUX / "spicetify" / EXTENSION_NAME
TOKEN_PLACEHOLDER = "__ESPDESKTOP_TOKEN__"
PORT_PLACEHOLDER = "__ESPDESKTOP_PORT__"
_PLACEHOLDER = re.compile(r"__ESPDESKTOP_[A-Z0-9_]+__")


class InstallError(RuntimeError):
    pass


def spicetify_extensions_dir() -> Path:
    base = os.environ.get("XDG_CONFIG_HOME")
    root = Path(base) if base else Path.home() / ".config"
    return root / "spicetify" / "Extensions"


def default_destination() -> Path:
    return spicetify_extensions_dir() / EXTENSION_NAME


def render(template: str, token: str, port: int) -> str:
    """Fill the placeholders; refuse a template whose placeholders do not match."""
    if TOKEN_PLACEHOLDER not in template:
        raise InstallError(f"the template has no {TOKEN_PLACEHOLDER} placeholder")
    text = template.replace(TOKEN_PLACEHOLDER, token)
    if PORT_PLACEHOLDER in text:
        text = text.replace(PORT_PLACEHOLDER, str(port))
    elif port != DEFAULT_PORT:
        raise InstallError(f"the template has no {PORT_PLACEHOLDER} placeholder, so --port cannot be used")
    leftover = _PLACEHOLDER.search(text)
    if leftover is not None:
        raise InstallError(f"the template has an unknown placeholder {leftover.group(0)}")
    return text


def write_private(path: Path, text: str) -> None:
    """Atomically write ``text`` with mode 0600 (the file carries the token)."""
    path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    descriptor, temporary = tempfile.mkstemp(prefix=f".{path.name}-", dir=path.parent)
    try:
        with os.fdopen(descriptor, "w", encoding="utf-8") as handle:
            handle.write(text)
            handle.flush()
            os.fsync(handle.fileno())
        os.chmod(temporary, 0o600)
        os.replace(temporary, path)
    except BaseException:
        try:
            os.unlink(temporary)
        except FileNotFoundError:
            pass
        raise


def next_steps(destination: Path) -> list[str]:
    lines = ["Next steps. Run these yourself, with Spotify closed (this tool never runs spicetify):"]
    if destination.parent != spicetify_extensions_dir():
        lines.append(f"  0. Copy {destination} to {spicetify_extensions_dir()}/ (Spicetify reads extensions there).")
    lines += [
        f"  1. spicetify config extensions {EXTENSION_NAME}",
        "  2. spicetify apply",
        "     If apply says the preprocessed Spotify data is outdated (the backup was made",
        "     with an older Spicetify), run this instead:  spicetify -n restore backup apply",
        "  3. Start Spotify. The companion log should then show",
        "     \"Spotify link: extension connected\".",
        "Spicetify copies the extension into Spotify when you apply, so apply again",
        "after re-running this installer.",
    ]
    return lines


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Fill in and install the EspDesktop Spicetify extension (never runs spicetify)."
    )
    parser.add_argument("--dry-run", action="store_true", help="show what would be written and change nothing")
    parser.add_argument("--dest", type=Path, help=f"output file or directory (default: {default_destination()})")
    parser.add_argument("--template", type=Path, default=TEMPLATE, help="extension template to fill in")
    parser.add_argument("--token-file", type=Path, help=f"companion token file (default: {token_path()})")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT, help="companion link port (default: %(default)s)")
    args = parser.parse_args(argv)

    destination: Path = args.dest or default_destination()
    if destination.is_dir():
        destination = destination / EXTENSION_NAME
    token_file: Path = args.token_file or token_path()
    if not 1024 <= args.port <= 65535:
        print("error: --port must be between 1024 and 65535", file=sys.stderr)
        return 2
    try:
        template = args.template.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as error:
        print(f"error: cannot read the extension template {args.template}: {error}", file=sys.stderr)
        return 1

    url = f"ws://127.0.0.1:{args.port}{DEFAULT_PATH}"
    try:
        if args.dry_run:
            token = read_token(token_file)
            if token is None:
                print(f"Would create the companion token {token_file} (mode 0600).")
                token = "0" * 64  # only to check the template
            render(template, token, args.port)
            print(f"Would write {destination} (mode 0600), connecting to {url}.")
            print("Dry run: nothing was written.")
        else:
            token = load_or_create_token(token_file)
            write_private(destination, render(template, token, args.port))
            print(f"Wrote {destination} (mode 0600), connecting to {url}.")
    except InstallError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    except OSError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    print()
    print("\n".join(next_steps(destination)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
