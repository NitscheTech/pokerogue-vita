// SPDX-License-Identifier: AGPL-3.0-only
// Smoke test of the browser shim: loaded as an offline "game" (tests/run_page.sh), it checks the web
// APIs PokeRogue relies on and logs one line per check:
//   [test] PASS <name>   /   [test] FAIL <name>: <reason>
// and finally "[test] DONE passed=N failed=M", which the runner waits for.
// Needs no network: everything is served from this folder under the offline origin.

const results = [];
async function check(name, fn) {
  try {
    const r = await fn();
    if (r !== undefined && r !== true) throw new Error(typeof r === "string" ? r : JSON.stringify(r));
    results.push(true);
    console.log("[test] PASS " + name);
  } catch (e) {
    results.push(false);
    console.log("[test] FAIL " + name + ": " + (e && e.message ? e.message : e));
  }
}
function eq(a, b, what) {
  const x = JSON.stringify(a), y = JSON.stringify(b);
  if (x !== y) throw new Error((what ? what + ": " : "") + "got " + x + ", expected " + y);
}
const nextFrame = () => new Promise((r) => requestAnimationFrame(r));
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const N = globalThis.__native;
async function within(ms, p, what) {
  let timer;
  const timeout = new Promise((_, rej) => { timer = setTimeout(() => rej(new Error(what + " timed out")), ms); });
  try { return await Promise.race([p, timeout]); } finally { clearTimeout(timer); }
}

// 3x2 RGBA PNG: red, green, half-transparent blue columns.
const PNG_3x2 = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAMAAAACCAYAAACddGYaAAAAFElEQVR4nGP4z8DwHwwZ/jcwIHMAjhMK97bT1FAAAAAASUVORK5CYII=";

// 0.1 s of a 16-bit mono 22050 Hz sine as a WAV file.
function makeWav() {
  const rate = 22050, n = 2205, buf = new ArrayBuffer(44 + n * 2), v = new DataView(buf);
  const str = (o, s) => { for (let i = 0; i < s.length; i++) v.setUint8(o + i, s.charCodeAt(i)); };
  str(0, "RIFF"); v.setUint32(4, 36 + n * 2, true); str(8, "WAVE");
  str(12, "fmt "); v.setUint32(16, 16, true); v.setUint16(20, 1, true); v.setUint16(22, 1, true);
  v.setUint32(24, rate, true); v.setUint32(28, rate * 2, true); v.setUint16(32, 2, true); v.setUint16(34, 16, true);
  str(36, "data"); v.setUint32(40, n * 2, true);
  for (let i = 0; i < n; i++) v.setInt16(44 + i * 2, Math.round(Math.sin(i / 10) * 8000), true);
  return buf;
}

