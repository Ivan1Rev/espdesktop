#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "$0")" && pwd)"

if [[ "$(uname -s)" != "Darwin" ]]; then
  echo "EspDesktop can only run on macOS."
  exit 1
fi

if ! command -v swift >/dev/null 2>&1; then
  echo "Swift is unavailable. Install Xcode from Apple's developer tools, open it once, then try again."
  exit 1
fi

cd "$SCRIPT_DIR"
# Music on the display reads macOS Now Playing through the MediaRemote adapter.
# Without cmake the app still runs and follows Apple Music and Spotify only.
if "$SCRIPT_DIR/Packaging/build_mediaremote_adapter.sh" "$SCRIPT_DIR/.build/mediaremote-adapter"; then
  export ESPDESKTOP_MEDIAREMOTE_ADAPTER_DIR="$SCRIPT_DIR/.build/mediaremote-adapter"
else
  echo "Continuing without the MediaRemote adapter (install cmake to include it)."
fi
echo "Building and starting EspDesktop…"
echo "Leave this Terminal window open while testing. Stop the app with Control-C."
swift run "EspDesktop"
