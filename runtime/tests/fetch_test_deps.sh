#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only
# Test-only files into third_party/test/ (not committed), served next to the test pages by
# tests/run_page.sh and tests/run_vita3k_page.sh. Each is checked against a known hash.
# - Phaser 3.90.0 (MIT), the version PokeRogue uses: tests/phaser/ runs the native fast paths against
#   Phaser's own code. ES module build, from the npm registry.
# - Phaser 4.3.0 (MIT), the version PokeRogue uses since 2026-12-19 (4.2.1 before): tests/phaser4/ runs js/fastpath4.js
#   against Phaser's own code. ES module build, from the npm registry.
# - rex's BBCodeText plugin (phaser3-rex-plugins 1.80.20, MIT), the version PokeRogue uses:
#   tests/phaser/ checks js/fastpath.js's lazy drawing of it against its own. One file of the npm
#   package (the whole package is ~100 MB), through jsDelivr's npm mirror.
# - rex's BBCodeText plugin for Phaser 4 (phaser4-rex-plugins 4.2.0, MIT), the game's since 2026-12:
#   tests/phaser4/ checks js/fastpath4.js's lazy drawing of it. jsDelivr refuses the package (over
#   its size limit), so one file of the npm tarball (29 MB).
# - PokeRogue's own shaders (scripts/fetch_pokerogue_shaders.sh): tests/shaders/ compares them with
#   js/webgl.js's rewrites, pixel for pixel.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p third_party/test

PHASER=3.90.0
PHASER_SHA256=c4e3a8da498ab94aa8859c7a32cb89140d94bfd95d769bee36a98cdef1bea6e6
if [ ! -f third_party/test/phaser.js ]; then
  tmp=$(mktemp -d)
  trap 'rm -rf "$tmp"' EXIT
  curl -sfL "https://registry.npmjs.org/phaser/-/phaser-$PHASER.tgz" -o "$tmp/phaser.tgz"
  echo "$PHASER_SHA256  $tmp/phaser.tgz" | sha256sum -c --quiet
  tar -xzf "$tmp/phaser.tgz" -C "$tmp" package/dist/phaser.esm.min.js
  mv "$tmp/package/dist/phaser.esm.min.js" third_party/test/phaser.js
fi

# Phaser 4.3.0 (MIT), the version PokeRogue uses since 2026-12-19: tests/phaser4/ checks js/fastpath4.js.
PHASER4=4.3.0
PHASER4_SHA256=96e20860d1b39f64c2a9f06565d54a47b77c80ec5bb23647836ef2dcd4cd7b5d
if [ ! -f third_party/test/phaser4.js ] || ! grep -q '"4.3.0"\|VERSION:"4.3.0' third_party/test/phaser4.js; then
  tmp4=$(mktemp -d)
  curl -sfL "https://registry.npmjs.org/phaser/-/phaser-$PHASER4.tgz" -o "$tmp4/phaser.tgz"
  echo "$PHASER4_SHA256  $tmp4/phaser.tgz" | sha256sum -c --quiet
  tar -xzf "$tmp4/phaser.tgz" -C "$tmp4" package/dist/phaser.esm.min.js
  mv "$tmp4/package/dist/phaser.esm.min.js" third_party/test/phaser4.js
  rm -rf "$tmp4"
fi

REX=1.80.20
REX_SHA256=ada801c34c0a8eb0a4fb77c76d93faace43313deceed9f93cae0352c5912069f
if [ ! -f third_party/test/rexbbcodetextplugin.js ]; then
  curl -sfL "https://cdn.jsdelivr.net/npm/phaser3-rex-plugins@$REX/dist/rexbbcodetextplugin.min.js" -o third_party/test/rexbbcodetextplugin.js.part
  echo "$REX_SHA256  third_party/test/rexbbcodetextplugin.js.part" | sha256sum -c --quiet
  mv third_party/test/rexbbcodetextplugin.js.part third_party/test/rexbbcodetextplugin.js
fi

REX4=4.2.0
REX4_SHA256=62210993e39b0ca8cb70eecc60fa1b222edb6cf8c6ac9106aa71ef50a9641919
if [ ! -f third_party/test/rexbbcodetextplugin4.js ]; then
  tmpr=$(mktemp -d)
  curl -sfL "https://registry.npmjs.org/phaser4-rex-plugins/-/phaser4-rex-plugins-$REX4.tgz" -o "$tmpr/rex.tgz"
  echo "$REX4_SHA256  $tmpr/rex.tgz" | sha256sum -c --quiet
  tar -xzf "$tmpr/rex.tgz" -C "$tmpr" package/dist/rexbbcodetextplugin.min.js
  mv "$tmpr/package/dist/rexbbcodetextplugin.min.js" third_party/test/rexbbcodetextplugin4.js
  rm -rf "$tmpr"
fi

# PokeRogue's shaders: the same pinned copies the dev build's benchmark uses.
scripts/fetch_pokerogue_shaders.sh
mkdir -p third_party/test/pokerogue/v4
cp third_party/pokerogue/*.* third_party/test/pokerogue/
cp third_party/pokerogue/v4/* third_party/test/pokerogue/v4/
ls -la third_party/test third_party/test/pokerogue