async function run() {
  // ------------------------------------------------------------ page and DOM
  await check("page: inline classic script ran", () => window.inlineScriptRan === true || "inline script did not run");
  await check("page: location is the offline origin", () => eq(location.origin, "https://offline.invalid"));
  await check("dom: parsed body, selectors, attributes", () => {
    const app = document.getElementById("app");
    if (!app) return "no #app";
    eq(app.querySelectorAll("span").length, 2, "spans");
    eq(document.querySelector("#app span.x").textContent, "world");
    eq(app.dataset.kind, "smoke");
    eq(app.classList.contains("b"), true, "classList");
    eq(document.title, "runtime smoke test", "title");
  });
  await check("dom: createElement, innerHTML, events", () => {
    const div = document.createElement("div");
    div.innerHTML = "<p id='p1'>one</p><p>two</p>";
    document.body.appendChild(div);
    eq(document.getElementById("p1").textContent, "one");
    let got = 0;
    div.addEventListener("custom", (e) => { got = e.detail; });
    div.dispatchEvent(new CustomEvent("custom", { detail: 7 }));
    eq(got, 7, "event detail");
    div.remove();
    eq(document.getElementById("p1"), null, "removed");
  });

  // ------------------------------------------------------------ core
  await check("core: timers and microtasks run in order", async () => {
    const order = [];
    setTimeout(() => order.push("timeout"), 0);
    queueMicrotask(() => order.push("microtask"));
    Promise.resolve().then(() => order.push("promise"));
    order.push("sync");
    await sleep(20);
    eq(order, ["sync", "microtask", "promise", "timeout"]);
  });
  await check("core: requestAnimationFrame gives increasing timestamps", async () => {
    const a = await nextFrame(), b = await nextFrame();
    if (!(b > a)) return "rAF times " + a + ", " + b;
  });
  await check("core: a frame loop whose callback throws once keeps running", async () => {
    // like Phaser's step: asks for the next frame at its end, so a throw would end the loop
    let calls = 0, id = 0;
    const step = () => {
      calls++;
      if (calls === 2) throw Object.assign(new Error("one bad frame"), { expectedBySmokeTest: true });
      if (calls < 5) id = requestAnimationFrame(step);
    };
    id = requestAnimationFrame(step);
    for (let i = 0; i < 8; i++) await nextFrame();
    if (calls !== 5) return "the loop ran " + calls + " times, 5 expected";
    // a callback cancelled after it threw isn't called again
    let other = 0;
    const once = () => { other++; throw Object.assign(new Error("always throws"), { expectedBySmokeTest: true }); };
    const oid = requestAnimationFrame(once);
    await nextFrame(); await nextFrame();
    cancelAnimationFrame(oid);
    const seen = other;
    await nextFrame(); await nextFrame();
    if (seen < 1 || other !== seen) return "cancelled callback called " + other + " times (" + seen + " before)";
  });
  await check("core: TextEncoder/TextDecoder round trip", () => {
    const s = "Pokémon ★ ポケモン";
    const b = new TextEncoder().encode(s);
    eq(b.length, 25, "UTF-8 length");
    eq(new TextDecoder().decode(b), s);
  });
  await check("core: btoa/atob", () => {
    eq(btoa("helloÿ"), "aGVsbG//");
    eq(atob("aGVsbG//"), "helloÿ");
  });
  await check("core: URL and URLSearchParams", () => {
    const u = new URL("../b/c.json?x=1&y=two#h", "https://example.org/a/d/e.html");
    eq(u.href, "https://example.org/a/b/c.json?x=1&y=two#h");
    eq(u.searchParams.get("y"), "two");
    eq(new URL("https://example.org:8080/p").host, "example.org:8080");
  });
  await check("core: crypto.getRandomValues and randomUUID", () => {
    const a = crypto.getRandomValues(new Uint8Array(32));
    if (a.every((x) => x === 0)) return "all zero";
    if (!/^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/.test(crypto.randomUUID())) return "bad UUID";
  });
  await check("core: Date and Intl basics", () => {
    if (!(Date.now() > Date.UTC(2024, 0, 1))) return "clock before 2024";
    eq(new Date(Date.UTC(2020, 1, 29)).toISOString(), "2020-02-29T00:00:00.000Z");
    eq(typeof new Intl.NumberFormat("en-US").format(1234.5), "string", "NumberFormat");
  });
  await check("core: structuredClone", () => {
    const o = { a: [1, { b: 2 }], m: new Map([["k", 1]]) };
    const c = structuredClone(o);
    eq(c.a, o.a);
    if (c.a === o.a || !(c.m instanceof Map) || c.m.get("k") !== 1) return "not a deep copy";
  });

  // ------------------------------------------------------------ network (served from this folder)
  await check("net: fetch JSON", async () => {
    const r = await fetch("data.json");
    eq(r.status, 200, "status");
    eq(await r.json(), { name: "smoke", list: [1, 2, 3], text: "Pokémon ★" });
  });
  await check("net: fetch of a missing file is a 404", async () => {
    const r = await fetch("does-not-exist.json");
    eq(r.ok, false, "ok");
    eq(r.status, 404, "status");
  });
  await check("net: XMLHttpRequest arraybuffer", async () => {
    const xhr = new XMLHttpRequest();
    xhr.open("GET", "data.json");
    xhr.responseType = "arraybuffer";
    await within(5000, new Promise((res, rej) => { xhr.onload = res; xhr.onerror = () => rej(new Error("xhr error")); xhr.send(); }), "xhr");
    eq(xhr.status, 200, "status");
    eq(JSON.parse(new TextDecoder().decode(xhr.response)).name, "smoke");
  });
  await check("net: dynamic import()", async () => {
    const m = await import("./mod.js");
    eq(m.answer, 42);
    eq(m.default(21), 42);
  });
  await check("gamefix: a chunk without a rule's code loads unchanged (the log names the rule: expect-log.txt)", async () => {
    const m = await import("./assets/egg-Pk7rTstE.js");
    eq(new m.EggHatch().generatePlayerPokemon(), 1);
    eq((await import("./assets/egg-Pk7rTstF.js")).hatched, 1, "a chunk of the same name without the rule's marker");
  });
  await check("net: import() of a bundler-style chunk (compiled code without source)", async () => {
    const m = await import("./assets/chunk-Ab_d-1xY.js");
    eq(m.twice(4), 8, "function");
    const c = new m.Counter();
    c.inc();
    eq(c.inc(), 2, "class");
    eq(typeof m.twice.toString(), "string", "toString");
    let stack = "";
    try { m.boom(); } catch (e) { stack = String(e.stack); }
    eq(/chunk-Ab_d-1xY\.js:\d+/.test(stack), true, "stack traces keep file and line: " + stack);
  });
  await check("gamefix: the sprite pipeline's palette code gives the same colours rewritten", async () => {
    const fixed = await import("./assets/sprite-Pk7rTst1.js"); // a chunk: src/gamefix.c rewrites it
    const text = await (await fetch("./assets/sprite-Pk7rTst1.js")).text();
    const plain = new Function(text.replace(/export (function|class)/g, "$1") + "\nreturn { bindColors, batchColors, FieldPipe, updateJumpIcons };")();
    class Pokemon {
      constructor(shiny, variant, key) { this.shiny = shiny, this.variant = variant, this.key = key; }
      getSprite() { return { texture: { key: this.key } }; }
    }
    const hex = (h) => ({ r: parseInt(h.slice(1, 3), 16), g: parseInt(h.slice(3, 5), 16), b: parseInt(h.slice(5, 7), 16), a: 255 });
    const cache = { pkmn_1: { 1: { "#102030": "#405060", "#a0b0c0": "#d0e0f0" } } };
    let zeros = 0; // colour arrays handed over as the shared zeros (no copy)
    const calls = (fn, ...args) => {
      const out = [], set = (n, v) => (v === globalThis.__pkrZero128 && zeros++, out.push(n + "=" + v.join(",")), p), p = { set4fv: set, set4iv: set };
      fn.apply(p, args);
      return out.join(" | ");
    };
    const binds = [[{}, false], [{ spriteColors: [[255, 0, 0, 255], [1, 2, 3, 4]] }, false], [{ fusionSpriteColors: [[5, 6, 7, 8]] }, false],
      [{ spriteColorsBase: [[9, 9, 9, 9]], spriteColors: [] }, true], [{ spriteColorsBase: [[9, 9, 9, 9]], spriteColors: [] }, false]];
    const batches = [{ pipelineData: {} }, { pipelineData: { shiny: true, spriteKey: "pkmn_1", variant: 1 } },
      { pipelineData: {}, parentContainer: new Pokemon(true, 1, "pkmn_1") }, { pipelineData: {}, parentContainer: new Pokemon(false, 1, "pkmn_1") },
      { pipelineData: { variant: 2 }, parentContainer: new Pokemon(true, 1, "pkmn_1") }];
    for (const [m, w] of binds) eq(calls(fixed.bindColors, m, w), calls(plain.bindColors, m, w), "onBind " + JSON.stringify(m) + " " + w);
    for (let pass = 0; pass < 2; pass++) // the second time, shiny colours come from gamefix's memo
      for (const b of batches) eq(calls(fixed.batchColors, b, Pokemon, cache, hex), calls(plain.batchColors, b, Pokemon, cache, hex), "onBatch " + JSON.stringify(b));
    if (!zeros) return "not rewritten (no [gamefix] line?)";
    if (!globalThis.__pkrMemo.has(cache.pkmn_1[1])) return "shiny colours not kept";
    // FieldSpritePipeline.onBind: binds of two sprites in a frame, then the arena changes and a new
    // frame binds. The uniforms after each bind are the same; repeated binds make fewer calls.
    let outside = 1, terrain = 2, arenaCalls = 0;
    const B = { currentBattle: { waveIndex: 7 }, waveCycleOffset: 3, arena: {
      isOutside: () => (arenaCalls++, outside === 1), getDayTint: () => [128, 128, 128],
      getDuskTint: () => (outside ? [113, 88, 101] : [0, 0, 0]), getNightTint: () => (outside ? [48, 48, 98] : [64, 64, 64]),
      get terrainType() { return terrain; } } };
    const over = () => [0, 0, 0], terrainColor = (t) => [[0, 0, 0], [232, 136, 200], [248, 248, 120]][t], now = () => 0.3;
    const fieldBinds = (fn, game) => {
      const states = [], u = {}, p = { game, currentShader: {}, flush() {} };
      let n = 0;
      for (const k of ["set1f", "setBoolean", "set3fv"]) p[k] = (name, v) => (n++, (u[name] = String(v)), p);
      const sprite = { pipelineData: { terrainColorRatio: 0.5 } }, other = { pipelineData: { ignoreTimeTint: true } };
      const bind = (o) => { fn.call(p, o, B, over, terrainColor, now); states.push(JSON.stringify(u)); };
      bind(sprite), bind(sprite), bind(other), bind(sprite);
      game.loop.frame++, outside = 0, terrain = 1;
      bind(sprite), bind(sprite);
      outside = 1, terrain = 2;
      return { states: states.join(" | "), n };
    };
    const ff = fieldBinds(fixed.FieldPipe.prototype.onBind, { loop: { frame: 5 } }), fp = fieldBinds(plain.FieldPipe.prototype.onBind, { loop: { frame: 5 } });
    eq(ff.states, fp.states, "field onBind");
    if (!(ff.n < fp.n)) return "field onBind: repeated binds not skipped (" + ff.n + " uniform calls, " + fp.n + " plain)";
    arenaCalls = 0;
    fieldBinds(fixed.FieldPipe.prototype.onBind, { loop: { frame: 9 } });
    if (arenaCalls !== 2) return "arena tints not kept per frame (" + arenaCalls + " isOutside calls for 6 binds in 2 frames)";
    // Batching: each sprite is drawn with the uniforms it was bound with (the state at the flush
    // that draws it), in fewer draws; the Pokémon pipeline ("Sprite", a subclass) still draws each.
    const draws = (Pipe, name) => {
      const u = {}, p = Object.assign(Object.create(Pipe.prototype), { name, game: { loop: { frame: 20 } }, currentShader: {} });
      let pending = [], n = 0;
      const drawn = [];
      p.flush = () => { if (pending.length) n++; for (const id of pending) drawn.push(id + ":" + JSON.stringify(u)); pending = []; };
      for (const k of ["set1f", "setBoolean", "set3fv"]) p[k] = (k2, v) => ((u[k2] = String(v)), p);
      const objs = [{ pipelineData: { terrainColorRatio: 0.7 } }, { pipelineData: { terrainColorRatio: 1 } }, { pipelineData: { terrainColorRatio: 1 } },
        { pipelineData: { terrainColorRatio: 1 } }, { pipelineData: { ignoreTimeTint: true } }, { pipelineData: { terrainColorRatio: 1 } }];
      objs.forEach((o, i) => { p.onBind(o, B, over, terrainColor, now); pending.push(i); p.onBatch(o); });
      p.flush(); // (another pipeline, or the frame's end)
      return { drawn: drawn.join(" "), n };
    };
    const df = draws(fixed.FieldPipe, "FieldSprite"), dp = draws(plain.FieldPipe, "FieldSprite");
    eq(df.drawn, dp.drawn, "field sprites drawn with their uniforms");
    if (!(df.n < dp.n)) return "field sprites not drawn together (" + df.n + " draws, " + dp.n + " plain)";
    if (draws(fixed.FieldPipe, "Sprite").n !== dp.n) return "the Pokémon pipeline lost its flush per sprite";
    // PokemonIconAnimHelper's loop: live icons move the same; destroyed ones (no scene) are dropped.
    const helper = () => {
      const live = { scene: {}, y: 0 }, dead = { scene: undefined, y: 0 }, live2 = { scene: {}, y: 0 };
      const h = { icons: new Map([[live, { restY: 10, mode: 1 }], [dead, { restY: 20, mode: 2 }], [live2, { restY: 30, mode: 2 }]]),
        getCurrentOffset: (m) => -m };
      return { h, live, dead, live2 };
    };
    const hf = helper(), hp = helper();
    fixed.updateJumpIcons.call(hf.h);
    plain.updateJumpIcons.call(hp.h);
    eq([hf.live.y, hf.live2.y].join(), [hp.live.y, hp.live2.y].join(), "icon positions");
    if (hf.h.icons.size !== 2 || hf.h.icons.has(hf.dead) || hp.h.icons.size !== 3) return "destroyed icon not dropped (" + hf.h.icons.size + ")";
    // Icons in a hidden container are left as they are and set when it is shown, before drawing.
    {
      const P = globalThis.__pkrIcons, box = { visible: false }, outer = { visible: true };
      box.parentContainer = outer;
      const shown = { scene: {}, y: 0 }, hidden = { scene: {}, y: 0, parentContainer: box };
      let off = -1;
      const h = { icons: new Map([[shown, { restY: 10, mode: 1 }], [hidden, { restY: 20, mode: 1 }]]), getCurrentOffset: () => off };
      P.sync(h, true);
      if (shown.y !== 9 || hidden.y !== 0) return "hidden icon: shown " + shown.y + ", hidden " + hidden.y + " after a loop";
      off = -2;
      P.sync(h, true);
      P.flush();
      if (hidden.y !== 0) return "hidden icon moved while still hidden";
      box.visible = true;
      P.flush();
      if (hidden.y !== 18 || shown.y !== 8) return "hidden icon not set when shown: " + hidden.y;
      // In a hidden slot of a hidden screen: shown only when both are.
      const screen = { visible: false }, slot = { visible: false, parentContainer: screen }, inSlot = { scene: {}, y: 0, parentContainer: slot };
      h.icons.set(inSlot, { restY: 40, mode: 1 });
      P.sync(h, true);
      screen.visible = true;
      P.flush();
      if (inSlot.y !== 0) return "icon in a hidden slot moved when its screen was shown: " + inSlot.y;
      screen.visible = false;
      slot.visible = true;
      P.flush();
      if (inSlot.y !== 0) return "icon moved while its screen is hidden: " + inSlot.y;
      screen.visible = true;
      P.flush();
      if (inSlot.y !== 38) return "icon not set when its slot and screen were shown: " + inSlot.y;
      // The hidden object an icon waited on is remembered: still hidden and still above it, the icon
      // waits; taken out into a shown container, or that object shown or destroyed, it is set.
      const scr = { visible: false, scene: {} }, box2 = { visible: true, scene: {} }, slot2 = { visible: true, scene: {}, parentContainer: scr };
      const ic = { scene: {}, y: 0, parentContainer: slot2 }, ic2 = { scene: {}, y: 0, parentContainer: slot2 };
      const h2 = { icons: new Map([[ic, { restY: 5, mode: 1 }], [ic2, { restY: 7, mode: 1 }]]), getCurrentOffset: () => -1 };
      P.sync(h2, true); P.sync(h2, true);
      if (ic.y !== 0 || ic2.y !== 0 || ic._pkrRoot !== scr) return "icons in a hidden screen moved: " + ic.y + "," + ic2.y;
      ic.parentContainer = box2;
      P.sync(h2, true);
      if (ic.y !== 4 || ic2.y !== 0) return "icon taken out of a hidden screen not set: " + ic.y + "," + ic2.y;
      scr.scene = undefined;
      P.sync(h2, true);
      if (ic2.y !== 0) return "icon set while its screen is hidden: " + ic2.y;
      scr.visible = true;
      P.flush();
      if (ic2.y !== 6) return "icon not set when its screen was shown: " + ic2.y;
    }
  });
  await check("gamefix: the starter select screen's slots and filters come out the same rewritten", async () => {
    const fixed = await import("./assets/starter-Pk7rTst2.js"); // a chunk: src/gamefix.c rewrites it
    const text = await (await fetch("./assets/starter-Pk7rTst2.js")).text();
    const plain = new Function(text.replace(/export (function|class)/g, "$1") + "\nreturn { useRegistry, makeSlots, StarterSelect };")();
    const species = Array.from({ length: 120 }, (_, i) => ({ id: i + 1, generation: 1 + (i % 9), types: [i % 18, (i * 7) % 18], favorite: i % 5 === 0 }));
    const registry = () => {
      const r = { calls: 0, getAllStarters() { r.calls++; return species.filter((s) => s.id % 3 !== 0).map((s) => s.id); },
        getSpecies: (id) => { const s = species[id - 1]; return { generation: s.generation, favorite: s.favorite, isOfType: (t) => s.types.includes(t) }; } };
      return r;
    };
    // the slots
    const slots = (mod) => {
      const r = registry();
      mod.useRegistry(r);
      class StarterContainer { constructor(id) { this.id = id; } }
      const out = mod.makeSlots((i) => ({ x: i % 9, y: Math.floor(i / 9) }), StarterContainer).map(([p, c]) => p.x + "," + p.y + ":" + c.id).join(" ");
      return { out, calls: r.calls };
    };
    const sf = slots(fixed), sp = slots(plain);
    eq(sf.out, sp.out, "starter slots");
    if (sf.calls !== 1) return "starter slots: getAllStarters called " + sf.calls + " times (plain " + sp.calls + ")";
    // the filters: a filter bar whose answer changes between filterings
    class FilterBar {
      constructor() { this.gens = [1, 2, 3, 5]; this.types = [2, 5, 9, 12]; this.fav = 0; this.calls = 0; }
      getVals(k) {
        this.calls++;
        if (k === 0) return this.gens.slice();
        if (k === 1) return this.types.map((t) => t + 1);
        return [{ val: "FAVORITE", state: this.fav }, { val: "WIN", state: 1 }];
      }
    }
    const filters = (mod) => {
      const r = registry();
      mod.useRegistry(r);
      const fb = new FilterBar(), ui = new mod.StarterSelect(fb), out = [];
      for (const [gens, fav] of [[[1, 2, 3, 5], 0], [[4, 6], 2], [[1, 2, 3, 4, 5, 6, 7, 8, 9], 1]]) {
        fb.gens = gens, fb.fav = fav;
        ui.filterStarters();
        out.push(ui.filteredStarterIds.join(","));
      }
      return { out: out.join(" | "), calls: fb.calls, own: Object.hasOwn(fb, "getVals") };
    };
    const ff = filters(fixed), fp = filters(plain);
    eq(ff.out, fp.out, "filtered starters");
    if (ff.calls !== 9) return "starter filters: getVals called " + ff.calls + " times for 3 filterings (plain " + fp.calls + ")";
    if (ff.own) return "starter filters: getVals not put back";
  });
  await check("gamefix: a reset destroys the old battle's objects and the tweens left on them", async () => {
    const fixed = await import("./assets/reset-Pk7rTst5.js"); // a chunk: src/gamefix.c rewrites it
    const text = await (await fetch("./assets/reset-Pk7rTst5.js")).text();
    const plain = new Function(text.replace(/export (function|class)/g, "$1") + "\nreturn { Scene };")();
    const run = async (mod) => {
      const scene = {}, log = [];
      const obj = (n) => ({ n, scene, destroy() { log.push("destroy " + n); this.scene = undefined; } });
      const objs = [obj("field"), obj("trays"), obj("bars")];
      const tween = (n, targets, playing, loop) => ({ n, targets, loop, isPlaying: () => playing, destroy() { log.push("tween " + n); } });
      const tweens = [tween("kept", [objs[0]], false, 0), tween("endless", [objs[1]], true, -1), tween("running", [objs[2]], true, 0),
        tween("alive", [{ scene, destroy() {} }], false, 0)];
      scene.tweens = { getTweens: () => tweens.slice(), remove(t) { tweens.splice(tweens.indexOf(t), 1); } };
      const children = { scene, list: objs.slice(), removeAll() { this.list.length = 0; log.push("removeAll"); } };
      const sc = new mod.Scene(children, { domContainer: {} });
      sc.finish();
      await new Promise((r) => setTimeout(r, 0)); // the tween sweep runs after the frame's JS
      return { log: log.join(", "), launched: sc.launched, left: tweens.map((t) => t.n).join(",") };
    };
    const f = await run(fixed), p = await run(plain);
    eq(p.log, "removeAll", "plain");
    eq(f.log, "destroy field, destroy trays, destroy bars, removeAll, tween kept, tween endless", "rewritten");
    eq(f.launched + "/" + p.launched, "1/1", "launchBattle");
    eq(f.left, "running,alive", "tweens left");
  });
  await check("gamefix: the item bar keeps the icons of unchanged items, and shows the same", async () => {
    const fixed = await import("./assets/bar-Pk7rTst8.js"); // a chunk: src/gamefix.c rewrites it
    const text = await (await fetch("./assets/bar-Pk7rTst8.js")).text();
    const plain = new Function(text.replace(/export (function|class)/g, "$1") + "\nreturn { makeBar };")();
    const run = (mod) => {
      let made = 0, destroyed = 0;
      const scene = { input: { _over: { 0: [] } }, textures: { exists: () => true, get: () => ({ has: () => true }) } };
      class Base {
        constructor() { this.list = []; this.scene = scene; }
        removeAll(destroy) { const l = this.list; this.list = []; if (destroy) l.forEach((c) => c.destroy()); }
        add(c) { this.list.push(c); }
        getAll() { return this.list.slice(); }
        getIndex(c) { return this.list.indexOf(c); }
        sendToBack(c) { this.list.splice(this.list.indexOf(c), 1); this.list.unshift(c); }
        setModifierIconPosition(n, len) { n.x = this.getIndex(n) + "/" + len; }
      }
      const icon = (label) => {
        made++;
        const ev = {};
        return { label, scene, visible: true, x: 0, setVisible(v) { this.visible = v; return this; }, setInteractive() { return this; },
          on(e, f) { (ev[e] || (ev[e] = [])).push(f); return this; }, off(e) { delete ev[e]; return this; }, count: () => Object.values(ev).flat().length,
          destroy() { this.scene = undefined; destroyed++; } };
      };
      const item = (id, n, pokemonId) => ({ type: { id, name: id, iconImage: id, getDescription: () => "" }, stackCount: n, pokemonId,
        isIconVisible: () => true, getMaxStackCount: () => 99, getStackCount() { return this.stackCount; },
        getPokemon: () => null, getIcon() { return icon(id + "x" + this.stackCount); } });
      const mods = Array.from({ length: 14 }, (_, i) => item("item" + i, 1 + (i % 3), i % 2 ? 0 : i + 1));
      const Bar = mod.makeBar(Base, { ui: { showTooltip() {}, hideTooltip() {} } }, 12, (a, b) => (a.type.id < b.type.id ? -1 : 1),
        { Geom: { Rectangle: class { static Contains() {} } } });
      const bar = new Bar(), out = [];
      const snap = () => out.push(bar.list.map((c) => c.label + "@" + c.x + (c.visible ? "" : "H") + ":" + c.count()).join(" "));
      bar.updateModifiers(mods); snap();
      bar.updateModifiers(mods); snap();
      mods[4].stackCount++; bar.updateModifiers(mods); snap();
      mods.splice(6, 1); bar.updateModifiers(mods); snap();
      return { out: out.join(" | "), made, destroyed, left: bar.list.length };
    };
    const f = run(fixed), p = run(plain);
    eq(f.out, p.out, "icons");
    if (f.made !== 14 + 1 || f.destroyed !== 2) return "rewritten: made " + f.made + ", destroyed " + f.destroyed + " (plain " + p.made + ", " + p.destroyed + ")";
  });
  await check("gamefix: Phaser 4's field and Pokemon sprite uniforms get the same arena tints, worked out once a frame", async () => {
    const fixed = await import("./assets/field4-Pk7rTstH.js"); // a chunk: src/gamefix.c rewrites it
    const text = await (await fetch("./assets/field4-Pk7rTstH.js")).text();
    const plain = new Function(text.replace(/export (function|class)/g, "$1") + "\nreturn { makeField };")();
    const run = (mod) => {
      let frame = 1, calls = 0, same = 0, last = null;
      const log = [];
      const arena = (outside, terrain) => ({ terrainType: terrain, isOutside() { calls++; return outside; },
        getDayTint: () => [128, 128, 128], getDuskTint() { return this.isOutside() ? [113, 88, 101] : [0, 0, 0]; },
        getNightTint() { return this.isOutside() ? [48, 48, 98] : [64, 64, 64]; } });
      const O = { currentBattle: { waveIndex: 7 }, waveCycleOffset: 3, arena: arena(true, 1), game: { loop: { get frame() { return frame; } } } };
      class Base {
        constructor() { this.programManager = { setUniform: (n, v) => { log.push(n + "=" + JSON.stringify(v)); if (n === "dayTint") { same += v === last; last = v; } } }; }
        setupUniforms(e) { log.push("base " + e); }
      }
      const H = mod.makeField(Base, O, () => 0.5, (e) => e.map((x) => x / 255), () => [0, 0, 0], (t) => [t, t * 2, t * 3]);
      const a = new H(), b = new H();
      a.setupUniforms(1); b.setupUniforms(2); a.current = { ignoreTimeTint: true, terrainColorRatio: 0.25 }; a.setupUniforms(3);
      frame++; O.arena = arena(false, 2); a.setupUniforms(4); O.currentBattle = null; a.setupUniforms(5);
      frame++; a.setupUniforms(6); O.arena = arena(true, 3); a.setupUniforms(7); a.setupUniforms(8);
      return { log: log.join(";"), calls, same };
    };
    const f = run(fixed), p = run(plain);
    eq(f.log, p.log, "uniforms");
    if (!(f.calls === 15 && p.calls === 24 && f.same === 2)) return "isOutside calls " + f.calls + " (plain " + p.calls + "), same day tint array " + f.same + " times";
  });
  await check("gamefix: hatched Pokemon build their battle info only when it is used", async () => {
    const fixed = await import("./assets/hatch-Pk7rTst7.js"); // a chunk: src/gamefix.c rewrites it
    const text = await (await fetch("./assets/hatch-Pk7rTst7.js")).text();
    const plain = new Function(text.replace(/export (function|class)/g, "$1") + "\nreturn { make };")();
    const run = (mod) => {
      const log = [], ui = [];
      class Info { destroy() { log.push("destroyed"); } }
      const b = { fieldUI: { addAt: (o, i) => { ui.splice(i, 0, o); log.push("added at " + i); } } };
      const { Egg, Pokemon } = mod.make(b, Info, log);
      const unused = new Egg().generatePlayerPokemon();
      log.push("|");
      unused.destroy();
      log.push("|");
      const used = new Egg().generatePlayerPokemon();
      log.push("|");
      const info = used.battleInfo;
      log.push(info instanceof Info && ui[0] === info ? "same object first in the UI" : "wrong object");
      used.destroy();
      log.push("|");
      new Pokemon(); // not hatching: as before
      return log.join(", ");
    };
    eq(run(plain), "built, added at 0, |, destroyed, |, built, added at 0, |, same object first in the UI, destroyed, |, built, added at 0", "plain");
    eq(run(fixed), "|, |, |, built, added at 0, same object first in the UI, destroyed, |, built, added at 0", "rewritten");
  });
  await check("gamefix: a trainer's party builds its battle info only when it is used, same result", async () => {
    const fixed = await import("./assets/trainer-Pk7rTstC.js"); // a chunk: src/gamefix.c rewrites it
    const text = await (await fetch("./assets/trainer-Pk7rTstC.js")).text();
    const plain = new Function(text.replace(/export (function|class)/g, "$1") + "\nreturn { make };")();
    const run = (mod, builds) => {
      const log = [], ui = [];
      class Info {
        constructor(name) { this.name = name; this.shown = "nothing"; }
        updateInfo(p, instant) { this.shown = p.name + " " + p.hp; if (!builds) log.push("updated " + p.name + (instant ? " at once" : "")); return Promise.resolve(); }
        show() { log.push("shows " + this.shown); }
        destroy() { log.push("destroyed " + this.name); }
      }
      const b = { fieldUI: { addAt: (o, i) => { ui.splice(i, 0, o); if (!builds) log.push("added " + o.name); } } };
      const { BattleScene } = mod.make(b, Info, log);
      const s = new BattleScene();
      const wild = s.addEnemyPokemon("W", 0); // not a trainer's: as before
      const party = ["A", "B", "C"].map((n) => s.addEnemyPokemon(n, 1));
      log.push("|");
      party[1].hp = 7;
      const all = [wild, ...party].map((p) => p.updateInfo(false)); // as updatePartyForModifiers does
      if (!all.every((r) => r && typeof r.then === "function")) log.push("updateInfo without a promise");
      log.push("|");
      party[0].showInfo(); party[1].showInfo(); // sent out, then a switch
      party[1].hp = 3; party[1].updateInfo(false); party[1].showInfo();
      log.push("|");
      for (const p of [wild, ...party]) p.destroy();
      return builds ? log.filter((l) => !/^(built|destroyed) /.test(l)).join(", ") : log.join(", ");
    };
    // what the player sees and the order of everything else is the same; only when the boxes are built differs
    eq(run(fixed, true), run(plain, true), "shown");
    eq(run(plain, false), "built W, added W, built A, added A, built B, added B, built C, added C, |, updated W, updated A, updated B, updated C, |, " +
      "shows A 10, shows B 7, updated B, shows B 3, |, destroyed W, destroyed A, destroyed B, destroyed C", "plain");
    eq(run(fixed, false), "built W, added W, |, updated W, |, built A, added A, updated A at once, shows A 10, built B, added B, updated B at once, shows B 7, " +
      "updated B, shows B 3, |, destroyed W, destroyed A, destroyed B", "rewritten");
    const off = globalThis.__rt.lazyTrainerInfo;
    globalThis.__rt.lazyTrainerInfo = false; // the switch: as published
    try { eq(run(fixed, false), run(plain, false), "switched off"); } finally { globalThis.__rt.lazyTrainerInfo = off; }
  });
  await check("gamefix: the enemy's move choice keeps answers and speeds within one choice, same result", async () => {
    const fixed = await import("./assets/ai-Pk7rTst9.js"); // a chunk: src/gamefix.c rewrites it
    const text = await (await fetch("./assets/ai-Pk7rTst9.js")).text();
    const plain = new Function(text.replace(/export (function|class)/g, "$1") + "\nreturn { make };")();
    const run = (mod) => {
      const log = [], b = { field: [] };
      const { Pokemon, EnemyPokemon, sortInSpeedOrder } = mod.make(b, log);
      const methods = ["canApplyAbility", "getAbility", "getPassiveAbility", "hasPassive"].map((n) => Pokemon.prototype[n]);
      const foe = new EnemyPokemon("E", 80, 10, true);
      b.field = [new Pokemon("A", 50, 10, true), foe, new Pokemon("B", 80, 0, false), new Pokemon("C", 120, 10, false)];
      const choice = foe.getNextMove(), during = log.length;
      const counts = {};
      for (const l of log) { const k = l.split(" ")[0]; counts[k] = (counts[k] || 0) + 1; }
      log.length = 0;
      const after = sortInSpeedOrder(b.field).map((p) => p.name).join("") + " " + foe.canApplyAbility() + foe.canApplyAbility();
      const outside = log.length;
      b.fail = true;
      let threw = false;
      try { foe.getNextMove(); } catch (e) { threw = true; }
      const restored = threw && ["canApplyAbility", "getAbility", "getPassiveAbility", "hasPassive"].every((n, i) => Pokemon.prototype[n] === methods[i]);
      return { choice, after, restored, counts, during, outside };
    };
    const f = run(fixed), p = run(plain);
    eq(f.choice, p.choice, "choice");
    eq(f.after, p.after, "after the choice");
    if (!f.restored || !p.restored) return "methods not put back after a choice that threw";
    // kept: each speed once, each canApplyAbility (Pokemon, flag) once, each ability once
    eq(f.counts, { speed: 4, can: 6, ability: 6, hasPassive: 4, passive: 2 }, "rewritten calls");
    if (p.during <= f.during * 2) return "plain " + p.during + " calls, rewritten " + f.during;
    if (f.outside >= p.outside) return "outside a choice, rewritten " + f.outside + " calls, plain " + p.outside;
  });
  await check("gamefix: unused move animations dropped and loaded again, the rest kept", async () => {
    const fixed = await import("./assets/anims-Pk7rTstC.js"); // a chunk: src/gamefix.c rewrites it
    await fixed.initMoveAnim(1);
    if (globalThis.__pkrMoveAnims !== fixed.moveAnims()) return "the game's map isn't reachable";
    // the player's Pokemon knows 1; the enemy knows 2 and, transformed, 3
    const s = {
      getPlayerParty: () => [{ moveset: [{ moveId: 1 }] }],
      getEnemyParty: () => [{ moveset: [{ moveId: 2 }], summonData: { moveset: [{ moveId: 3 }] }, getMoveset() { return this.summonData.moveset; } }],
      getField: () => [],
    };
    __rt.moveAnimGcNow(s); // the first pass starts noting when animations are loaded
    for (const id of [2, 3, 4, 5, 33, 39, 116, 165]) await fixed.initMoveAnim(id);
    fixed.moveAnims().set(6, null); // still loading
    const [none] = __rt.moveAnimGcNow(s); // loaded within the last minute: none dropped yet
    eq(none, 0, "dropped while young");
    const [dropped, kept] = __rt.moveAnimGcNow(s, 0);
    eq([dropped, kept], [2, 8], "dropped, kept");
    eq([...fixed.moveAnims().keys()].sort((a, b) => a - b), [1, 2, 3, 6, 33, 39, 116, 165], "kept");
    eq(fixed.getAnim(4), 0, "a dropped animation is simply not there");
    const before = fixed.loaded();
    await fixed.initMoveAnim(4);
    eq([fixed.loaded() - before, fixed.getAnim(4)], [1, 3], "loaded again before use");
    fixed.moveAnims().delete(6);
  });
  await check("gamefix: the starter screen and hatch summary show the latest species' sprite, whatever order loads finish in", async () => {
    const fixed = await import("./assets/spritepick-Pk7rTstD.js"); // a chunk: src/gamefix.c rewrites it
    const text = await (await fetch("./assets/spritepick-Pk7rTstD.js")).text();
    const plain = new Function(text.replace(/export (function|class)/g, "$1") + "\nreturn { makeHandler, makeHatchInfo };")();
    const O = { spriteSubmitter: {} };
    const run = async (mod, hatch, order) => {
      const shown = [];
      const sprite = { play(k) { shown.push(k); return this; }, setRenderNodeData() { return this; }, setVisible() { return this; } };
      const E = { getPokemonSpeciesForm: (id) => ({ cry: () => shown.push("cry " + id) }) };
      const h = hatch ? new (mod.makeHatchInfo(O, E))(sprite) : new (mod.makeHandler(O))(sprite), done = {};
      const species = (name) => ({ speciesId: name, getSpriteKey: () => name, loadAssets: () => new Promise((res) => { done[name] = res; }) });
      for (const name of ["giratina", "magnemite"]) {
        if (hatch) h.displayPokemon({ species: species(name), gender: 0, formIndex: 0, shiny: false, variant: 0 });
        else h.updateSprite(species(name), false, 0, false, 0);
      }
      for (const name of order) { done[name](); await sleep(0); }
      return shown.join(",");
    };
    for (const hatch of [false, true]) {
      const w = hatch ? "hatch summary: " : "starter screen: ", cry = (n) => (hatch ? "cry " + n + "," : "") + n;
      eq(await run(plain, hatch, ["magnemite", "giratina"]), cry("magnemite") + "," + cry("giratina"), w + "as published, a late earlier load wins");
      eq(await run(fixed, hatch, ["magnemite", "giratina"]), cry("magnemite"), w + "rewritten, out of order");
      // in order: the same sprite in the end (the earlier one is no longer flashed in between)
      eq((await run(fixed, hatch, ["giratina", "magnemite"])).split(",").pop(), (await run(plain, hatch, ["giratina", "magnemite"])).split(",").pop(), w + "in order, the same");
    }
  });
  await check("gamefix: starter screen tooltips are replaced, not added, and show the same", async () => {
    const fixed = await import("./assets/tips-Pk7rTstA.js"); // a chunk: src/gamefix.c rewrites it
    const text = await (await fetch("./assets/tips-Pk7rTstA.js")).text();
    const plain = new Function(text.replace(/export (function|class)/g, "$1") + "\nreturn { make };")();
    class Emitter {
      constructor() { this.l = {}; }
      on(e, fn) { (this.l[e] = this.l[e] || []).push(fn); return this; }
      off(e) { delete this.l[e]; return this; }
      emit(e) { for (const fn of this.l[e] || []) fn(); }
      count(e) { return (this.l[e] || []).length; }
      setVisible() { return this; }
    }
    const run = (mod) => {
      // what is on screen: the last tooltip shown (each call replaces it), or none once hidden
      const log = [];
      let shown = "none";
      const B = { ui: { showTooltip: (a, b) => { shown = a + " " + b; }, hideTooltip: () => { shown = "none"; } } };
      const { StarterSummary, PokedexPageUiHandler } = mod.make(Emitter, B);
      const s = new StarterSummary(), p = new PokedexPageUiHandler();
      for (let i = 1; i <= 5; i++) {
        s.setStarter({ candy: i, friendship: 10, ability: "ab" + i, passive: "pa" + i });
        p.setSpecies({ candy: i });
      }
      s.setNoStarter();
      s.setStarter({ candy: 9, friendship: 10, ability: "last", passive: "lastp" });
      for (const o of [s.pokemonAbilityText, s.pokemonPassiveText, s.pokemonCandyContainer, p.pokemonCandyContainer]) {
        o.emit("pointerover"); log.push(shown);
        o.emit("pointerout"); log.push(shown);
      }
      const counts = [s.pokemonAbilityText, s.pokemonPassiveText, s.pokemonCandyContainer, p.pokemonCandyContainer]
        .map((o) => o.count("pointerover") + "/" + o.count("pointerout")).join(" ");
      return { counts, log: log.join(", ") };
    };
    const f = run(fixed), p = run(plain);
    eq(f.log, p.log, "tooltips shown and hidden");
    eq(f.counts, "1/1 1/1 1/1 1/1", "rewritten listeners");
    if (p.counts === f.counts) return "not rewritten (plain: " + p.counts + ")";
  });
  await check("gamefix: a destroyed time-of-day widget stops listening to encounters", async () => {
    const fixed = await import("./assets/widget-Pk7rTst6.js"); // a chunk: src/gamefix.c rewrites it
    const text = await (await fetch("./assets/widget-Pk7rTst6.js")).text();
    const plain = new Function(text.replace(/export (function|class)/g, "$1") + "\nreturn { makeWidget };")();
    const run = (mod) => {
      const log = [];
      class Base { add() {} preDestroy() { log.push("container preDestroy"); } }
      const B = { eventTarget: new EventTarget() };
      const W = mod.makeWidget(Base, B), w = new W();
      B.eventTarget.dispatchEvent(new Event("onEncounterPhase"));
      if (typeof w.preDestroy === "function") w.preDestroy();
      B.eventTarget.dispatchEvent(new Event("onEncounterPhase"));
      return w.seen + " " + log.join(",");
    };
    eq(run(fixed), "1 container preDestroy", "rewritten");
    eq(run(plain), "2 container preDestroy", "plain");
  });
  await check("gamefix: the system save parsed with fewer calls gives the same data", async () => {
    const fixed = await import("./assets/system-Pk7rTst4.js"); // a chunk: src/gamefix.c rewrites it
    const text = await (await fetch("./assets/system-Pk7rTst4.js")).text();
    const plain = new Function(text.replace(/export (function|class)/g, "$1") + "\nreturn { makeGameData };")();
    class GameStats { constructor(s) { this.s = s; } }
    class Egg { constructor(e) { this.e = e; } }
    const Ribbons = { fromJSON: (r) => (r === "gone" ? undefined : { ribbons: r }) };
    const N = globalThis.__native, orig = N.parseRevived;
    let native = 0;
    N.parseRevived = function () { native++; return orig.apply(this, arguments); };
    // a system save's shapes: dex and starter entries with *Attr members (numbers, strings, null),
    // the three that stay numbers, eggs (or null), stats, ribbons deep down (one revived to nothing)
    const dexData = {}, starterData = {};
    for (let i = 1; i <= 400; i++) {
      dexData[i] = { seenAttr: i * 977, caughtAttr: i % 7 ? String(2 ** 40 + i) : null, natureAttr: i, seenCount: i % 5, ivs: [1, 2, 3, i % 32, 5, 6] };
      starterData[i] = { moveset: null, eggMoves: i % 16, candyCount: i, abilityAttr: 3, passiveAttr: 1, valueReduction: 0, ribbons: i % 50 ? 0 : "gone", classicWinCount: 0 };
    }
    const save = JSON.stringify({ trainerId: 1, secretId: 2, dexData, starterData, gameStats: { battles: 5, nested: { xAttr: 2 } },
      eggs: [{ id: 1, tierAttr: 3 }, { id: 2 }], voucherCounts: { 0: 1 }, unlocks: { 0: true }, achvUnlocks: {}, timestamp: 1 });
    const ser = (x) => JSON.stringify(x, (k, v) => (typeof v === "bigint" ? "big:" + v : v && typeof v === "object" && !Array.isArray(v) && v.constructor !== Object ? { [v.constructor.name]: Object.assign({}, v) } : v));
    let f, p;
    try {
      f = ser(fixed.makeGameData(GameStats, Egg, Ribbons).parseSystemData(save));
      p = ser(plain.makeGameData(GameStats, Egg, Ribbons).parseSystemData(save));
    } finally { N.parseRevived = orig; }
    eq(f, p, "system data");
    if (!native) return "the rewritten code didn't use parseRevived";
    // and the error a bad *Attr value gives
    const bad = JSON.stringify({ dexData: { 1: { seenAttr: 1.5 } } });
    const err = (mk) => { try { mk.makeGameData(GameStats, Egg, Ribbons).parseSystemData(bad); return "none"; } catch (e) { return e.name; } };
    eq(err(fixed), err(plain), "error");
  });
  await check("gamefix: a save is written and uploaded as the same text with fewer calls", async () => {
    const fixed = await import("./assets/save-Pk7rTstK.js"); // a chunk: src/gamefix.c rewrites it
    const text = await (await fetch("./assets/save-Pk7rTstK.js")).text();
    const plain = new Function(text.replace(/export function/g, "function") + "\nreturn { makeSave };")();
    class Mon { constructor(id) { this.id = id; this.species = { big: id }; this.drop = undefined; } toJSON() { return { ...this, species: this.id * 2, list: [undefined, () => 1, null, NaN, -0, 1e21, 0.1] }; } }
    class Keyed { toJSON(k) { return "key " + k; } }
    const system = { trainerId: 7, dexData: {}, names: ["Pok\u00e9mon \u2640 \ud83d\ude00", "q\"\\/\n\t\u0001\u007f\u2028", ""], when: new Date(0), inf: Infinity, no: undefined, fn() {},
      edge: [0n, 2147483647n, 2147483648n, 2147483649n, 2n ** 70n], neg: -2147483649, k: new Keyed(), ks: [new Keyed()], empty: {}, none: [], nested: [[[]], [{ a: [{}] }]], bool: [true, false],
      "odd \"key\"": 1, 5: "index key", map: new Map([[1, 2]]), proto: Object.create({ inherited: 1 }) };
    for (let i = 1; i < 60; i++) system.dexData[i] = { caughtAttr: BigInt(i) << BigInt(i), seenAttr: BigInt(i), ivs: [i, i / 3, -i], s: null };
    const session = { seed: "abc", party: [new Mon(1), new Mon(2)], money: 1234.5, waveIndex: 3 };
    const run = async (mod) => {
      const store = {}, posts = [];
      const noop = () => {};
      const O = { ui: { savingIcon: { show: noop, hide: noop } }, sessionSlotId: 2, phaseManager: {} };
      const oe = {};
      const { Api, GameData } = mod.makeSave(O, { username: "u" }, oe, (t) => t, (n) => "session" + n, {}, "client-1", async () => [true], (t) => t);
      oe.savedata = new Api();
      oe.savedata.doPost = async (url, body) => { posts.push(url, body); return { text: async () => "" }; };
      const d = new GameData();
      d.getSystemSaveData = () => system; d.getSessionSaveData = () => session; d.validateSystemData = () => true;
      const proto = Object.getPrototypeOf(globalThis.localStorage), orig = proto.setItem;
      proto.setItem = function (k, v) { store[k] = v; };
      let ok;
      try { ok = await d.saveAll(true, true); } finally { proto.setItem = orig; }
      // a second upload alone, after a change: nothing kept from the first
      session.money++;
      await oe.savedata.updateAll({ system, session, sessionSlotId: undefined, clientSessionId: "c" });
      session.money--;
      return JSON.stringify([ok, store, posts]);
    };
    const s0 = globalThis.__pkrSaveStats();
    const f = await run(fixed), s1 = globalThis.__pkrSaveStats(), p = await run(plain);
    eq(f, p, "texts");
    eq(p.length > 5000, true, "the save was written");
    eq(s1.reused - s0.reused, 2, "texts reused for the upload");
    // what saveJSON itself writes, and what it leaves to JSON.stringify
    const N = globalThis.__native, rep = (k, v) => (typeof v == "bigint" ? (v <= 0x80000000 ? Number(v) : v.toString()) : v);
    for (const [name, o] of [["session", session], ["edges", { e: system.edge, n: system.names, k: system.k, ks: system.ks, d: system.dexData, o: [system.fn, system.inf], u: undefined }]])
      eq(N.saveJSON(o), JSON.stringify(o, rep), "native: " + name);
    const loop = {}; loop.self = loop;
    for (const [name, o] of [["a negative BigInt", { a: -5n }], ["a boxed value", { a: new Number(1) }], ["a lone surrogate", { a: "\ud800" }], ["a cycle", loop], ["a Map", { m: new Map() }]])
      eq(N.saveJSON(o), undefined, name);
    let threw = "";
    try { N.saveJSON({ toJSON() { throw new Error("mine"); } }); } catch (e) { threw = e.message; }
    eq(threw, "mine", "an exception");
  });
  await check("gamefix: the shop's TM lists are worked out once per opening, same offers", async () => {
    const fixed = await import("./assets/shop-Pk7rTstG.js"); // a chunk: src/gamefix.c rewrites it
    const text = await (await fetch("./assets/shop-Pk7rTstG.js")).text();
    const plain = new Function(text.replace(/export function/g, "function") + "\nreturn { makeShop };")();
    const run = async (mod) => {
      let lists = 0;
      const seen = [];
      const { Pokemon, Phase } = mod.makeShop(() => { lists++; }, (party) => { for (let i = 0; i < 3; i++) seen.push(tms(party)); });
      const tms = (party) => party.map((p) => { const l = p.getCompatibleTms(true, true, true); const r = l.join(); l.length = 0; return r; }).join("/");
      const party = [1, 2].map((n) => Object.assign(new Pokemon(), { species: { getTms: () => [1, 2, 3, 4, 5, 6 + n] }, getFormKey: () => "", getFusionFormKey: () => null,
        fusionSpecies: n === 2 ? { getTms: () => [9, 1] } : null, moveset: [{ moveId: n }], usedTMs: [3], getLevelMoves: () => [[1, 5]] }));
      const phase = Object.assign(new Phase(), { getPoolType: () => 0, getModifierCount: () => 3, getModifierTypeOptions(n) { seen.push(party[0].getCompatibleTms().join()); return [n, tms(party)]; } });
      seen.push(phase.start(party));
      const during = lists;
      party[0].usedTMs.push(4); // a TM used: the next opening must see it
      seen.push(tms(party), phase.start(party));
      // an error in the pool's code leaves nothing kept
      phase.getPoolType = () => { throw new Error("x"); };
      try { phase.start(party); } catch (e) { seen.push(e.message); }
      party[1].usedTMs.push(2);
      seen.push(tms(party));
      return [JSON.stringify(seen), during];
    };
    const f = await run(fixed), p = await run(plain);
    eq(f[0], p[0], "lists and offers");
    eq(f[1] + "/" + p[1], "3/9", "lists worked out in one opening");
  });
  await check("gamefix: the item transfer list rebuilds only when a quantity changes", async () => {
    const fixed = await import("./assets/party-Pk7rTst3.js"); // a chunk: src/gamefix.c rewrites it
    const text = await (await fetch("./assets/party-Pk7rTst3.js")).text();
    const plain = new Function(text.replace(/export (function|class)/g, "$1") + "\nreturn { makeParty, makeParty2 };")();
    const X = { MODIFIER_TRANSFER: 7, CHECK: 3 };
    // up/down presses with left/right quantity changes in between, on items and on cancel (4e3)
    const run = (mod, mode, make) => {
      const Party = mod[make](X);
      const ui = new Party();
      Object.assign(ui, { partyUiMode: mode, options: [0, 1, 2, 3, 4e3], optionsCursor: 0,
        transferQuantities: [3, 1, 5, 2], transferQuantitiesMax: [3, 4, 5, 2], rebuilds: 0, window: "" });
      ui.updateOptions = function () { this.rebuilds++; this.window = this.transferQuantities.join(","); };
      ui.moveOptionCursor = function (e) { this.optionsCursor = (this.optionsCursor + (e ? 1 : this.options.length - 1)) % this.options.length; return true; };
      ui.updateOptions();
      const out = [];
      for (const [k, v] of [["d"], ["d"], ["q", 2], ["u"], ["d"], ["d"], ["d"], ["d"], ["q", 1], ["u"], ["u"]]) {
        if (k === "q") { ui.transferQuantities[ui.options[ui.optionsCursor]] = v; ui.updateOptions(); continue; }
        const r = ui.processModifierTransferModeUpDownInput(k === "u" ? 0 : 1);
        out.push(r + ":" + ui.optionsCursor + ":" + ui.transferQuantities.join(",") + ":" + ui.window);
      }
      return { out: out.join(" "), rebuilds: ui.rebuilds };
    };
    for (const make of ["makeParty", "makeParty2"]) {
      for (const mode of [X.MODIFIER_TRANSFER, X.CHECK]) {
        const f = run(fixed, mode, make), p = run(plain, mode, make);
        eq(f.out, p.out, make + ": transfer list " + mode);
        const want = mode === X.MODIFIER_TRANSFER ? 6 : 3; // first build + 2 left/right changes (+ 3 resets to the maximum)
        if (f.rebuilds !== want) return make + ": transfer list: " + f.rebuilds + " rebuilds, want " + want + " (plain " + p.rebuilds + ")";
      }
    }
  });
  await check("net: Blob, object URLs and FileReader", async () => {
    const blob = new Blob(["abc", new Uint8Array([100, 101])], { type: "text/plain" });
    eq(blob.size, 5, "size");
    eq(await blob.text(), "abcde");
    const r = await fetch(URL.createObjectURL(blob));
    eq(await r.text(), "abcde", "blob: fetch");
    const fr = new FileReader();
    const done = new Promise((res) => { fr.onload = res; });
    fr.readAsText(blob);
    await within(2000, done, "FileReader");
    eq(fr.result, "abcde", "FileReader");
  });

  // ------------------------------------------------------------ storage
  await check("storage: localStorage and cookies", () => {
    localStorage.setItem("smoke", "1");
    eq(localStorage.getItem("smoke"), "1");
    eq(localStorage.smoke, "1", "property access");
    localStorage.removeItem("smoke");
    eq(localStorage.getItem("smoke"), null, "removed");
    document.cookie = "smoke=yes; path=/";
    if (!document.cookie.includes("smoke=yes")) return "cookie not set: " + document.cookie;
  });
  await check("storage: the game's Gamepad Support setting is stored as on, the rest of the settings untouched", async () => {
    const rt = globalThis.__rt, before = localStorage.getItem("settings");
    const off = '{"meta":{"gameVersion":"1"},"audio":{"enableAudio":false},"gamepad":{"activeIndex":2,"enabled":false},"general":{"enableTouchControls":false}}';
    try {
      localStorage.setItem("settings", off);
      eq(localStorage.getItem("settings"), off.replace('"enabled":false', '"enabled":true'), "switched off");
      const on = off.replace('"enabled":false', '"enabled":true');
      localStorage.setItem("settings", on); eq(localStorage.getItem("settings"), on, "on");
      localStorage.setItem("settings", "not json \"enabled\":false"); eq(localStorage.getItem("settings"), "not json \"enabled\":false", "not JSON");
      localStorage.setItem("other", off); eq(localStorage.getItem("other"), off, "another key");
      rt.keepGamepadSupport = false;
      localStorage.setItem("settings", off); eq(localStorage.getItem("settings"), off, "with the switch off: as the game wrote it");
    } finally {
      delete rt.keepGamepadSupport; localStorage.removeItem("other");
      if (before === null) localStorage.removeItem("settings"); else localStorage.setItem("settings", before);
    }
  });
  await check("storage: saved to the data folder by the writer thread", () => {
    const N = globalThis.__native, file = N.baseURL && String(N.baseURL).startsWith("https://offline.invalid") ? "localStorage-offline.json" : "localStorage.json";
    localStorage.setItem("smoke-saved", "on the card");
    globalThis.__rt.flushStorage(); // forced: waits for the writer thread
    const saved = JSON.parse(N.readFile(file) || "{}");
    eq(saved["smoke-saved"], "on the card", file);
    localStorage.removeItem("smoke-saved");
  });
  // The page runs twice on the same data folder (tests/run_page.sh): the first run leaves a damaged
  // file and its backup, the second must have started from the backup.
  let damage = null;
  await check("storage: a write keeps the file it replaces; a damaged file is kept aside and the backup loaded", () => {
    const N = globalThis.__native, file = N.baseURL && String(N.baseURL).startsWith("https://offline.invalid") ? "localStorage-offline.json" : "localStorage.json";
    if (localStorage.getItem("smoke-bak") != null) { // the second run
      eq(localStorage.getItem("smoke-bak"), "older", "loaded from the backup");
      eq(N.readFile(file + ".bad"), "{damaged", "the damaged file is kept");
      eq(JSON.parse(N.readFile(file))["smoke-bak"], "older", "the file is whole again");
      return;
    }
    localStorage.setItem("smoke-bak", "older");
    globalThis.__rt.flushStorage();
    localStorage.setItem("smoke-bak", "newer");
    globalThis.__rt.flushStorage();
    eq(JSON.parse(N.readFile(file + ".bak"))["smoke-bak"], "older", "the replaced file is the backup");
    eq(JSON.parse(N.readFile(file))["smoke-bak"], "newer", file);
    if (!N.writeFile("smoke-move.txt", "x") || !N.renameFile("smoke-move.txt", file + ".bad") || N.readFile(file + ".bad") !== "x") return "renameFile";
    if (N.renameFile("smoke-none.txt", file + ".bad") || N.readFile(file + ".bad") !== "x") return "renaming a missing file must leave the target";
    damage = () => N.writeFile(file, "{damaged");
  });

  // ------------------------------------------------------------ images and Canvas 2D
  let img;
  await check("image: PNG decodes (worker thread)", async () => {
    img = new Image();
    const loaded = new Promise((res, rej) => { img.onload = res; img.onerror = () => rej(new Error("image error")); });
    img.src = PNG_3x2;
    await within(5000, loaded, "image load");
    eq([img.naturalWidth, img.naturalHeight], [3, 2]);
  });
  await check("canvas2d: fillRect, drawImage and getImageData", () => {
    const c = document.createElement("canvas");
    c.width = 8; c.height = 4;
    const ctx = c.getContext("2d");
    ctx.fillStyle = "#ffff00";
    ctx.fillRect(0, 0, 8, 4);
    ctx.drawImage(img, 0, 0);
    const d = ctx.getImageData(0, 0, 8, 1).data;
    eq(Array.from(d.slice(0, 4)), [255, 0, 0, 255], "red pixel");
    eq(Array.from(d.slice(4, 8)), [0, 255, 0, 255], "green pixel");
    eq(Array.from(d.slice(16, 20)), [255, 255, 0, 255], "background");
    const b = Array.from(d.slice(8, 12)); // half-transparent blue over yellow
    if (Math.abs(b[0] - 127) > 3 || Math.abs(b[2] - 128) > 3 || b[3] !== 255) return "blended pixel " + b;
  });
  await check("image: one decoded copy when drawn; dropped when unused, decoded again when drawn", async () => {
    const im = new Image();
    const loaded = new Promise((res, rej) => { im.onload = res; im.onerror = () => rej(new Error("image error")); });
    im.src = PNG_3x2;
    await within(5000, loaded, "image load");
    const draw = () => {
      const c = document.createElement("canvas");
      c.width = 4; c.height = 2;
      const x = c.getContext("2d");
      x.drawImage(im, 0, 0);
      return Array.from(x.getImageData(0, 0, 2, 1).data);
    };
    const m0 = N.imageMemory();
    eq(draw(), [255, 0, 0, 255, 0, 255, 0, 255], "drawn");
    const m1 = N.imageMemory();
    eq(m1[1] - m0[1], 0, "decoded bytes after drawing (the drawn copy replaces the decoded one)");
    N.imageTrim(0);
    const m2 = N.imageMemory();
    if (!(m2[1] < m1[1] && m2[2] > m1[2])) return "not dropped: " + m1 + " -> " + m2;
    eq(draw(), [255, 0, 0, 255, 0, 255, 0, 255], "drawn again");
    const m3 = N.imageMemory();
    if (!(m3[3] > m2[3])) return "not decoded again: " + m2 + " -> " + m3;
  });
  await check("canvas2d: a canvas without pixels (out of memory) draws nothing and doesn't throw", () => {
    // 40000 px wide: plutovg refuses it, as an allocation that failed (log225); the runtime collects
    // garbage and tries once more, then the canvas stays without pixels
    const c = document.createElement("canvas");
    c.width = 40000; c.height = 4;
    const x = c.getContext("2d");
    x.shadowColor = "#000"; x.shadowOffsetX = 1;
    x.font = "16px sans-serif";
    x.fillText("text", 0, 0); x.strokeText("text", 0, 0); x.fillRect(0, 0, 2, 2);
    const m = x.measureText("text"), t = x.getTransform();
    if (typeof m.width !== "number" || t.a !== 1) return "metrics " + m.width + ", transform a " + t.a;
  });
  await check("canvas2d: measureText", () => {
    const ctx = document.createElement("canvas").getContext("2d");
    ctx.font = "16px sans-serif";
    const m = ctx.measureText("Hello");
    if (typeof m.width !== "number" || !(m.width >= 0)) return "width " + m.width;
  });

  await check("canvas2d: text from the glyph cache has the pixels plutovg draws", async () => {
    let bytes;
    try { const r = await fetch("./test-font.ttf"); if (r.ok) bytes = await r.arrayBuffer(); } catch (e) { /* none */ }
    if (!bytes || !bytes.byteLength) { console.log("[test] note: no test font here: glyph cache not compared"); return; }
    await new FontFace("pkrtestfont", bytes).load();
    const c = document.createElement("canvas");
    c.width = 300; c.height = 120;
    const ctx = c.getContext("2d");
    const lines = () => N.canvasStats().match(/glyph cache: (\d+) lines/)[1] | 0;
    const draw = () => {
      ctx.clearRect(0, 0, 300, 120);
      ctx.save();
      ctx.font = "31px pkrtestfont";
      ctx.fillStyle = "#f8f8f8";
      ctx.shadowColor = "#6b5a73"; ctx.shadowOffsetX = 3; ctx.shadowOffsetY = 3;
      ctx.fillText("Wild Pikachu used Thunder!", 2.25, 30); // shadow, fractional pen positions
      ctx.shadowColor = "rgba(0,0,0,0)";
      ctx.translate(-7.6, 0.4);
      ctx.fillStyle = "rgba(40,200,90,0.6)";
      ctx.fillText("AVAToffy fjord", 0, 64); // glyphs sharing columns: plutovg draws those
      ctx.font = "13px pkrtestfont";
      ctx.fillText("small text, partly off the canvas edge", 120.7, 118);
      ctx.fillText("above the top", 10, 4);
      ctx.restore();
      return Array.from(ctx.getImageData(0, 0, 300, 120).data);
    };
    const before = lines();
    const cached = draw(), cachedAgain = draw(), used = lines() - before;
    N.setGlyphCache(false);
    let plain;
    try { plain = draw(); } finally { N.setGlyphCache(true); }
    if (lines() - before !== used) return "cache used while off";
    if (used < 4) return "glyph cache used for " + used + " lines of 10";
    // The same pixels, but for a level of coverage on the odd edge pixel of a curve (src/canvas2d.c).
    let ink = 0, off = 0, worst = 0, at = -1;
    for (let p = 0; p < plain.length; p += 4) {
      if (plain[p + 3]) ink++;
      let d = 0;
      for (let k = 0; k < 4; k++) d = Math.max(d, Math.abs(plain[p + k] - cached[p + k]), Math.abs(cachedAgain[p + k] - cached[p + k]));
      if (d) off++;
      if (d > worst) worst = d, at = p >> 2;
    }
    if (ink < 1000) return "little drawn: " + ink;
    if (worst > 2 || off > ink / 200) return off + " of " + ink + " pixels differ, up to " + worst + " (pixel " + at + ")";
    console.log("[test] note: glyph cache drew " + used + " of 10 lines; " + off + " of " + ink + " pixels differ by up to " + worst + "; " +
      N.canvasStats().replace(/.*\| /, ""));
  });

  // ------------------------------------------------------------ WebGL
  // A shader that doesn't compile fails its program's link, twice, without stopping the app: on the
  // Vita, vitaGL's shader cache wrote the missing program out and crashed (1.3.1, patches/vitagl-0004).
  await check("webgl: a shader that doesn't compile fails its link (twice)", () => {
    const c = document.createElement("canvas");
    const gl = c.getContext("webgl");
    if (!gl) return "no context";
    const link = () => {
      const p = gl.createProgram();
      for (const [type, src] of [[gl.VERTEX_SHADER, "attribute vec2 pos; void main() { gl_Position = vec4(pos, 0.0, 1.0); }"],
        [gl.FRAGMENT_SHADER, "precision mediump float; void main() { gl_FragColor = pkrNotDeclared; }"]]) {
        const s = gl.createShader(type);
        gl.shaderSource(s, src);
        gl.compileShader(s);
        gl.attachShader(p, s);
      }
      gl.linkProgram(p);
      return gl.getProgramParameter(p, gl.LINK_STATUS);
    };
    const a = link(), b = link();
    while (gl.getError()) { /* (drained: the failed links may leave one) */ }
    return a || b ? "linked: " + a + ", " + b : true;
  });
  await check("webgl: shaders compile and link (with a Cg-reserved identifier)", () => {
    const c = document.createElement("canvas");
    c.width = 960; c.height = 544;
    const gl = c.getContext("webgl");
    if (!gl) return "no context";
    // Names the first call that raised a GL error (vitaGL rejects some enums desktop GL accepts).
    const stale = [];
    for (let e; (e = gl.getError()) && stale.length < 8;) stale.push("0x" + e.toString(16));
    if (stale.length) console.log("[test] note: GL errors pending before the WebGL check: " + stale.join(" "));
    const ok = (step) => { const e = gl.getError(); if (e) throw new Error("GL error 0x" + e.toString(16) + " after " + step); };
    const sh = (type, src) => {
      const s = gl.createShader(type);
      gl.shaderSource(s, src);
      gl.compileShader(s);
      ok("compileShader");
      if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(s));
      return s;
    };
    const p = gl.createProgram();
    gl.attachShader(p, sh(gl.VERTEX_SHADER, "attribute vec2 pos; void main() { gl_Position = vec4(pos, 0.0, 1.0); }"));
    // "texture" is a reserved word in Cg; js/webgl.js renames it (as in Phaser's batch shader).
    gl.attachShader(p, sh(gl.FRAGMENT_SHADER, "precision mediump float; uniform vec4 color; " +
      "void main() { vec4 texture = color; gl_FragColor = texture; }"));
    gl.linkProgram(p);
    if (!gl.getProgramParameter(p, gl.LINK_STATUS)) return "link: " + gl.getProgramInfoLog(p);
    ok("linkProgram");
    gl.useProgram(p);
    const buf = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, buf);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 1, -1, -1, 1, 1, 1]), gl.STATIC_DRAW);
    const loc = gl.getAttribLocation(p, "pos");
    gl.enableVertexAttribArray(loc);
    gl.vertexAttribPointer(loc, 2, gl.FLOAT, false, 0, 0);
    ok("vertex setup");
    gl.uniform4f(gl.getUniformLocation(p, "color"), 0, 0.5, 1, 1);
    // Into a framebuffer object, as Phaser's render targets do (reading the screen's back buffer
    // is not reliable in Vita3K).
    const tex = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, tex);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 16, 16, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
    const fb = gl.createFramebuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER, fb);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, tex, 0);
    if (gl.checkFramebufferStatus(gl.FRAMEBUFFER) !== gl.FRAMEBUFFER_COMPLETE) return "framebuffer incomplete";
    ok("framebuffer setup");
    gl.viewport(0, 0, 16, 16);
    gl.clearColor(1, 0, 0, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
    ok("uniform/viewport/clear");
    gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
    ok("drawArrays");
    const px = new Uint8Array(4);
    gl.readPixels(8, 8, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px);
    ok("readPixels");
    // On the Vita's GPU (vitaGL reports "SGX543MP4+") pixels are read back from GPU memory, which
    // Vita3K doesn't fill from its host renderer (always zeros): there only the calls are checked.
    const vitagl = /SGX543/.test(String(gl.getParameter(gl.RENDERER)));
    if (vitagl) console.log("[test] note: vitaGL: pixel readback not checked");
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    gl.deleteFramebuffer(fb);
    gl.deleteTexture(tex);
    if (!vitagl && (px[0] > 5 || Math.abs(px[1] - 128) > 3 || px[2] < 250)) return "pixel " + Array.from(px);
  });

  await check("webgl: the viewport follows the bound framebuffer (Phaser 4 sets it only when its numbers change)", () => {
    // WebGL's viewport is global: set once while a render target is bound, it still holds after
    // binding the screen. gl.c maps it differently for each (the screen is scaled to fit), so it
    // has to map it again when the framebuffer changes. A quad over the canvas's top-right quarter
    // must land on the screen's top-right quarter.
    const c = document.createElement("canvas");
    c.width = 1920; c.height = 1080;
    const gl = c.getContext("webgl", {});
    const t = gl.createTexture(); gl.bindTexture(gl.TEXTURE_2D, t);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 64, 64, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(64 * 64 * 4));
    const fb = gl.createFramebuffer(); gl.bindFramebuffer(gl.FRAMEBUFFER, fb);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t, 0);
    gl.viewport(0, 0, 1920, 1080);
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    const sh = (type, src) => { const x = gl.createShader(type); gl.shaderSource(x, src); gl.compileShader(x); return x; };
    const p = gl.createProgram();
    gl.attachShader(p, sh(gl.VERTEX_SHADER, "attribute vec2 pos; void main() { gl_Position = vec4(pos, 0.0, 1.0); }"));
    gl.attachShader(p, sh(gl.FRAGMENT_SHADER, "precision mediump float; void main() { gl_FragColor = vec4(0.0, 1.0, 0.0, 1.0); }"));
    gl.bindAttribLocation(p, 0, "pos"); gl.linkProgram(p); gl.useProgram(p);
    const b = gl.createBuffer(); gl.bindBuffer(gl.ARRAY_BUFFER, b);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([0, 0, 1, 0, 0, 1, 1, 1]), gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
    gl.disable(gl.BLEND); gl.disable(gl.SCISSOR_TEST);
    gl.clearColor(0, 0, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT);
    gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
    const px = new Uint8Array(4), at = (x, y) => (gl.readPixels(x, y, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px), px[1]);
    const inside = at(720, 400), outside = at(240, 130); // the screen's pixels (960x544, bottom-up)
    gl.deleteFramebuffer(fb); gl.deleteTexture(t);
    // (Vita3K: the log's "[gl] viewport ... -> 0,2 960x540" lines show the mapping; its readback isn't reliable)
    if (/SGX543/.test(String(gl.getParameter(gl.RENDERER)))) { console.log("[test] note: vitaGL: viewport pixels not checked"); return; }
    if (inside < 200 || outside > 50) return "green inside/outside the quarter: " + inside + "/" + outside;
  });

  await check("webgl: a canvas-size render target is stored and drawn at half size", () => {
    // gl.c allocates render targets the size of the canvas at half size and scales drawing into
    // them to match. It knew which framebuffers those were by a table indexed by id, and vitaGL's
    // framebuffer ids are addresses: on the console (and Vita3K) nothing matched, and drawing
    // landed at twice its size (1.1.13: the summary's scrolling descriptions). The target is made
    // here before this canvas's first frame, as the game's first ones are.
    const c = document.createElement("canvas");
    c.width = 1920; c.height = 1080;
    const gl = c.getContext("webgl", {});
    const target = (w, h) => {
      const t = gl.createTexture(); gl.bindTexture(gl.TEXTURE_2D, t);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, w, h, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
      const fb = gl.createFramebuffer(); gl.bindFramebuffer(gl.FRAMEBUFFER, fb);
      gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t, 0);
      gl.bindFramebuffer(gl.FRAMEBUFFER, null);
      gl.bindFramebuffer(gl.FRAMEBUFFER, fb); // bound again later, as Phaser does each frame
      return { t, fb, scale: gl.pkrTargetScale() };
    };
    const big = target(1920, 1080);
    if (big.scale !== 0.5) return "canvas-size target drawn at scale " + big.scale;
    const sh = (type, src) => { const x = gl.createShader(type); gl.shaderSource(x, src); gl.compileShader(x); return x; };
    const p = gl.createProgram();
    gl.attachShader(p, sh(gl.VERTEX_SHADER, "attribute vec2 pos; void main() { gl_Position = vec4(pos, 0.0, 1.0); }"));
    gl.attachShader(p, sh(gl.FRAGMENT_SHADER, "precision mediump float; void main() { gl_FragColor = vec4(0.0, 1.0, 0.0, 1.0); }"));
    gl.bindAttribLocation(p, 0, "pos"); gl.linkProgram(p); gl.useProgram(p);
    const b = gl.createBuffer(); gl.bindBuffer(gl.ARRAY_BUFFER, b);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([0, 0, 1, 0, 0, 1, 1, 1]), gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
    gl.disable(gl.BLEND); gl.disable(gl.SCISSOR_TEST);
    gl.viewport(0, 0, 1920, 1080);
    gl.clearColor(0, 0, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT);
    gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4); // the top-right quarter: 480..960 x 270..540 of the 960x540 texture
    const px = new Uint8Array(4), at = (x, y) => (gl.readPixels(x, y, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px), px[1]);
    const inside = at(720, 400), outside = at(240, 130);
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    const screen = gl.pkrTargetScale();
    gl.deleteFramebuffer(big.fb); gl.deleteTexture(big.t);
    const small = target(320, 180); // may get the deleted one's ids
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    gl.deleteFramebuffer(small.fb); gl.deleteTexture(small.t);
    if (screen !== 1 || small.scale !== 1) return "scale on the screen " + screen + ", on a 320x180 target " + small.scale;
    if (/SGX543/.test(String(gl.getParameter(gl.RENDERER)))) { console.log("[test] note: vitaGL: render target pixels not checked"); return; }
    if (inside < 200 || outside > 50) return "green inside/outside the quarter: " + inside + "/" + outside;
  });

  await check("webgl: instanced drawing and vertex array objects (Phaser 4 requires them)", () => {
    const c = document.createElement("canvas");
    c.width = 960; c.height = 544;
    const gl = c.getContext("webgl");
    const inst = gl.getExtension("ANGLE_instanced_arrays"), vaoExt = gl.getExtension("OES_vertex_array_object");
    if (!inst || !vaoExt) return "extensions: " + gl.getSupportedExtensions().join(" ");
    if (gl.getExtension("ANGLE_instanced_arrays") !== inst) return "a second getExtension gave another object";
    if (typeof gl.drawArraysInstanced === "function") return "WebGL 2 names on a WebGL 1 context";
    for (let e; (e = gl.getError());) { /* earlier checks' errors */ }
    const ok = (step) => { const e = gl.getError(); if (e) throw new Error("GL error 0x" + e.toString(16) + " after " + step); };
    const sh = (type, src) => { const s = gl.createShader(type); gl.shaderSource(s, src); gl.compileShader(s); return s; };
    const p = gl.createProgram();
    // a quad (pos) moved per instance (off): two instances, around x = -0.5 and x = 0.5, a gap between
    gl.attachShader(p, sh(gl.VERTEX_SHADER, "attribute vec2 pos; attribute vec2 off; void main() { gl_Position = vec4(pos * 0.25 + off, 0.0, 1.0); }"));
    gl.attachShader(p, sh(gl.FRAGMENT_SHADER, "precision mediump float; void main() { gl_FragColor = vec4(0.0, 1.0, 0.0, 1.0); }"));
    gl.bindAttribLocation(p, 0, "pos");
    gl.bindAttribLocation(p, 1, "off");
    gl.linkProgram(p);
    if (!gl.getProgramParameter(p, gl.LINK_STATUS)) return "link: " + gl.getProgramInfoLog(p);
    const vao = vaoExt.createVertexArrayOES();
    if (!vao || !vaoExt.isVertexArrayOES(vao)) return "no vertex array";
    vaoExt.bindVertexArrayOES(vao);
    const quad = gl.createBuffer(), offs = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, quad);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 1, -1, -1, 1, 1, 1]), gl.STATIC_DRAW);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
    gl.bindBuffer(gl.ARRAY_BUFFER, offs);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-0.5, 0, 0.5, 0]), gl.STATIC_DRAW);
    gl.enableVertexAttribArray(1);
    gl.vertexAttribPointer(1, 2, gl.FLOAT, false, 0, 0);
    inst.vertexAttribDivisorANGLE(1, 1);
    ok("vertex array setup");
    vaoExt.bindVertexArrayOES(null); // the setup must be kept by the vertex array, not the context
    gl.disableVertexAttribArray(1);
    gl.viewport(0, 0, 960, 544);
    gl.clearColor(0, 0, 0, 1);
    gl.clear(gl.COLOR_BUFFER_BIT);
    gl.useProgram(p);
    vaoExt.bindVertexArrayOES(vao);
    inst.drawArraysInstancedANGLE(gl.TRIANGLE_STRIP, 0, 4, 2);
    ok("drawArraysInstanced");
    vaoExt.bindVertexArrayOES(null);
    const px = new Uint8Array(4), at = (x, y) => (gl.readPixels(x, y, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px), px[1]);
    const vitagl = /SGX543/.test(String(gl.getParameter(gl.RENDERER)));
    const left = at(240, 272), right = at(720, 272), middle = at(480, 272);
    vaoExt.deleteVertexArrayOES(vao);
    if (vaoExt.isVertexArrayOES(vao)) return "deleted vertex array still there";
    if (vitagl) { console.log("[test] note: vitaGL: instanced pixels not checked"); return; }
    if (left < 200 || right < 200 || middle > 50) return "pixels left/right/middle " + [left, right, middle];
  });

  await check("webgl: Phaser 4's sprite shader gives the same pixels with the Vita corrections", () => {
    // Phaser 4's STANDARD fragment shader, cut down: texture picked by outTexDatum, tint mode by
    // outTintEffect.a, unpremultiplied by alpha. Named like a Phaser 4 shader, js/webgl.js corrects
    // it (rounding, a guarded division); named otherwise, it compiles as written.
    const fs = (name) => "#define SHADER_NAME " + name + "\nprecision mediump float;\n" +
      "#define TEXTURE_COUNT 2\nuniform sampler2D uMainSampler[TEXTURE_COUNT]; varying vec2 outTexCoord; varying float outTexDatum; varying vec4 outTintEffect; varying vec4 outTint;\n" +
      "vec4 getTexture (vec2 texCoord) {\n#if TEXTURE_COUNT == 1\nreturn texture2D(uMainSampler[0], texCoord);\n#else\nif (outTexDatum == 0.0) return texture2D(uMainSampler[0], texCoord);\n" +
      "    #define ELSE_TEX_CASE(INDEX) else if (outTexDatum == float(INDEX)) return texture2D(uMainSampler[INDEX], texCoord);\n" +
      "    ELSE_TEX_CASE(1)\nelse return vec4(0.0, 0.0, 0.0, 0.0);\n#endif\n}\n" +
      "vec4 applyTint(vec4 texture) { float tintMode = outTintEffect.a; vec3 unpremultTexture = texture.rgb / texture.a;\n" +
      "float alpha = texture.a * outTint.a; vec3 color = vec3(unpremultTexture);\n" +
      "if (tintMode == 0.0) { color *= outTint.bgr; } else if (tintMode == 1.0) { color = outTint.bgr; } else if (tintMode == 2.0) { color += outTint.bgr; }\n" +
      "return vec4(color * alpha, alpha); }\n" +
      "void main () { gl_FragColor = applyTint(getTexture(outTexCoord)); }";
    const r = __rt.fixPhaser4(fs("STANDARD__X__FRAGMENT"));
    eq(r.applied.length, 3, "corrections applied: " + r.applied.join(", "));
    // vitaGL compiles a sampler array as one sampler: Phaser 4's, sized by a macro and read through
    // one, must reach the GL as separate samplers (the desktop's pixels are right either way).
    const arrays = {}, split = __rt.splitSamplerArrays(fs("STANDARD__X__FRAGMENT"), arrays);
    eq(arrays.uMainSampler, 2, "array size");
    if (/uMainSampler\s*\[/.test(split) || !/texture2D\(uMainSampler_pkr1, texCoord\)/.test(split)) return "sampler array left: " + split;
    const c = document.createElement("canvas");
    c.width = 960; c.height = 544;
    const gl = c.getContext("webgl");
    const vitagl = /SGX543/.test(String(gl.getParameter(gl.RENDERER)));
    const sh = (type, src) => { const s = gl.createShader(type); gl.shaderSource(s, src); gl.compileShader(s); return s; };
    const vs = "attribute vec2 pos; attribute float datum; attribute float mode; varying vec2 outTexCoord; varying float outTexDatum;" +
      " varying vec4 outTintEffect; varying vec4 outTint; void main() { gl_Position = vec4(pos, 0.0, 1.0); outTexCoord = pos * 0.5 + 0.5;" +
      " outTexDatum = datum; outTintEffect = vec4(0.0, 0.0, 0.0, mode); outTint = vec4(0.2, 0.6, 1.0, 1.0); }";
    const prog = (name) => {
      const p = gl.createProgram();
      gl.attachShader(p, sh(gl.VERTEX_SHADER, vs)); gl.attachShader(p, sh(gl.FRAGMENT_SHADER, fs(name)));
      gl.bindAttribLocation(p, 0, "pos"); gl.linkProgram(p);
      if (!gl.getProgramParameter(p, gl.LINK_STATUS)) throw new Error(name + ": " + gl.getProgramInfoLog(p));
      return p;
    };
    // two 2x1 textures: an opaque texel and a transparent one
    const tex = (rgba) => {
      const t = gl.createTexture(); gl.bindTexture(gl.TEXTURE_2D, t);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST); gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE); gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 2, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array(rgba)); return t;
    };
    const t0 = tex([200, 100, 50, 255, 0, 0, 0, 0]), t1 = tex([30, 220, 90, 255, 0, 0, 0, 0]);
    const buf = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, buf);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 1, -1, -1, 1, 1, 1]), gl.STATIC_DRAW);
    const frame = (p) => {
      gl.useProgram(p);
      gl.uniform1i(gl.getUniformLocation(p, "uMainSampler[0]"), 0); gl.uniform1i(gl.getUniformLocation(p, "uMainSampler[1]"), 1);
      gl.activeTexture(gl.TEXTURE0); gl.bindTexture(gl.TEXTURE_2D, t0); gl.activeTexture(gl.TEXTURE1); gl.bindTexture(gl.TEXTURE_2D, t1);
      gl.activeTexture(gl.TEXTURE0);
      gl.bindBuffer(gl.ARRAY_BUFFER, buf); gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
      gl.disableVertexAttribArray(1); gl.disableVertexAttribArray(2);
      gl.disable(gl.BLEND); gl.viewport(0, 0, 960, 544);
      const out = [], px = new Uint8Array(4);
      for (const datum of [0, 1]) for (const mode of [0, 1, 2]) {
        gl.vertexAttrib1f(gl.getAttribLocation(p, "datum"), datum); gl.vertexAttrib1f(gl.getAttribLocation(p, "mode"), mode);
        gl.clearColor(0.5, 0.5, 0.5, 1); gl.clear(gl.COLOR_BUFFER_BIT);
        gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
        for (const x of [240, 720]) { gl.readPixels(x, 272, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, px); out.push(px.join(".")); }
      }
      return out.join(" ");
    };
    const fixed = frame(prog("STANDARD__X__FRAGMENT")), plain = frame(prog("PLAIN_FOR_THE_TEST"));
    const e = gl.getError();
    if (e) return "GL error 0x" + e.toString(16);
    if (vitagl) { console.log("[test] note: vitaGL: pixels not compared"); return; }
    if (fixed !== plain) return "corrected " + fixed + " | as written " + plain;
  });

  // ------------------------------------------------------------ audio
  await check("audio: decodeAudioData decodes a WAV", async () => {
    const ctx = new AudioContext();
    const buf = await within(5000, ctx.decodeAudioData(makeWav()), "decode");
    if (Math.abs(buf.duration - 0.1) > 0.01) return "duration " + buf.duration;
    const src = ctx.createBufferSource();
    src.buffer = buf;
    src.connect(ctx.destination);
    src.start();
    await within(3000, new Promise((res) => { src.onended = res; }), "onended");
  });

  await check("audio: a WAV over the kept budget is written out, dropped, and played from its file", async () => {
    const ctx = new AudioContext();
    const before = N.audioKept(0); // no budget: samples that aren't playing go
    try {
      const buf = await within(5000, ctx.decodeAudioData(makeWav()), "decode");
      let k = before;
      for (let i = 0; i < 50 && !(k[4] > before[4] && k[2] > before[2]); i++) await sleep(100), (k = N.audioKept());
      if (!(k[4] > before[4])) return "not written out: " + k;
      if (!(k[2] > before[2])) return "not dropped: " + k;
      const src = ctx.createBufferSource();
      src.buffer = buf;
      src.connect(ctx.destination);
      src.start();
      await within(3000, new Promise((res) => { src.onended = res; }), "onended");
      const after = N.audioKept();
      if (!(after[3] > k[3])) return "not brought back: " + after;
    } finally {
      N.audioKept(10 * 1048576);
    }
  });

  // ------------------------------------------------------------ D-pad cursor for the game's windows (js/modal_nav.js)
  await check("start cover: up from the game's loading scene to its first phase, with the loader's progress", async () => {
    const rt = globalThis.__rt, N = globalThis.__native, saved = rt.renderer, native = N.bootCover, calls = [];
    const battle = { phaseManager: { getCurrentPhase: () => phase } }, loading = { load: { totalToLoad: 10, progress: 0.43 } };
    let phase = null;
    N.bootCover = (t) => { calls.push(t); native(t); };
    if (N.bootCover === native) return "can't watch bootCover";
    rt.renderer = { game: { scene: { getScene: (k) => (k === "battle" ? battle : k === "loading" ? loading : null), scenes: [] } } };
    try {
      await nextFrame(); await nextFrame(); await nextFrame();
      loading.load.progress = 1; await nextFrame(); await nextFrame();
      phase = { phaseName: "SmokeFirstPhase" }; await nextFrame(); await nextFrame();
      phase = null; await nextFrame(); await nextFrame(); // off for good
      eq(calls, ["Starting PokeRogue\n\nGame data 43%", "Starting PokeRogue\n\nPreparing the game", null], "cover texts");
    } finally { rt.renderer = saved; N.bootCover = native; native(null); }
  });
  await check("modal_nav: D-pad over a form's fields and buttons, cross, circle, keyboard closed", async () => {
    const rt = globalThis.__rt;
    if (!rt.modalNav || typeof rt.onFormTextDone !== "function") return "js/modal_nav.js not loaded";
    // Stand-ins with the members of the game's FormModalUiHandler that modal_nav.js goes by.
    const calls = [];
    const obj = (name) => ({ name, visible: true, alpha: 1, tint: 0xffffff, setTint(t) { this.tint = t; }, clearTint() { this.tint = 0xffffff; } });
    const modalContainer = obj("modal");
    const field = (name) => {
      const box = obj(name + " box"); box.parentContainer = modalContainer; box.list = [obj(name + " bg")];
      return { box, input: { node: { name }, setFocus() { calls.push("focus " + name); } } };
    };
    const button = (name) => { const bg = obj(name); bg.parentContainer = modalContainer; bg.emit = (ev) => calls.push(ev + " " + name); return bg; };
    const user = field("user"), pass = field("pass"), ok = button("ok"), back = button("back");
    const h = {
      active: true, modalContainer, inputs: [user.input, pass.input], inputContainers: [user.box, pass.box], buttonBgs: [ok, back],
      processInput(b) { calls.push("game " + b); return false; }, cancelAction() { calls.push("cancel"); },
    };
    let handler = h;
    // (A phase for js/bootstrap.js's [phase] lines too: expect-log.txt has the line it must log.)
    let phase = { phaseName: "SmokeWaitPhase" };
    // (And an input controller with the game's Gamepad Support switched off: js/bootstrap.js puts it back.)
    const inputController = { gamepadSupport: false, setGamepadSupport(on) { this.gamepadSupport = on; } };
    const battle = { ui: { getHandler: () => handler, overlayActive: false }, tweens: { getTweensOf: () => [] },
      phaseManager: { getCurrentPhase: () => phase }, inputController };
    setTimeout(() => { phase = { phaseName: "SmokeNextPhase" }; }, 1100);
    const saved = rt.renderer;
    rt.renderer = { game: { scene: { getScene: (k) => (k === "battle" ? battle : null), scenes: [] } } };
    try {
      await nextFrame(); await nextFrame();
      const st = rt.modalNav.states.get(h);
      if (!st) return "the window was not picked up";
      const tinted = () => [user.box.list[0], pass.box.list[0], ok, back].filter((o) => o.tint !== 0xffffff).map((o) => o.name);
      eq(tinted(), ["user bg"], "cursor at the start");
      eq(h.processInput(1), true, "DOWN is taken"); eq(tinted(), ["pass bg"], "after DOWN");
      h.processInput(0); h.processInput(0); eq(tinted(), ["back"], "UP wraps to the last button");
      h.processInput(3); eq(tinted(), ["user bg"], "RIGHT wraps to the first field");
      h.processInput(5); eq(calls, ["focus user"], "CROSS on a field");
      rt.onFormTextDone(user.input.node, pass.input.node, true); eq(tinted(), ["pass bg"], "keyboard closed, password next");
      rt.onFormTextDone(pass.input.node, null, true); eq(tinted(), ["ok"], "after the last field: the first button");
      h.processInput(5); eq(calls, ["focus user", "pointerdown ok"], "CROSS on a button");
      rt.onFormTextDone(pass.input.node, null, false); eq(tinted(), ["pass bg"], "keyboard cancelled: back on its field");
      h.processInput(6); eq(calls.slice(2), ["cancel"], "CIRCLE");
      eq(h.processInput(4), false, "submit is the game's"); eq(calls.slice(3), ["game 4"], "submit reached the game");
      back.visible = false; h.processInput(0); eq(tinted(), ["user bg"], "a hidden button is skipped");
      battle.ui.overlayActive = true; h.processInput(1); eq(calls.slice(4), ["game 1"], "behind an overlay the game gets the button");
      battle.ui.overlayActive = false;
      handler = { active: true }; await nextFrame(); await nextFrame();
      eq(tinted(), [], "tint removed when the window closes");
      await sleep(1300); // the first phase has ended: its line is logged
      eq(inputController.gamepadSupport, true, "the game's Gamepad Support is put back on");
      rt.keepGamepadSupport = false; inputController.gamepadSupport = false; await sleep(700);
      eq(inputController.gamepadSupport, false, "left alone with the switch off");
    } finally { rt.renderer = saved; delete rt.keepGamepadSupport; }
  });

  // js/compat.js: what doesn't fit this "game" is listed on every start (the second reads it beside
  // the compiled code), and told in a message only when it is new.
  await check("compat: rules that don't fit are listed at every start and told once", async () => {
    const RULE = "hatched Pokemon build their battle info on use (hatch)", rt = globalThis.__rt, notices = rt.storageNotices || (rt.storageNotices = []);
    const before = JSON.parse(__native.readFile("compat.json") || "null"), at = notices.length;
    rt.compat.add("a sixth", "test"); // (the message names five)
    const all = rt.compat.check(true), said = notices.splice(at).join("");
    const rule = all.find((i) => i.what === RULE), file = all.find((i) => i.what === "changes to battle-scene");
    if (!rule || !/^egg-Pk7rTstE\.js, not applied/.test(rule.why)) return "the rule: " + JSON.stringify(all);
    if (!file || !all.some((i) => i.what === "all drawing speed-ups")) return "a missing file, no Phaser: " + JSON.stringify(all);
    eq(all.some((i) => i.what === "changes to egg"), false, "a loaded file listed as missing");
    if (!before) { if (!said.includes("speed-ups don't fit") || !/- and \d+ more/.test(said)) return "first start's message: " + said; }
    else if (said !== (before.late.length ? said : "") || said.includes("battle-scene")) return "told again: " + said;
    if (before && !said.includes("- found while playing")) return "found during play, not told at the next start: " + said;
    rt.compat.add("found while playing", "test"); // from now on: kept for the next start, no message
    eq(notices.length, at, "a message during play");
    if (__native.waitWrites) __native.waitWrites();
    const kept = JSON.parse(__native.readFile("compat.json"));
    eq(kept.app, __native.version, "the app's version");
    eq(kept.late.length + kept.told.filter((n) => n === "found while playing").length, 1, "kept once: " + JSON.stringify(kept));
  });

  // ------------------------------------------------------------ connection lost (last: it leaves its dialog open)
  await check("net: a save request without a connection waits behind the retry dialog", async () => {
    const ctrl = new AbortController();
    let settled = "";
    const p = fetch("http://127.0.0.1:1/savedata/system/verify", { method: "POST", body: "{}", signal: ctrl.signal })
      .then(() => (settled = "resolved"), (e) => (settled = "rejected: " + e));
    for (let i = 0; i < 100 && !__rt.netLostWaiting() && !settled; i++) await sleep(100);
    if (!__rt.netLostWaiting() && !settled) {
      // Vita3K's network may not refuse the connection in time; the logic is the same JS everywhere.
      ctrl.abort();
      console.log("[test] note: no connection error within 10 s, retry dialog not checked");
      return;
    }
    if (!__rt.netLostWaiting()) return "the request " + settled;
    await sleep(300);
    if (settled) return "the request " + settled + " while waiting";
    ctrl.abort();
    await within(2000, p, "abort");
    if (!/^rejected/.test(settled)) return "abort: " + settled;
  });

  if (damage) { // last, so that no later save replaces it
    globalThis.__rt.flushStorage();
    damage();
  }
  const failed = results.filter((r) => !r).length;
  console.log("[test] DONE passed=" + (results.length - failed) + " failed=" + failed);
}

run().catch((e) => console.log("[test] FAIL harness: " + e + "\n" + (e && e.stack)));
