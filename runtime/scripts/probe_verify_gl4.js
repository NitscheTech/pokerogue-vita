// SPDX-License-Identifier: AGPL-3.0-only
// Phaser 4: checks js/fastpath4.js against Phaser's own code by recording every GL call the game
// makes (arguments, buffer uploads byte for byte, uniform values) while the fast paths are switched
// on and off, two frames each. On a still screen each frame must make the same calls as the frame two
// later, which has the other setting: Phaser's DrawingContextPool hands out same-size render targets
// from a stack, so the scene's masks and filters swap their two targets every frame.
// Run: scripts/drive.sh "evalfile scripts/probe_verify_gl4.js", wait ~12 frames, then "eval __vf4()".
// Optional: globalThis.__vf4Frames = n (default 8) before arming.
(() => {
  const rt = globalThis.__rt, r = rt && rt.renderer, fp = rt && rt.fastpath4;
  if (!r || !r.gl || !r.game) return "no Phaser 4 renderer";
  if (!fp || !fp.groups.length) return "no fast paths installed";
  const game = r.game, gl = r.gl, want = globalThis.__vf4Frames || 8;
  const ids = new WeakMap();
  let nextId = 1;
  const id = (o) => { if (!ids.has(o)) ids.set(o, nextId++); return "#" + ids.get(o); };
  const ser = (a) => {
    if (a === null || typeof a !== "object") return typeof a === "number" && Object.is(a, -0) ? "-0" : String(a);
    if (ArrayBuffer.isView(a)) {
      const v = a.byteLength % 4 === 0 ? new Uint32Array(a.buffer, a.byteOffset, a.byteLength / 4) : new Uint8Array(a.buffer, a.byteOffset, a.byteLength);
      return a.constructor.name + "(" + Array.from(v).join(",") + ")";
    }
    if (Array.isArray(a)) return "[" + a.map(ser).join(",") + "]";
    return id(a);
  };
  let cur = null;
  const frames = [], undo = [];
  const wrap = (o, k, label) => {
    const f = o[k];
    if (typeof f !== "function" || f._pkrRec) return;
    const w = function () {
      if (cur) cur.push(label + "(" + Array.prototype.map.call(arguments, ser).join(", ") + ")");
      return f.apply(this, arguments);
    };
    w._pkrRec = true;
    const own = Object.prototype.hasOwnProperty.call(o, k);
    o[k] = w;
    undo.push(() => { if (own) o[k] = f; else delete o[k]; });
  };
  const names = new Set();
  for (let o = gl; o && o !== Object.prototype; o = Object.getPrototypeOf(o)) for (const k of Object.getOwnPropertyNames(o)) names.add(k);
  for (const k of names) {
    let f;
    try { f = gl[k]; } catch (e) { continue; }
    if (typeof f === "function" && k !== "constructor" && !/^(getError|getParameter|isContextLost)$/.test(k)) wrap(gl, k, k);
  }
  const consts = r.shaderSetters && r.shaderSetters.constants;
  if (consts) for (const t in consts) { wrap(consts[t], "set", "set" + t); wrap(consts[t], "setV", "setV" + t); }
  const wasOn = fp.on;
  let n = 0;
  const onPre = () => {
    if (cur) frames.push(cur);
    if (n >= want) { cur = null; return; }
    cur = [];
    fp.set(n % 4 < 2);
    n++;
  };
  game.events.on("prerender", onPre);
  globalThis.__vf4 = () => {
    game.events.off("prerender", onPre);
    for (const u of undo.reverse()) u();
    fp.set(wasOn);
    if (frames.length < 4) return "only " + frames.length + " frames recorded";
    const out = [];
    for (let i = 0; i + 2 < frames.length; i++) {
      const a = frames[i], b = frames[i + 2];
      const tag = "frames " + i + (i % 4 < 2 ? " (fast)" : " (Phaser)") + "/" + (i + 2);
      let j = 0;
      while (j < a.length && j < b.length && a[j] === b[j]) j++;
      if (j === a.length && j === b.length) { out.push(tag + ": identical (" + a.length + " calls)"); continue; }
      const cut = (s) => (s && s.length > 300 ? s.slice(0, 300) + "…" : s);
      // Uploads: the first value that differs (as 7-value vertices: x, y, u, v, texture, tint2, tint).
      const arr = (s) => { const m = /\((\d+(?:,\d+)*)\)\)?$/.exec(s || ""); return m ? m[1].split(",") : null; };
      const x = arr(a[j]), y = arr(b[j]);
      let where = "";
      if (x && y) {
        let k = 0;
        while (k < x.length && x[k] === y[k]) k++;
        const f = (u) => new Float32Array(new Uint32Array([+u]).buffer)[0];
        where = " [value " + k + " of " + x.length + "/" + y.length + ", vertex " + Math.floor(k / 7) + " field " + (k % 7) +
          ": " + x[k] + " (" + f(x[k]) + ") vs " + y[k] + " (" + f(y[k]) + ")]";
      }
      out.push(tag + ": differ at call " + j + " of " + a.length + "/" + b.length + where + ": " + cut(a[j]) + " vs " + cut(b[j]));
    }
    return out.join(" | ");
  };
  return "armed";
})();
