#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only
# Download and unpack the Vita3K emulator into .cache/vita3k/squashfs-root (once per pinned build).
# Pinned to a numbered build of Vita3K/Vita3K-builds, checked against its hash: the rolling
# "continuous" build changes under us. Builds from 4236 on ask for OpenGL 4.6 (GLXBadFBConfig under
# Xvfb's software GL, which offers 4.5) and run several times slower there; build 4710 runs the tests
# on its Vulkan renderer (Mesa's lavapipe; tests/run_vita3k_page.sh), pinned 2026-12-21. To move the
# pin, check that scripts/test_vita3k.sh passes, then update both values.
set -euo pipefail
cd "$(dirname "$0")/.."
BUILD=4710
SHA256=4f9125c0fc71301dfc55ccecac52c320b39f81045b61cb9134c5693fd565f216
V3K=.cache/vita3k
[ -x "$V3K/squashfs-root/AppRun" ] && [ "$(cat "$V3K/build.txt" 2>/dev/null)" = "$BUILD" ] && exit 0
rm -rf "$V3K"
mkdir -p "$V3K"
curl -sfL -o "$V3K/Vita3K.AppImage" "https://github.com/Vita3K/Vita3K-builds/releases/download/$BUILD/Vita3K-x86_64.AppImage"
echo "$SHA256  $V3K/Vita3K.AppImage" | sha256sum -c --quiet
chmod +x "$V3K/Vita3K.AppImage"
(cd "$V3K" && ./Vita3K.AppImage --appimage-extract >/dev/null)
echo "$BUILD" > "$V3K/build.txt"
