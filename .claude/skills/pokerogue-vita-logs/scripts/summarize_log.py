#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Summarizes a PokeRogue Vita device log (log.txt as uploaded to the log server).

Usage: python3 -I summarize_log.py <logN.txt> [--gamefix runtime/src/gamefix.c]

Prints the facts a log check starts from: build and start, the game build and its gamefix rules,
waves played, errors and warnings (grouped), memory over the session, collections and sprite passes,
JS time per frame, slow frames, and how the log ends. Missing sections mean the log has no such
lines (older builds log less). It reports; judging what is abnormal is the reader's job (see
references/log-reference.md).
"""
import re
import statistics
import sys
from collections import Counter, OrderedDict


def num(s):
    try:
        return float(s)
    except (TypeError, ValueError):
        return None


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        sys.exit(2)
    path = args[0]
    gamefix_src = args[args.index("--gamefix") + 1] if "--gamefix" in args else None
    lines = open(path, errors="replace").read().split("\n")
    out = []
    p = out.append

    # ---------------------------------------------------------------- build and start
    p(f"== {path}: {len(lines)} lines")
    p(lines[0][:160] if lines else "(empty)")
    for l in lines[:60]:
        if re.match(r"\[(start|dev\] newest test build|dev\] updater|offline\] latest|net\] CA bundle|audio\] removed)", l):
            p("  " + l[:170])
    starts = [i for i, l in enumerate(lines) if l.startswith("PokeRogue Vita ") and i > 0]
    if starts:
        p(f"  (another app start inside this log at lines {starts[:5]}: the upload holds more than one run)")

    # ---------------------------------------------------------------- game build, gamefix, compile
    warned = [l for l in lines if l.startswith("[gamefix] WARNING ")]
    gf = [l for l in lines if l.startswith("[gamefix] ") and ": " in l and l not in warned]
    compat = [l for l in lines if l.startswith("[compat] ")]
    if gf or warned or compat:
        p("\n-- game build and gamefix")
        for l in compat:  # runtime 1.4.3 on, every start: what doesn't fit this game version
            p(f"  {l[:240]}")
        for l in warned:  # runtime after 1.1.6: a rule its chunk was compiled without
            p(f"  {l[:200]}")
        chunks = OrderedDict()
        for l in gf:
            name, rules = l[len("[gamefix] "):].split(": ", 1)
            chunks[name] = rules
        for name, rules in chunks.items():
            p(f"  {name}: {rules[:150]}{'…' if len(rules) > 150 else ''}")
        if gamefix_src:
            try:
                names = re.findall(r'^    \{"([^"]+)",', open(gamefix_src).read(), re.M)
                applied = " ".join(chunks.values())
                missing = [n for n in names if n not in applied]
                p(f"  rules in {gamefix_src}: {len(names)}; applied: {len(names) - len(missing)}; NOT applied: {missing or 'none'}")
            except OSError as e:
                p(f"  (can't read {gamefix_src}: {e})")
    if not gf and not warned:
        p("\n-- game build and gamefix")
        p("  no [gamefix] lines: the game's code came from the compiled cache (rules are logged when it is"
          " compiled, i.e. after a game or runtime update); look at an earlier log of the same build")
    for l in lines:
        if "has no compiled code yet" in l or re.search(r"modules compiled in|evaluated after \d+ ms", l):
            p("  " + l[:160])

    # ---------------------------------------------------------------- waves
    waves = [l for l in lines if l.startswith("[game] wave ")]
    if waves:
        p("\n-- waves")
        first, last = waves[0], waves[-1]
        p(f"  {len(waves)} wave lines; first: {first[7:110]}; last: {last[7:110]}")
        biomes = []
        for l in waves:
            m = re.match(r"\[game\] wave (\d+): ([a-z_]+)", l)
            if m and (not biomes or biomes[-1][1] != m.group(2)):
                biomes.append((m.group(1), m.group(2)))
        p("  biomes: " + ", ".join(f"{b} (from {w})" for w, b in biomes))
    ts = [num(m.group(1)) for m in (re.search(r", t=([0-9.]+) s", l) for l in lines if l.startswith("[perf] ")) if m]
    if ts:
        p(f"  play time covered by perf reports: up to t={ts[-1]:.0f} s ({ts[-1] / 60:.0f} min)")

    # ---------------------------------------------------------------- errors and warnings
    p("\n-- errors and warnings")
    bad_patterns = [
        ("uncaught JS", re.compile(r"uncaught|Uncaught|\[js\] .*Error|unhandled rejection", re.I)),
        ("out of memory", re.compile(r"out of memory|found no memory", re.I)),
        ("[error]", re.compile(r"^\[error\]")),
        ("watchdog", re.compile(r"^\[watchdog\]")),
        ("sprite unloading stopped", re.compile(r"^\[sprites\] stopped")),
        ("crash/fatal", re.compile(r"fatal|crash|abort|segfault", re.I)),
    ]
    for label, rx in bad_patterns:
        hits = [(i + 1, l) for i, l in enumerate(lines) if rx.search(l) and not l.startswith("[perf] ")]
        if hits:
            p(f"  {label}: {len(hits)}")
            for i, l in hits[:6]:
                p(f"    {i}: {l[:200]}")
    warns = Counter(re.sub(r"\d+", "N", l)[:140] for l in lines if l.startswith("[warn]"))
    if warns:
        p(f"  warnings ({sum(warns.values())}, grouped, numbers as N):")
        for w, c in warns.most_common(12):
            p(f"    {c:5}x {w}")
    stuck = [l for l in lines if l.startswith("[stuck]")]
    long_stuck = [l for l in stuck if (num(re.search(r"\[stuck\] ([0-9.]+) s", l).group(1)) or 0) >= 2] if stuck else []
    p(f"  [stuck] reports: {len(stuck)} (2 s or longer: {len(long_stuck)})")
    for l in long_stuck[:5]:
        p(f"    {l[:200]}")
    busy = sum(1 for l in lines if l.startswith("[busy]"))
    if busy:
        p(f"  loading screens over long frames ([busy]): {busy}")

    # ---------------------------------------------------------------- memory
    p("\n-- memory")
    rows, t, w = [], None, None
    au = None
    for l in lines:
        if l.startswith("[perf] "):
            m = re.search(r"wave (\d+), t=([0-9.]+) s", l)
            if m:
                w, t = m.group(1), m.group(2)
        elif l.startswith("[mem] running: audio"):
            au = l[len("[mem] running: "):]
        elif l.startswith("[mem] running: heap"):
            h = re.search(r"heap in use (\d+) MB", l)
            js = re.search(r"\| JS (\d+) MB", l)
            img = re.search(r"\+ ([0-9.]+) MB decoded", l)
            tex = re.search(r"GPU textures ([0-9.]+) MB \((\d+)\)", l)
            a = re.search(r"audio ([0-9.]+) MB decoded", au or "")
            rows.append((t, w, h and int(h.group(1)), js and js.group(1), a and a.group(1), img and img.group(1),
                         tex and f"{tex.group(1)} MB ({tex.group(2)})"))
    if rows:
        peak = max((r[2] or 0) for r in rows)
        p(f"  {len(rows)} reports; heap in use peaked at {peak} MB (256 MB heap on the Vita; the GC keeps ~40 MB free)")
        step = max(1, len(rows) // 10)
        p("  t (s)   wave  heap  JS*  audio  images  GPU textures      (*JS: an estimate between collections)")
        for r in rows[::step] + ([rows[-1]] if (len(rows) - 1) % step else []):
            p(f"  {r[0] or '-':>6}  {r[1] or '-':>4}  {r[2] or '-':>4}  {r[3] or '-':>3}  {r[4] or '-':>5}  {r[5] or '-':>6}  {r[6] or '-'}")
    if au:
        p("  last audio line: " + au[:220])
    if rows:
        last_heap = [l for l in lines if l.startswith("[mem] running: heap")][-1]
        m = re.search(r"images [^|]*", last_heap)
        if m:
            p("  last images: " + m.group(0).strip())
    gcs = [l for l in lines if l.startswith("[gc] ")]
    if gcs:
        left = [m.group(1) for m in (re.search(r"-> ([0-9.]+) MB", l) for l in gcs) if m]
        p(f"  collections: {len(gcs)}; JS left after each: {' -> '.join(left)} MB")
        for l in gcs:
            if "found no memory" in l or "heap is nearly full" in l:
                p("    " + l[:180])
        ms = [num(m.group(1)) for m in (re.search(r": ([0-9]+) ms", l) for l in gcs) if m]
        if ms:
            p(f"  longest collection: {max(ms):.0f} ms")
    sp = [l for l in lines if l.startswith("[sprites] ")]
    if sp:
        p(f"  sprite passes: {len(sp)}")
        for l in sp[:12]:
            p("    " + l[len("[sprites] "):][:190])

    # ---------------------------------------------------------------- JS time per frame
    perf = [l for l in lines if re.match(r"\[perf\] [0-9.]+ fps", l)]
    if perf:
        p("\n-- JS time per frame")
        p50 = [num(m.group(1)) for m in (re.search(r"p50 ([0-9.]+)", l) for l in perf) if m]
        in_battle = [x for x in p50 if x and x > 15]
        p(f"  {len(perf)} reports (10 s each); median p50 {statistics.median(p50):.1f} ms"
          + (f"; in battle (p50 > 15 ms) median {statistics.median(in_battle):.1f}, slow windows (p50 >= 45 ms) "
             f"{sum(1 for x in in_battle if x >= 45)}" if in_battle else ""))
        per_wave = {}
        for l in perf:
            m, q = re.search(r"wave (\d+),", l), re.search(r"p50 ([0-9.]+)", l)
            d = re.search(r"(\d+) calls/frame", l)
            if m and q and num(q.group(1)) > 15:
                per_wave.setdefault(m.group(1), []).append((num(q.group(1)), int(d.group(1)) if d else 0))
        worst = sorted(per_wave.items(), key=lambda kv: -statistics.mean(x[0] for x in kv[1]))[:5]
        if worst:
            p("  slowest waves (mean p50, draw calls): " + ", ".join(
                f"{w}: {statistics.mean(x[0] for x in v):.0f} ms/{statistics.mean(x[1] for x in v):.0f}" for w, v in worst))
    slow = [int(m.group(1)) for m in (re.match(r"\[perf\] slow frame: (\d+) ms", l) for l in lines) if m]
    if slow:
        p(f"  slow frames (> 1 s of JS): {len(slow)}: {', '.join(map(str, slow[:15]))} ms"
          " (start-up, compiling and loading screens make the long ones; look at where the others are)")

    # ---------------------------------------------------------------- the end
    p("\n-- how the log ends (last lines that aren't perf/mem)")
    tail = [l for l in lines if l.strip() and not re.match(r"\[(perf|mem|prof|gl)\]", l)][-8:]
    for l in tail:
        p("  " + l[:200])
    print("\n".join(out))


if __name__ == "__main__":
    main()
