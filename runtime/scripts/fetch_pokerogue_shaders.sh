#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-only
# PokeRogue's own shaders (AGPL-3.0-only, hash-checked, not committed): its Phaser 3 shaders
# (src/pipelines/glsl of a pinned commit) into third_party/pokerogue/, which tests/shaders compares
# js/webgl.js's rewrites with and the dev build's shader benchmark (bench/) draws; its Phaser 4 ones
# (src/render-nodes/glsl, the game's since 2026-12) into third_party/pokerogue/v4/ for tests/shaders4.
set -euo pipefail
cd "$(dirname "$0")/.."
POKEROGUE=0816f506d12b91b3f62ef6d840954fefb921685a # 2026-10-20
mkdir -p third_party/pokerogue
while read -r sum name; do
  f=third_party/pokerogue/$name
  [ -f "$f" ] || curl -sfL "https://raw.githubusercontent.com/pagefaultgames/pokerogue/$POKEROGUE/src/pipelines/glsl/$name" -o "$f"
  echo "$sum  $f" | sha256sum -c --quiet
done <<'LIST'
f5c93b669da3a2366525f9909f735b79a4c8402b7b60b7b5f7747e83532c9f16 sprite-frag-shader.frag
b16ec24efe382b3e27817533976b20828ab1cd4d8d813f308135855be78e4613 field-sprite-frag-shader.frag
e04bee4512705fcea568017b5ee0b9ab5fbb8b98be941a7375cb6b636a7e8f7f sprite-shader.vert
LIST
POKEROGUE4=2a0dcdb0ae664dfea4496fa9b87dc17e296215b5 # 2026-12-12
mkdir -p third_party/pokerogue/v4
while read -r sum name; do
  f=third_party/pokerogue/v4/$name
  [ -f "$f" ] || curl -sfL "https://raw.githubusercontent.com/pagefaultgames/pokerogue/$POKEROGUE4/src/render-nodes/glsl/$name" -o "$f"
  echo "$sum  $f" | sha256sum -c --quiet
done <<'LIST'
d7c74e736196eef9e1c9b3432a957d1464d25129d1da1eae08b960028815903e field-sprite-header.glsl
37a23a95397a0c65d093b5374fef2e946be524541b4d79d4627ae8150c7aaed0 field-sprite-process.glsl
b125ad48f87bae3424e958a48d9f69c2b423853f92fb141717194f7e27e40908 sprite-frag-shader.frag
0b4c54043a854fbb8db03ef5dcc7d751dcfc531466a47e92b6f5058a26d46eb2 sprite-shader.vert
LIST
