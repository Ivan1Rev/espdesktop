#!/bin/bash
# Build the MediaRemote adapter that lets EspDesktop read the Mac's Now Playing
# information (song, artist, cover, position) from any player, including
# browser tabs, on macOS 15.4 and later, where Apple restricted the private
# MediaRemote framework to Apple's own programs.
#
# Upstream: https://github.com/ungive/mediaremote-adapter (BSD-3-Clause).
# The commit is pinned; the build refuses any other.
#
# Output (default .build/mediaremote-adapter):
#   MediaRemoteAdapter.framework, MediaRemoteAdapterTestClient,
#   mediaremote-adapter.pl, LICENSE
# build_standalone.sh embeds these in the app. For `swift run`, point
# ESPDESKTOP_MEDIAREMOTE_ADAPTER_DIR at the output directory.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
ADAPTER_REPOSITORY="https://github.com/ungive/mediaremote-adapter.git"
ADAPTER_COMMIT="9e9dcbe4f05e322a35e818c256b3e960c3a74f28"
OUTPUT="${1:-${PROJECT_DIR}/.build/mediaremote-adapter}"
SOURCE="${PROJECT_DIR}/.build/mediaremote-adapter-source"
STAMP="${OUTPUT}/.commit"

if [[ "$(uname -s)" != "Darwin" ]]; then
    echo "The MediaRemote adapter can only be built on macOS." >&2
    exit 1
fi
if [[ -f "${STAMP}" && "$(cat "${STAMP}")" == "${ADAPTER_COMMIT}" &&
      -d "${OUTPUT}/MediaRemoteAdapter.framework" && -x "${OUTPUT}/MediaRemoteAdapterTestClient" &&
      -f "${OUTPUT}/mediaremote-adapter.pl" ]]; then
    echo "MediaRemote adapter ${ADAPTER_COMMIT:0:7} is up to date: ${OUTPUT}"
    exit 0
fi
for tool in git cmake; do
    if ! command -v "${tool}" >/dev/null 2>&1; then
        echo "${tool} is required to build the MediaRemote adapter (brew install ${tool})." >&2
        exit 1
    fi
done

echo "Building the MediaRemote adapter ${ADAPTER_COMMIT:0:7}…"
if [[ ! -d "${SOURCE}/.git" ]]; then
    rm -rf "${SOURCE}"
    git init -q "${SOURCE}"
    git -C "${SOURCE}" remote add origin "${ADAPTER_REPOSITORY}"
fi
git -C "${SOURCE}" fetch -q --depth 1 origin "${ADAPTER_COMMIT}"
git -C "${SOURCE}" -c advice.detachedHead=false checkout -q --force FETCH_HEAD
if [[ "$(git -C "${SOURCE}" rev-parse HEAD)" != "${ADAPTER_COMMIT}" ]]; then
    echo "The MediaRemote adapter source is not the pinned commit." >&2
    exit 1
fi
git -C "${SOURCE}" clean -qfdx

cmake -S "${SOURCE}" -B "${SOURCE}/build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-13.0}" >/dev/null
cmake --build "${SOURCE}/build" --config Release >/dev/null

rm -rf "${OUTPUT}"
mkdir -p "${OUTPUT}"
ditto "${SOURCE}/build/MediaRemoteAdapter.framework" "${OUTPUT}/MediaRemoteAdapter.framework"
cp "${SOURCE}/build/MediaRemoteAdapterTestClient" "${OUTPUT}/MediaRemoteAdapterTestClient"
cp "${SOURCE}/bin/mediaremote-adapter.pl" "${OUTPUT}/mediaremote-adapter.pl"
cp "${SOURCE}/LICENSE" "${OUTPUT}/LICENSE"
printf '%s\n' "${ADAPTER_COMMIT}" > "${STAMP}"
echo "Built the MediaRemote adapter: ${OUTPUT}"
