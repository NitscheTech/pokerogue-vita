#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only
# Build the Vita .vpk in the official VitaSDK Docker image (output: build-vita/pokerogue-<VERSION>.vpk).
# PKR_DEV=1: the dev build (build-vita-dev/pokerogue-<VERSION>-dev.vpk), which carries the updater app
# that installs test builds (updater/updater.c, also on its own in build-vita-dev/pokerogue-updater.vpk).
# On GitHub Actions the dev build looks for test builds in the repository that built it (a fork's
# dev build updates from the fork: GITHUB_REPOSITORY, src/devtools.c).
set -euo pipefail
cd "$(dirname "$0")/.."
. scripts/docker_user.sh
./scripts/build_vita_curl.sh >/dev/null
./scripts/build_vita_vitagl.sh >/dev/null
if [ "${PKR_DEV:-}" = 1 ]; then dir=build-vita-dev dev=ON suffix=-dev; else dir=build-vita dev=OFF suffix=; fi
docker run --rm "${DOCKER_USER[@]}" -e PKR_COMMIT="$(scripts/build_id.sh)" -e PKR_REPO="${GITHUB_REPOSITORY:-}" -e DIR="$dir" -e DEV="$dev" -v "$PWD":/w -w /w vitasdk/vitasdk:latest sh -c '
  cmake -S . -B "$DIR" -DVITA=ON -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake -DCMAKE_BUILD_TYPE=Release -DPKR_COMMIT="$PKR_COMMIT" -DPKR_REPO="$PKR_REPO" -DPKR_DEV="$DEV" >/dev/null &&
  cmake --build "$DIR" -j4 > "$DIR/build.log" 2>&1; rc=$?
  grep -E "error|undefined reference|warning: implicit" "$DIR/build.log" | sort -u | head -60
  exit $rc' || { echo "build_vita: the build failed (full output: $dir/build.log)" >&2; exit 1; }
ls -la "$dir/pokerogue-$(cat VERSION)$suffix.vpk"
