# Runtime

A small purpose-built "browser" that runs the PokeRogue web client: QuickJS-ng plus just the web APIs
the game and Phaser use. The same code builds for the PS Vita (vitaGL, sceCtrl, sceAudio) and for
Linux (SDL2 + OpenGL ES 2), where most development and testing happens headless in Docker.

## Layout
| file | what it does |
|---|---|
| `src/main.c` | config, frame loop, `[perf]`/`[mem]` log lines, watchdog, test control channel, app restart (the debug features: `PKR_DEBUG`, not in player builds) |
| `src/platform_vita.c`, `src/platform_sdl.c` | screen, input (W3C "standard" gamepad), audio output, threads |
| `src/js_host.c` | QuickJS setup, ES module loader with bytecode cache, URL resolution, `__native` helpers |
| `src/gamefix.c` | exact rewrites of the game's code with the same results and less work, applied as a chunk is compiled (`gamefix=0` in config.txt: off) |
| `src/net.c` | HTTP on libcurl in a worker thread; disk cache for versioned assets; the offline game's zip |
| `src/gl.c` | WebGL 1 as native functions; screen scaling; texture eviction when GPU memory runs short |
| `src/canvas2d.c` | images (decoded on a worker thread), fonts with per-character fallback, Canvas 2D on plutovg |
| `src/fastpath.c` | Phaser's container walk, sprite batching, uniforms and flushes in C (see `js/fastpath.js`) |
| `src/fastpath4.c` | the same for Phaser 4 (the game's since 2026-12): uniforms, images/sprites/texts and containers in C (see `js/fastpath4.js`) |
| `src/audio.c`, `src/audio_m4a.c` | Web Audio backend: decoder thread (WAV, MP3, AAC) and mixer |
| `src/savecrypt.c` | native AES for the game's save encryption (crypto-js compatible) |
| `src/launcher.c`, `src/offline_install.c` | start screen; downloading/updating the offline game |
| `src/osk.c`, `src/dialogs.c`, `src/overlay.c` | built-in keyboard; QR codes, notices, file picker; status screens |
| `src/profiler.c` | sampling profiler for logs from the console |
| `js/bootstrap.js` | loads the shim, fetches `index.html`, runs it like a browser; Phaser adjustments |
| `js/core.js` | console, timers, rAF, events, URL, TextEncoder, base64, crypto, Intl polyfill |
| `js/dom.js` | DOM tree, HTML parser, selectors, elements, document/window, FontFace, downloads, file inputs |
| `js/canvas2d.js`, `js/webgl.js` | CanvasRenderingContext2D and WebGLRenderingContext on the natives |
| `js/compat.js` | what did not fit this version of the game: listed in the log at every start (`[compat]`), a message on screen when it is new |
| `js/net.js`, `js/storage.js` | fetch, XMLHttpRequest, Blob, FileReader; localStorage and cookies |
| `js/input.js`, `js/audio.js` | navigator, keyboard/pointer events, Gamepad API, text fields; Web Audio |
| `js/fastpath.js`, `js/fastpath4.js`, `js/lazy_ui.js`, `js/i18n_cache.js`, `js/savecrypt.js` | performance: native rendering paths, UI built on first use, translation cache, native save encryption |

## Build and run (all in Docker)
```bash
./scripts/fetch_deps.sh      # pinned third-party sources into third_party/
./scripts/build_linux.sh     # -> build-linux/pokerogue-rt
./scripts/build_vita.sh      # -> build-vita/pokerogue-<VERSION>.vpk
./scripts/run_linux.sh --control .cache/control.txt                        # live pokerogue.net
./scripts/run_linux.sh --data .cache/offline --control .cache/control.txt  # offline game in .cache/offline
./scripts/run_vita3k.sh 240  # crash check in Vita3K (its timings mean nothing)
```
Everything the runtime writes (HTTP cache, `localStorage.json`, `cookies.json`, `log.txt`) goes to the
data folder (`.cache/data/` by default, `ux0:data/pokerogue/` on the Vita).

While it runs, drive it with `scripts/drive.sh`, which appends to the control file:
```bash
./scripts/drive.sh "key Space" "sleep 2" "shot .cache/shots/title.png"
./scripts/drive.sh "eval document.title"
./scripts/drive.sh "evalfile scripts/probe_verify_render.js"
```

### Playing without an account (testing)
The live site needs a login, and the login API shouldn't be hammered from a server. For testing,
use the offline game: put Admiral-Billy's `game.zip` (or let the start screen download it) in a data
folder such as `.cache/offline/` and run with `--data .cache/offline`. It plays as a guest.
`scripts/drive_to_battle.sh` drives a fresh save into the first battle (timing-sensitive; check with
a screenshot).
For profiles and probes, `scripts/run_saved_battle.sh` is the reliable route: it copies a
`localStorage-offline.json` snapshot that holds a saved run (default `.cache/session.json`) into the
data folder, starts the runtime in the background and presses Continue and through the battle messages,
checking the game's UI mode, until the command menu (about 35 s on desktop). Make the snapshot once by
playing any offline run to a battle and copying the data folder's `localStorage-offline.json`.
`fixtures/run-wave163.json` is a committed one: a real late run (classic, wave 163 in the Volcano, six
Pokémon at levels 144-153, 52 items, 43 of them held: long item lists, a busy field) with its seed, ids,
timestamp, play time, money and score scrambled by `scripts/make_save_fixture.py`, which makes such a
fixture from any exported run (`sessionData*.prsv`). It needs the offline game 1.12.1.1 or newer.
`fixtures/run-wave199.json` is the same player's run at its end: wave 199 in the End biome, six
Pokémon at level 200, 47 items (37 held).

### Checking native fast paths
Every replacement of Phaser code is checked against Phaser's own output with animations frozen:
`scripts/probe_verify_render.js` (vertex data per flush), `probe_verify_uniforms.js` (GL uniform
calls), `probe_verify_batching.js` (draw calls, texture binds, uploaded vertex bytes) and
`probe_verify_pipeline.js` (every WebGL call, for the pipeline machinery and shape renderers).
`tests/phaser/` runs the first three on a Phaser scene without the game (CI does this on every push).
[../docs/render-coverage.md](../docs/render-coverage.md) lists which draw features and screens take
the native paths.

### Tests
`scripts/lint.sh`, `scripts/test_linux.sh` and `scripts/test_vita3k.sh` (test pages in `tests/`)
run in CI on every push; see "Tests" in [../docs/development.md](../docs/development.md).

## Status
See the [root README](../README.md) and the open items in [../docs/PLAN.md](../docs/PLAN.md).
Measurements and the reasons behind each change are in [../docs/phase1-findings.md](../docs/phase1-findings.md).
