// SPDX-License-Identifier: AGPL-3.0-only
// What the runtime could not apply to this build of the game. Every speed-up checks the code it
// replaces and leaves it alone when it changed (js/fastpath4.js, src/gamefix.c, js/lazy_ui.js...), so
// a game update can switch some off without anything breaking. Here they are collected; once per
// start, with the title or login screen up, the log gets them all ("[compat]" lines) and a message
// over the game names those not told before (again after an update of the app).
(function (g) {
  "use strict";
  const N = g.__native, rt = g.__rt, FILE = "compat.json";
  const issues = [], pending = new Map(); // issues: { what: for the player, why: for the log }
  let done = false, saved = null;

  const load = () => {
    if (saved) return saved;
    try { saved = JSON.parse(N.readFile(FILE) || "null"); } catch (e) { /* damaged: start over */ }
    if (!saved || saved.app !== N.version || !Array.isArray(saved.told) || !Array.isArray(saved.late)) saved = { app: N.version, told: [], late: [] };
    return saved;
  };
  const save = () => (N.writeFileLater || N.writeFile)(FILE, JSON.stringify(saved));

  function add(what, why) {
    if (issues.some((i) => i.what === what && i.why === why)) return;
    issues.push({ what, why });
    if (!done) return;
    // Found during play: not interrupted for it, told at the next start.
    N.log("[compat] " + what + ": " + why);
    const s = load();
    if (!s.told.includes(what) && !s.late.some((i) => i.what === what)) { s.late.push({ what, why }); save(); }
  }

  function check(whole) {
    done = true;
    for (const [what, why] of pending) if (whole || what === PHASER) add2(what, why);
    for (const line of (N.gamefixMissed ? N.gamefixMissed() : "").split("\n")) {
      const [file, rule, why] = line.split("\t");
      if (!file || (!rule && !whole)) continue; // (its file may still be to come)
      add2(rule || "changes to " + file, rule ? file + ", " + why : why);
    }
    const s = load(), all = issues.concat(s.late.filter((l) => !issues.some((i) => i.what === l.what)));
    if (!all.length) { N.log("[compat] everything applies to this version of the game"); return all; }
    N.log("[compat] WARNING: " + all.length + " of the app's changes don't fit this version of the game (Phaser " + ((g.Phaser && g.Phaser.VERSION) || "not found") + "); its own code runs there");
    for (const i of all) N.log("[compat] " + i.what + ": " + i.why + (issues.includes(i) ? "" : " (seen in an earlier session)"));
    const names = [...new Set(all.map((i) => i.what))], fresh = names.filter((n) => !s.told.includes(n));
    if (fresh.length) {
      const SHOWN = 5;
      (rt.storageNotices || (rt.storageNotices = [])).push("The game was updated, and " + fresh.length + " of this app's speed-ups " + (fresh.length > 1 ? "don't" : "doesn't") +
        " fit the new version yet. You can play on, but it may be slower.\n\n" + fresh.slice(0, SHOWN).map((n) => "- " + n).join("\n") +
        (fresh.length > SHOWN ? "\n- and " + (fresh.length - SHOWN) + " more" : "") +
        (N.logging ? "\n\nThe log has the details." : "\n\nFor details, turn on \"Write a log\" at the start screen."));
      s.told.push(...fresh);
      s.late = [];
      save();
    }
    return all;
  }
  const add2 = (what, why) => { if (!issues.some((i) => i.what === what)) issues.push({ what, why }); };

  const PHASER = "all drawing speed-ups";
  // expect/ok: something that is only known to be missing because it never happened.
  rt.compat = { add, check, expect(what, why) { pending.set(what, why); }, ok(what) { pending.delete(what); }, list: () => issues.slice() };
  rt.compat.expect(PHASER, "Phaser wasn't found (src/gamefix.c \"Phaser reachable as window.Phaser\")");

  // When: the battle scene has had its UI (title, login) for 2 s; every file with a rule is loaded by
  // then. Without Phaser no scene can be seen: after two minutes. The hook then goes away.
  let next = 0, t0 = 0, up = 0;
  const hook = () => {
    const now = N.now();
    if (now < next) return;
    next = now + 500;
    if (!t0) t0 = now;
    let ready = false;
    try {
      const game = rt.renderer && rt.renderer.game, s = game && game.scene.getScene("battle");
      ready = !!(s && s.ui && s.ui.handlers);
    } catch (e) { /* another shape: the time limit */ }
    if (ready && !up) up = now;
    const whole = up ? now - up > 2000 : now - t0 > 600000;
    if (!whole && !(!rt.phaserPatched && now - t0 > 120000 && g.document.querySelector("canvas"))) return;
    rt.frameHooks.splice(rt.frameHooks.indexOf(hook), 1);
    try { check(whole); } catch (e) { N.log("[compat] check failed: " + e); }
  };
  rt.frameHooks.push(hook);
})(globalThis);
