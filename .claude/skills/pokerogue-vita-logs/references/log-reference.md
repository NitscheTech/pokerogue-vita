# PokeRogue Vita log reference

What the lines of a device log mean, what is normal, and what is worth reporting. Built from the
logs of runtime 0.5x to 1.1.6 (Oct-Nov 2026). The runtime's code (krappaU/pokerogue-vita,
`runtime/src/main.c`, `js/`) is the authority when this file and a newer log disagree.

## Contents
1. Log server and log kinds
2. The start of a log
3. Game build and gamefix
4. Memory lines
5. Performance lines
6. Normal noise (don't report as problems)
7. Abnormal (report, and usually investigate)
8. Reference numbers by version

## 1. Log server and log kinds
- `$PKR_LOG_SERVER/logs` (list, `?format=json`), `/logs/logN`, `/logs/latest`. The address is the
  owner's and stays out of the repository and anything committed. Reading is open; uploading (`POST /log?key=...`) needs the console's key, which is a credential: never print,
  ask for or store it. A Claude session doesn't need it.
- Kinds: `in-game` = sent from the game while it runs (the run so far); `prev-run` = uploaded at the
  next start (the previous run's whole log, so it ends where the app was closed or died);
  `bench` = a benchmark build.
- One app run often appears twice: an `in-game` snapshot and later the `prev-run` with the same start
  (same "system clock (UTC)" on the CA bundle line and same first lines). The later one is a superset:
  analyse it, cite both ids. A 1 KB `prev-run` is the updater's own short run after a test-build
  install (lines about "system installer"/"starting the updater").
- A Vita that sleeps keeps the app running: one run can span days of wall time; `t=` in `[perf]` lines
  is play time in seconds.

## 2. The start of a log
- Line 1: `PokeRogue Vita <version> dev (<commit>), built <date>`. Dev builds are 1.1.N; the commit is
  on krappaU/pokerogue-vita `main`.
- `[start] first button press after N s` and `[start] chosen after N s`: the start screen's input.
  A large N with no `[start] the start screen didn't run for ...` line is the player waiting, not a
  freeze (1.1.1 fixed the real freeze).
- `[dev] newest test build: ... running it` / `installing it`: the dev build's self-update.
- `[audio] removed N sound files written by the previous run` (1.1.5+): the WAV cache emptied. Normal.

## 3. Game build and gamefix
- `[gamefix] <chunk>.js: rule, rule, ...` lists the rewrites applied to each game chunk as it is
  compiled. They appear only when code is compiled: after a game update (new chunk hashes, e.g.
  `battle-scene-Bssq5EFj.js`) or a runtime update. A log that loads cached code has no such lines.
- After a game update every rule should still apply. Compare the names with `runtime/src/gamefix.c`
  at the log's commit (`git show <commit>:runtime/src/gamefix.c`), not today's file: rules added later
  are naturally absent from older builds. A rule that stopped applying means the game changed that
  code: its own code runs (no breakage), but the optimisation/fix is gone; report it.
- Builds after 1.1.6 say so themselves: `[gamefix] WARNING <chunk>.js: "<rule>" not applied: the game
  changed that code` (or `matched N of M places`), logged when the rule's chunk is compiled without it.
- From 1.4.3, every start sums up all of it (gamefix rules, `js/fastpath4.js` groups, lazy menus, save
  encryption) with the title screen up: `[compat] everything applies to this version of the game`, or
  `[compat] WARNING: N ...` and a line for each with what changed (for a Phaser function its new shape,
  to put in `offer`'s checks once its code was compared). No `[compat]` line: the title never came up.
  The `[gamefix] WARNING` lines are now in every start's log too.
- First start after an update: `has no compiled code yet`, `N of N modules compiled in ~20-27 s`,
  script `evaluated after ~35-45 s`, slow frames of 20+ s and `[watchdog] main loop stuck for 5-6 s`.
  Once per update; later starts take ~18-21 s.

## 4. Memory lines
`[mem] running:` every ~40 s:
- `audio X MB decoded (M4A and WAV Y MB, M4A files Z MB; N dropped, M brought back, K WAVs written
  out) + S MB streamed music, P playing` (1.1.5+; 1.1.3-1.1.4: "M4A ..., N dropped, M decoded again").
  Decoded cries and sounds are kept within a budget (config `audiokeep`, 10 MB since 1.1.5, 6 MB of
  M4A before): X should stay near Y and Y near the budget. Before 1.1.3 audio grew without limit.
- `heap in use H MB` (malloc'd, of the 256 MB heap), `JS J MB after the last collection` (an estimate
  between collections; the `[gc]` lines are exact), `canvases`, `fonts` (~12 MB, fixed), `images A MB
  files + B MB decoded (d dropped, r decoded again in T ms)` (1.1.5+: B should stay under ~1 MB),
  `GPU textures` (video RAM, its own ~95 MB pool).
- `[gc] collected under the loading screen / after the game saved: T ms, JS heap a -> b MB`: b is what
  live JS really holds. Collections take 0.3 s early, 1.5-3 s late in a run.
- `[sprites] <reason>: unloaded n of m Pokemon sprites (...), k move animations (j kept) ...` at new
  biome, new run, title screen, or `memory` (pressure). Move animations appear from 1.1.5.
- The GC keeps ~40 MB of the heap free; heap in use near 210-220 MB means memory is getting tight.

## 5. Performance lines
- `[perf] F fps | JS per frame: avg, p50, p95, max | ... | N calls/frame | GPU ... | wave W, t=T s`
  every 10 s. p50 is the useful number. Battles: ~22-38 ms typical; busy double battles with weather
  40-50 ms (it follows draw calls); menus/title ~8 ms. A window with p50 >= 45 ms is "slow".
- `[perf] slow frame: N ms of JS` (> 1 s): normal at start-up, title load (~9 s), session load, and
  behind loading screens; worth a look elsewhere (the next `[stuck]` stack says what ran).
- `[stuck] T s into <phase>: stack`: a frame running long; the stack is the game's/runtime's code.
- `[busy] loading screen (frame running for N s)`: the runtime drew "Loading" over a long frame.
- `[prof]` lines are empty unless the sampler is on.

## 6. Normal noise (the game's own, also in a browser)
- `[warn] BattlerTag X is missing a score!`
- `[warn] AnimationManager key already exists: prompt` / `tera_sparkle` (after each title/reload)
- `[warn] Texture "PRAS- <move>" has no frame "1"`: the game makes each move animation sprite with
  frame 1 before setting its real frame; one-frame sheets warn. Count follows the moves used.
- `[error] Texture key already in use: PRAS- Psychic BG` (a background loaded twice)
- `[warn] cry/N not found`, `item_fanfare not found`, `Could not load animation file for move 'x' 404`
- `System savedata verification failed! 500 Internal Server Error`: pokerogue.net's server; the game
  reloads to the title, as in a browser.
- `[missing] navigator.xyz` / `document.xyz`: web APIs the game probes that the shim lacks (logged
  once each); new ones after a game update are worth a glance, not alarming.
- Start-up `[watchdog]`/`[stuck]` in promise jobs (compiling, initSpeciesDataRegistry, loadSystem).

## 7. Abnormal (report it)
- Uncaught JS errors / unhandled rejections, `[js]` error lines, `out of memory`, `[gc] collected when
  <x> found no memory`, `heap is nearly full`, `[sprites] stopped: <error>`.
- A gamefix rule no longer applied after a game update.
- Memory trending up: JS left by collections rising wave after wave (log246, 1.1.2: 47 -> 69 MB in 18
  waves; log263, 1.1.6: 47 -> 59 -> 59 in 28), decoded audio above its budget, decoded images
  growing, heap in use past ~210 MB.
- A `prev-run` log that stops mid-battle with no `[dev] sending the log` and no title screen: the app
  died or was closed (ask the player which); look at the last `[stuck]`, `[gc]`, `[mem]` lines.
- `[watchdog]` during play (not start-up), slow frames during battles, many slow windows.
- Anything the player reports (a screenshot, "the sound looped", "sprite of the previous Pokemon"):
  find the time in the log (wave, `t=`), read the lines around it, then the game's code (the live
  chunks at `https://pokerogue.net/assets/<chunk>.js`).

## 8. Reference numbers by version (Vita, online game)
| log | runtime | play | JS left by collections | heap peak | decoded audio end | images decoded |
|---|---|---|---|---|---|---|
| log243 | 1.1 | waves 71-103 | 47 -> 77 MB | 218 MB | 30 MB | - |
| log246 | 1.1.2 | waves 103-121, 30 min | 47 -> 69 MB | 181 MB | 27 MB | - |
| log256 | 1.1.4 | waves 121-184, 102 min | 47 -> 90 MB | 217 MB | 32 MB | 8.7 MB |
| log263 | 1.1.6 | waves 22-49, 32 min | 47 -> 59 -> 59 MB | 152 MB | 10 MB | < 0.5 MB |
