// SPDX-License-Identifier: AGPL-3.0-only
// Core browser globals: console, timers, requestAnimationFrame, events, URL, text encoding, base64,
// crypto, and a small Intl polyfill (QuickJS has no Intl). Runs first; later files build on it.
(function (g) {
  "use strict";
  const N = g.__native;
  const rt = (g.__rt = { missing: new Set() });

  // ---------------------------------------------------------------- missing-API tracking
  // Objects created through tracked() log the first access to any property they lack, which is how
  // we find out what the game expects from the browser.
  rt.tracked = function (obj, label) {
    const proto = Object.getPrototypeOf(obj);
    const fallback = new Proxy(proto || {}, {
      get(target, key, receiver) {
        if (key in target) return Reflect.get(target, key, receiver);
        if (typeof key === "string" && !key.startsWith("__") && !rt.missing.has(label + "." + key)) {
          rt.missing.add(label + "." + key);
          N.log("[missing] " + label + "." + key);
        }
        return undefined;
      },
    });
    Object.setPrototypeOf(obj, fallback);
    return obj;
  };

  // ---------------------------------------------------------------- console
  function fmt(v, depth = 0) {
    if (typeof v === "string") return v;
    if (v instanceof Error) return v.stack ? String(v) + "\n" + v.stack : String(v);
    if (v === null || typeof v !== "object") return String(v);
    if (depth > 1) return Array.isArray(v) ? "[Array]" : "[Object]";
    try {
      if (Array.isArray(v)) return "[" + v.slice(0, 20).map((x) => fmt(x, depth + 1)).join(", ") + (v.length > 20 ? ", …" : "") + "]";
      const keys = Object.keys(v).slice(0, 12);
      return (v.constructor && v.constructor.name !== "Object" ? v.constructor.name + " " : "") +
        "{" + keys.map((k) => k + ": " + fmt(v[k], depth + 1)).join(", ") + (Object.keys(v).length > 12 ? ", …" : "") + "}";
    } catch (e) {
      return "[object]";
    }
  }
  function format(args) {
    if (typeof args[0] === "string" && /%[sdoOif]/.test(args[0])) {
      let i = 1;
      const s = args[0].replace(/%[sdoOifc]/g, (m) => (m === "%c" ? (i++, "") : i < args.length ? fmt(args[i++]) : m));
      return [s, ...args.slice(i).map((a) => fmt(a))].join(" ");
    }
    return args.map((a) => fmt(a)).join(" ");
  }
  // Without a log (player builds, unless config.txt log=1) the console does nothing at all: the
  // game's own logging would otherwise still format every argument.
  const noop = () => {};
  const log = (level) => (N.logging ? (...args) => N.log((level ? level + " " : "") + format(args)) : noop);
  const timers = new Map();
  g.console = {
    log: log(""), info: log(""), debug: log("[debug]"), warn: log("[warn]"), error: log("[error]"),
    trace: log("[trace]"), table: log("[table]"), dir: log(""), group: log("[group]"), groupCollapsed: log("[group]"),
    groupEnd() {}, assert(c, ...a) { if (!c) log("[assert]")(...a); },
    time(l = "default") { timers.set(l, N.now()); },
    timeEnd(l = "default") { const t = timers.get(l); if (t != null) log("")(l + ": " + (N.now() - t).toFixed(1) + " ms"); timers.delete(l); },
    timeLog(l = "default") { const t = timers.get(l); if (t != null) log("")(l + ": " + (N.now() - t).toFixed(1) + " ms"); },
    count() {}, countReset() {},
  };

  // ---------------------------------------------------------------- the time
  // The console's clock can be hours off; once a server has told the real time (net.c), "now"
  // is corrected by the difference. Dates built from explicit values are unchanged.
  const RealDate = Date;
  const nowMs = () => RealDate.now() + N.clockOffset();
  // No rest parameters: `new Date()` runs thousands of times while some screens are built
  // (PokeRogue's event checks), and spreading arguments is slow in QuickJS.
  function PDate(a, b, c, d, e, f, h) {
    if (!new.target) return new RealDate(nowMs()).toString(); // Date() called as a function
    switch (arguments.length) {
      case 0: return new RealDate(nowMs());
      case 1: return new RealDate(a);
      case 2: return new RealDate(a, b);
      case 3: return new RealDate(a, b, c);
      case 4: return new RealDate(a, b, c, d);
      case 5: return new RealDate(a, b, c, d, e);
      case 6: return new RealDate(a, b, c, d, e, f);
      default: return new RealDate(a, b, c, d, e, f, h);
    }
  }
  Object.setPrototypeOf(PDate, RealDate);
  PDate.prototype = RealDate.prototype;
  Object.defineProperty(RealDate.prototype, "constructor", { value: PDate, writable: true, configurable: true });
  PDate.now = nowMs;
  g.Date = PDate;

  // ---------------------------------------------------------------- timers and frames
  let timerSeq = 1;
  const pending = new Map(); // id -> {at, fn, args, interval}
  let rafQueue = [], rafSeq = 1;
  const start = N.now();
  g.performance = {
    now: () => N.now() - start,
    timeOrigin: Date.now(),
    mark() {}, measure() {}, getEntriesByName: () => [], getEntriesByType: () => [], clearMarks() {}, clearMeasures() {},
    memory: undefined,
  };
  g.setTimeout = (fn, ms, ...args) => {
    const id = timerSeq++;
    pending.set(id, { at: N.now() + Math.max(0, +ms || 0), fn, args, interval: 0 });
    return id;
  };
  g.setInterval = (fn, ms, ...args) => {
    const id = timerSeq++;
    const iv = Math.max(4, +ms || 0);
    pending.set(id, { at: N.now() + iv, fn, args, interval: iv });
    return id;
  };
  g.clearTimeout = g.clearInterval = (id) => { pending.delete(id); };
  g.setImmediate = (fn, ...args) => g.setTimeout(fn, 0, ...args);
  g.requestAnimationFrame = (fn) => { const id = rafSeq++; rafQueue.push({ id, fn }); return id; };
  g.cancelAnimationFrame = (id) => { rafQueue = rafQueue.filter((r) => r.id !== id); };
  g.requestIdleCallback = (fn) => g.setTimeout(() => fn({ didTimeout: false, timeRemaining: () => 8 }), 1);
  g.cancelIdleCallback = g.clearTimeout;
  g.queueMicrotask = (fn) => { Promise.resolve().then(fn); };

  function report(e) { N.log("[js] uncaught: " + (e && e.stack ? e + "\n" + e.stack : e)); }
  // The same error again and again (a frame callback failing every frame): logged 5 times, then
  // once more every 600.
  const reported = new Map();
  function reportOnce(e) {
    if (e && e.expectedBySmokeTest) return; // tests/smoke: errors it throws on purpose
    const key = String(e && e.stack ? e + e.stack : e);
    const n = (reported.get(key) || 0) + 1;
    if (reported.size < 100 || reported.has(key)) reported.set(key, n);
    if (n <= 5 || n % 600 === 0) report(n > 5 ? new Error("(" + n + " times) " + e) : e);
  }

  // 128 zeros the game's code reads (only copies them, with flat()) where gamefix.c took out its
  // loops that built them.
  Object.defineProperty(g, "__pkrZero128", { value: new Array(128).fill(0) });
  // The shiny colour arrays gamefix.c keeps, per variant colour cache entry.
  Object.defineProperty(g, "__pkrMemo", { value: new WeakMap() });
  // JSON.parse(text, reviver) for a reviver that can only change the values of keys in `names` or
  // ending in `suffix`, and returns every other value as it is (gamefix.c "system save parsed with
  // fewer calls"). The same walk as the standard's (each value's members first, in key order; a
  // reviver result of undefined deletes the member), but the reviver only runs for those keys
  // instead of all ~21,000 of a late system save (650-900 ms on the Vita, log203).
  // BattleScene.reset ends with this.children.removeAll(true), meant to drop the old battle's objects:
  // on a display list that argument only skips the removal callbacks, so every top-level object (field,
  // arena, trays, bars...) stayed alive, with its sprites in the update list and its texts' textures,
  // once per battle retry: +35 updated objects, +43 textures, ~+1.3 MB of JS heap each on the desktop
  // (gamefix.c "a reset destroys the old battle"). launchBattle makes them all anew; here they are
  // destroyed first. One that throws is left as before.
  // Then, after this frame's JS (reset runs in a tween's onComplete), the tweens left on destroyed
  // objects go too: ones kept to be replayed (persist, stopped) and endless ones (repeat -1), all of
  // whose targets are destroyed game objects (the time-of-day widget's: +8 tweens per retry). A
  // tween still running to its end is left: the game may wait for its onComplete.
  const isDead = (t) => t && typeof t.destroy === "function" && "scene" in t && !t.scene;
  const sweepTweens = (tweens) => {
    if (!tweens || typeof tweens.getTweens !== "function") return;
    for (const tw of tweens.getTweens()) {
      const ts = tw.targets;
      if (!Array.isArray(ts) || !ts.length || !ts.every(isDead)) continue;
      const playing = typeof tw.isPlaying === "function" && tw.isPlaying();
      if (playing && tw.loop !== -1) continue;
      try { tweens.remove(tw); tw.destroy(); } catch (e) { report(e); }
    }
  };
  Object.defineProperty(g, "__pkrDestroyAll", { value: (displayList) => {
    const scene = displayList.scene;
    for (const o of displayList.list.slice()) {
      try { if (o && o.scene && typeof o.destroy === "function") o.destroy(); } catch (e) { report(e); }
    }
    if (scene && scene.tweens) Promise.resolve().then(() => sweepTweens(scene.tweens));
    return displayList.removeAll(true);
  } });
  // Hatching eggs (gamefix.c "hatched Pokemon build their battle info on use"): every hatched Pokemon
  // is a full PlayerPokemon, whose init() builds its battle info box (~40 objects: name, level, HP bar,
  // stats) and puts it in the field UI. The hatch and its summary never show it, and the Pokemon is
  // destroyed after: 89% of a hatch (log212: 21 s for a big one, skip chosen). While an egg makes its
  // Pokemon, init() leaves battleInfo to be built on first use (then as init does: initBattleInfo,
  // then added to the field UI at index 0); destroy() skips one never built.
  //
  // A trainer's party (gamefix.c "a trainer's party builds battle info on use"): starting a trainer
  // battle makes all of the trainer's Pokemon in one frame, each with its info box, and a few frames
  // later updates every one of them (updatePartyForModifiers), though only the one sent out shows
  // its box. The fork's console log of 2026-12-19: a 1.5 s frame at a trainer wave; desktop, a
  // party of six: 61.5 ms in addEnemyPokemon, 28.1 ms without the boxes. Their init() runs under
  // __pkrEnemyInit, which leaves the box to its first use like a hatched Pokemon's; until then
  // updateInfo() has nothing to update (__pkrInfoWaits), and the box built at first use is brought
  // up to date at once (updateInfo with its "instant" argument), as the skipped updates would have.
  let hatching = 0, trainerParty = 0;
  const waiting = new WeakSet(); // trainer Pokemon whose box is not built yet
  const lazyInfoStats = { deferred: 0, built: 0 };
  Object.defineProperty(g, "__pkrEnemyInit", { value: (pokemon) => {
    if (!pokemon.trainerSlot || rt.lazyTrainerInfo === false) return pokemon.init();
    trainerParty++;
    try { return pokemon.init(); } finally { trainerParty--; }
  } });
  Object.defineProperty(g, "__pkrInfoWaits", { value: (pokemon) => waiting.has(pokemon) });
  Object.defineProperty(g, "__pkrHatch", { value: (fn) => {
    hatching++;
    try { return fn(); } finally { hatching--; }
  } });
  Object.defineProperty(g, "__pkrLazyInfoStats", { value: () => Object.assign({}, lazyInfoStats) });
  Object.defineProperty(g, "__pkrInfoInit", { value: (pokemon, fieldUI) => {
    if (!(hatching || trainerParty) || rt.lazyBattleInfo === false || !fieldUI || typeof pokemon.initBattleInfo !== "function" ||
        Object.prototype.hasOwnProperty.call(pokemon, "battleInfo") && pokemon.battleInfo) return false;
    lazyInfoStats.deferred++;
    const sync = trainerParty > 0 && !hatching;
    if (sync) waiting.add(pokemon);
    const ownDestroy = Object.prototype.hasOwnProperty.call(pokemon, "destroy");
    const unhook = () => {
      waiting.delete(pokemon);
      delete pokemon.battleInfo;
      if (!ownDestroy) delete pokemon.destroy;
    };
    Object.defineProperty(pokemon, "battleInfo", {
      configurable: true, enumerable: true,
      get() {
        unhook();
        lazyInfoStats.built++;
        pokemon.initBattleInfo();
        fieldUI.addAt(pokemon.battleInfo, 0);
        if (sync && typeof pokemon.battleInfo.updateInfo === "function") pokemon.battleInfo.updateInfo(pokemon, true);
        return pokemon.battleInfo;
      },
      set(v) { unhook(); pokemon.battleInfo = v; },
    });
    if (!ownDestroy) {
      pokemon.destroy = function () {
        unhook();
        pokemon.battleInfo = undefined; // never built: nothing to destroy
        return pokemon.destroy.apply(this, arguments);
      };
    }
    return true;
  } });
  // The item bar (gamefix.c "item bar icons kept"): ModifierBar.updateModifiers destroyed all its
  // ~46 icons and made them again on every item change (each a container, the item's sprite, its
  // counts, the holder's Pokemon icon): ~250 ms on the Vita, several times a turn late in a run
  // (log209). Here an icon is kept for its item while everything getIcon() draws from is the same:
  // the item's own plain fields (counts, battles left...), its stack counts, and for a held item
  // the holder's icon (atlas, frame, fusion, as addPokemonIcon picks them, and whether that texture
  // is loaded) and treasure count. A kept icon gets back what updateModifiers then sets afresh: shown,
  // without the two pointer listeners it adds again. One under a pointer is made anew (a new icon there
  // gets a pointerover, which shows the tooltip and the bar's overflow row). Icons not used again are
  // destroyed.
  const barStats = { kept: 0, made: 0 };
  Object.defineProperty(g, "__pkrModBarStats", { value: () => Object.assign({}, barStats) });
  const iconSig = (m, scene) => {
    const parts = [];
    for (const k of Object.keys(m)) {
      const v = m[k];
      if (v === null || (typeof v !== "object" && typeof v !== "function")) parts.push(k, String(v));
    }
    const t = m.type;
    parts.push(t && t.iconImage, t && t.id);
    if (typeof m.getMaxStackCount === "function") parts.push(m.getMaxStackCount());
    if (typeof m.getStackCount === "function") parts.push(m.getStackCount());
    const p = m.pokemonId && typeof m.getPokemon === "function" ? m.getPokemon() : null;
    if (p) {
      const key = p.getIconAtlasKey(true, true), id = p.getIconId(true, true), fused = p.isFusion(true);
      const tex = scene && scene.textures && scene.textures.exists(key) ? scene.textures.get(key) : null;
      parts.push("pk", p.id, p.name, p.isPlayer && p.isPlayer(), key, id, tex ? tex.has(id) : "unloaded", fused,
        typeof p.getPersistentTreasureCount === "function" ? p.getPersistentTreasureCount() : "");
      if (fused) parts.push(p.getFusionIconAtlasKey(true, true), p.getFusionIconId(true, true));
    }
    return parts.join("\u0001");
  };
  const pools = new WeakMap();
  Object.defineProperty(g, "__pkrModBarBegin", { value: (bar) => {
    if (rt.keepBarIcons === false) { pools.delete(bar); return bar.removeAll(true); }
    const pool = new Map();
    for (const icon of bar.list) {
      if (icon && icon._pkrMod && !pool.has(icon._pkrMod)) pool.set(icon._pkrMod, icon);
      else if (icon) pool.set(icon, icon); // (not one of ours: destroyed at the end)
    }
    bar.removeAll(false);
    pools.set(bar, pool);
  } });
  Object.defineProperty(g, "__pkrModBarIcon", { value: (bar, m) => {
    const pool = pools.get(bar);
    if (!pool) return m.getIcon();
    const sig = iconSig(m, bar.scene);
    const kept = pool.get(m);
    const over = kept && kept.scene && kept.scene.input && kept.scene.input._over;
    let hovered = false;
    if (over) for (const k in over) if (Array.isArray(over[k]) && over[k].includes(kept)) hovered = true;
    if (kept && kept._pkrSig === sig && kept.scene && !hovered) {
      pool.delete(m);
      barStats.kept++;
      kept.setVisible(true);
      kept.off("pointerover"), kept.off("pointerout");
      return kept;
    }
    barStats.made++;
    const icon = m.getIcon();
    icon._pkrMod = m, icon._pkrSig = sig;
    return icon;
  } });
  Object.defineProperty(g, "__pkrModBarEnd", { value: (bar) => {
    const pool = pools.get(bar);
    if (!pool) return;
    pools.delete(bar);
    for (const icon of pool.values()) if (icon.scene) icon.destroy();
  } });
  // The enemy's move choice (gamefix.c "enemy move choice remembers what it asks again"): within one
  // getNextMove, these Pokemon methods remember their answer per Pokemon (and first argument, a flag
  // for two of them), and sortInSpeedOrder its order per list; speeds (__pkrSpeedSort) are kept too.
  // The choice only simulates, so nothing they read changes during it. The methods are swapped in on
  // the prototype that defines them for the choice and put back after. Switch: __rt.aiMemo = false.
  const AI_KEPT = ["canApplyAbility", "getAbility", "getPassiveAbility", "hasPassive"];
  let aiMemo = null;
  const aiStats = { choices: 0, calls: 0, kept: 0, speeds: 0, speedsKept: 0, orders: 0, ordersKept: 0 };
  function keepAnswers(pokemon) {
    const undo = [];
    for (const name of AI_KEPT) {
      let owner = pokemon;
      while (owner && !Object.prototype.hasOwnProperty.call(owner, name)) owner = Object.getPrototypeOf(owner);
      if (!owner || owner === pokemon || typeof owner[name] !== "function") continue;
      const orig = owner[name], answers = new Map();
      owner[name] = function (flag) {
        if (arguments.length > 1) return orig.apply(this, arguments);
        aiStats.calls++;
        let m = answers.get(this);
        if (!m) answers.set(this, (m = [undefined, undefined]));
        const k = flag ? 1 : 0;
        if (m[k] !== undefined) { aiStats.kept++; return m[k]; }
        return (m[k] = orig.apply(this, arguments));
      };
      undo.push(() => { owner[name] = orig; });
    }
    return undo;
  }
  Object.defineProperty(g, "__pkrAIStats", { value: () => Object.assign({}, aiStats) });
  Object.defineProperty(g, "__pkrAIChoice", { value: (pokemon, fn) => {
    if (aiMemo || rt.aiMemo === false) return fn();
    aiMemo = { speed: new Map(), orders: [] };
    aiStats.choices++;
    const undo = keepAnswers(pokemon);
    try { return fn(); } finally { aiMemo = null; for (const u of undo) u(); }
  } });
  // sortInSpeedOrder (gamefix.c "enemy move choice keeps the speed order"): within a move choice the
  // same list (the same objects in the same order) gets the same order: a copy of the one kept.
  Object.defineProperty(g, "__pkrSpeedOrder", { value: (list, fn) => {
    if (!aiMemo) return fn();
    aiStats.orders++;
    outer: for (const o of aiMemo.orders) {
      if (o.list.length !== list.length) continue;
      for (let i = 0; i < list.length; i++) if (o.list[i] !== list[i]) continue outer;
      aiStats.ordersKept++;
      return o.order.slice();
    }
    const order = fn();
    aiMemo.orders.push({ list: list.slice(), order: order.slice() });
    return order;
  } });
  // sortBySpeed (gamefix.c "speed order sorts with each speed once"): the same comparisons, with each
  // Pokemon's speed computed once per sort (once per move choice inside one).
  Object.defineProperty(g, "__pkrSpeedSort", { value: (list, getPokemon) => {
    if (rt.aiMemo === false)
      return list.sort((a, b) => { const n = getPokemon(a[0]).getEffectiveStat(5); return getPokemon(b[0]).getEffectiveStat(5) - n; });
    const memo = aiMemo ? aiMemo.speed : new Map();
    const speed = (group) => {
      const p = getPokemon(group[0]);
      aiStats.speeds++;
      let v = memo.get(p);
      if (v === undefined) memo.set(p, (v = p.getEffectiveStat(5)));
      else aiStats.speedsKept++;
      return v;
    };
    return list.sort((a, b) => { const n = speed(a); return speed(b) - n; });
  } });
  // A starter select slot's icon (gamefix.c "starter icons kept, not remade"): the slot's old icon,
  // set as `scene.add.sprite(-2, 2, key).setScale(.5).setOrigin(0).setFrame(frame).setTint(0)` would
  // make it, or null to let the game make a new one. The game adds it to the slot next, then brings
  // `badges` to the top.
  // Switch: __rt.keepStarterIcons = false.
  const iconOwners = new WeakMap(); // slot -> its screen's icon animation helper (or null)
  const starterIconStats = { kept: 0, made: 0 };
  Object.defineProperty(g, "__pkrStarterIconStats", { value: () => Object.assign({}, starterIconStats) });
  Object.defineProperty(g, "__pkrStarterIcon", { value: (slot, scene, key, frame, badges) => {
    const old = slot.icon;
    if (rt.keepStarterIcons === false || !old || !old.scene || old.parentContainer !== slot || old.type !== "Sprite" ||
        !scene || !scene.tweens || typeof old.setTexture !== "function") { starterIconStats.made++; return null; }
    let helper = iconOwners.get(slot);
    if (helper === undefined) {
      helper = null;
      const hs = scene.ui && scene.ui.handlers;
      if (Array.isArray(hs)) for (const h of hs) if (h && Array.isArray(h.starterContainers) && h.starterContainers.includes(slot)) helper = h.iconAnimHandler || null;
      iconOwners.set(slot, helper);
    }
    // out of the slot, unless only the badges the game brings to the top next follow it (then
    // taking it out and adding it back leaves the same order)
    const list = slot.list, at = list.indexOf(old);
    let tail = at >= 0 && Array.isArray(badges);
    for (let j = at + 1; tail && j < list.length; j++) if (!badges.includes(list[j])) tail = false;
    if (!tail) slot.remove(old);
    scene.tweens.killTweensOf(old);
    if (old.anims && old.anims.isPlaying) old.anims.stop();
    if (helper && helper.icons instanceof Map) helper.icons.delete(old);
    old.setPosition(-2, 2).setScale(0.5).setOrigin(0).setAlpha(1).setVisible(true).setAngle(0).setFlip(false, false).setDepth(0);
    old.setTexture(key).setFrame(frame).setTint(0);
    starterIconStats.kept++;
    return old;
  } });
  // bigintExcept: see parseRevived.
  Object.defineProperty(g, "__pkrParseSome", { value: (text, reviver, names, suffix, bigintExcept) => {
    // members: src/js_host.c parseRevived; then the root, as the standard does last
    const holder = { "": N.parseRevived(String(text), reviver, names, suffix, bigintExcept) };
    return reviver.call(holder, "", holder[""]);
  } });
  // JSON.stringify of a save (gamefix.c "saves written with fewer calls"): replacer is the game's, which
  // only writes BigInts as numbers or strings, and which native saveJSON does itself. A save to the
  // server writes the system and session data it has just written for the local copy: those texts
  // are kept until the running code ends (nothing else runs in between) and put into it.
  // Switch: __rt.fastSaveJSON = false.
  {
    let kept = null; // [object, text] pairs
    const stats = { native: 0, fallback: 0, reused: 0 };
    Object.defineProperty(g, "__pkrSaveStats", { value: () => Object.assign({}, stats) });
    const keep = (o, text) => {
      if (!o || typeof o !== "object" || typeof text !== "string") return text;
      if (!kept) { kept = new Map(); g.queueMicrotask(() => { kept = null; }); }
      kept.set(o, text);
      return text;
    };
    const write = (o, replacer) => {
      const text = N.saveJSON ? N.saveJSON(o) : undefined;
      if (text !== undefined) { stats.native++; return text; }
      stats.fallback++;
      return JSON.stringify(o, replacer);
    };
    const isPlain = (o) => o && typeof o === "object" && Object.getPrototypeOf(o) === Object.prototype && typeof o.toJSON !== "function";
    Object.defineProperty(g, "__pkrSaveJSON", { value: (o, replacer) => {
      if (rt.fastSaveJSON === false) return JSON.stringify(o, replacer);
      if (!replacer) return keep(o, JSON.stringify(o));
      if (!kept || !isPlain(o)) return keep(o, write(o, replacer));
      let out = "";
      for (const k of Object.keys(o)) {
        const v = o[k];
        let t = v && typeof v === "object" ? kept.get(v) : undefined;
        if (t !== undefined) stats.reused++;
        else {
          t = v && typeof v === "object" ? write(v, replacer) : JSON.stringify(v, replacer);
          if (t === undefined) continue; // no text: the member is left out
        }
        out += (out ? "," : "") + JSON.stringify(k) + ":" + t;
      }
      return "{" + out + "}";
    } });
  }
  // The reward shop's TM lists (gamefix.c "shop's TM lists worked out once"): kept from the first
  // __pkrShop part to the end of the last (or of the running code, should the game throw in between).
  // Switch: __rt.keepShopTms = false.
  {
    let lists = null; // Map(pokemon -> { arguments: list })
    const stats = { made: 0, kept: 0 };
    Object.defineProperty(g, "__pkrShopStats", { value: () => Object.assign({}, stats) });
    Object.defineProperty(g, "__pkrShop", { value: (fn, last) => {
      if (!lists && rt.keepShopTms !== false) { lists = new Map(); g.queueMicrotask(() => { lists = null; }); }
      let ok = false;
      try { fn(); ok = true; } finally { if (last || !ok) lists = null; }
    } });
    Object.defineProperty(g, "__pkrTms", { value: (pokemon, a, b, c, fn) => {
      if (!lists) return fn();
      let m = lists.get(pokemon);
      if (!m) lists.set(pokemon, (m = {}));
      const k = (a ? 1 : 0) + (b ? 2 : 0) + (c ? 4 : 0);
      if (m[k]) stats.kept++;
      else { m[k] = fn(); stats.made++; }
      return m[k].slice();
    } });
  }
  // Party screen slots kept between openings (gamefix.c "party slots kept"). A slot is put aside when
  // the screen closes, in a hidden container of that screen (which is destroyed with it), off the
  // scene's update list; it is given back if what PartySlot.setup() and addPokemonIcon() read is the
  // same. Before it is put aside it is deselected as the game does it, and compared with how setup()
  // left it: a slot that anything else changed is destroyed as before.
  // Switch: __rt.keepPartySlots = false.
  {
    const made = new WeakMap(); // slot -> { key, look, objects, restY }
    const parks = new WeakMap(); // screen -> { box, slots: Map(pokemon -> slot) }
    const plainModes = new Set(); // screen modes whose slots show HP (not "able", "learned"...)
    const stats = { made: 0, reused: 0, kept: 0, changed: 0 };
    Object.defineProperty(g, "__pkrPartyStats", { value: () => Object.assign({}, stats) });
    const keyOf = (screen, scene, index, p) => {
      const b = scene.currentBattle, fusion = p.isFusion();
      return [index, b.getBattlerCount(), !!b.double, screen.isItemManageMode(), p.hp, p.getMaxHp(), p.getHpRatio(), p.level,
        scene.getMaxExpLevel(), p.getNameToRender({ useIllusion: false }), p.name, p.getGender(true), p.status ? p.status.effect : "",
        fusion, p.isShiny(), p.isDoubleShiny(false), p.getBaseVariant(), p.getVariant(), p.fusionVariant, p.shiny,
        p.getIconAtlasKey(true, false), p.getIconId(true, false), fusion && p.getFusionIconAtlasKey(true, false),
        fusion && p.getFusionIconId(true, false), scene.uiTheme, g.localStorage.getItem("prLang"), rt.fontGeneration | 0].join("\u0001");
    };
    const collect = (o, out) => {
      out.push(o);
      if (o.type === "Container") for (const c of o.list) collect(c, out);
      return out;
    };
    const lookOf = (slot, objects) => {
      const out = [];
      for (const o of objects) {
        const st = o.style;
        out.push(o.x, o === slot.pokemonIcon ? 0 : o.y, o.scaleX, o.scaleY, o.originX, o.originY, o.rotation, o.alpha, o.visible,
          o.tintTopLeft, o.texture && o.texture.key, o.frame && o.frame.name, o._text, st && st.color, st && st.shadowColor);
      }
      return out;
    };
    const same = (a, b) => {
      if (a.length !== b.length) return false;
      for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
      return true;
    };
    Object.defineProperty(g, "__pkrPartySlot", { value: (screen, scene, index, pokemon, make) => {
      if (rt.keepPartySlots === false || typeof scene.__pkrIconCode !== "function") return make();
      const key = keyOf(screen, scene, index, pokemon), mode = screen.partyUiMode, icons = screen.iconAnimHandler;
      const park = parks.get(screen);
      let slot = park && plainModes.has(mode) && park.slots.get(pokemon);
      if (slot && slot.scene && made.get(slot).key === key) {
        park.slots.delete(pokemon);
        park.box.remove(slot);
        slot.removeFromDisplayList(); // as a new one: the game adds it next
        const info = made.get(slot);
        for (const o of info.objects) if (o.preUpdate) o.addToUpdateList();
        slot.pokemonIcon.y = info.restY;
        icons.addOrUpdate(slot.pokemonIcon, 1);
        stats.reused++;
      } else {
        slot = make();
        stats.made++;
        const d = icons.icons.get(slot.pokemonIcon);
        if (d && slot.slotHpText.visible && !slot.slotDescriptionLabel.visible) {
          plainModes.add(mode);
          const objects = collect(slot, []);
          made.set(slot, { key, look: lookOf(slot, objects), objects, restY: d.restY });
        }
      }
      // the last one: slots nobody asked for (changed, or their Pokemon has left the party)
      if (park && park.slots.size && index === scene.getPlayerParty().length - 1) {
        for (const o of park.slots.values()) if (o.scene) o.destroy();
        park.slots.clear();
      }
      return slot;
    } });
    Object.defineProperty(g, "__pkrPartyKeep", { value: (screen) => {
      if (rt.keepPartySlots === false || !screen.partyContainer.scene) return;
      const icons = screen.iconAnimHandler.icons;
      for (const slot of screen.partySlots) {
        const info = made.get(slot);
        if (!info || !slot.scene || slot.parentContainer !== screen.partySlotsContainer) continue;
        slot.deselect();
        slot.setTransfer(false);
        const objects = collect(slot, []);
        if (!same(info.objects, objects) || !same(info.look, lookOf(slot, objects))) { stats.changed++; continue; }
        let park = parks.get(screen);
        if (!park) {
          park = { box: slot.scene.add.container(0, 0).setVisible(false), slots: new Map() };
          screen.partyContainer.add(park.box);
          parks.set(screen, park);
        }
        const old = park.slots.get(slot.pokemon);
        if (old) old.destroy();
        screen.partySlotsContainer.remove(slot);
        park.box.add(slot);
        for (const o of objects) if (o.preUpdate) o.removeFromUpdateList();
        icons.delete(slot.pokemonIcon);
        park.slots.set(slot.pokemon, slot);
        stats.kept++;
      }
    } });
  }
  // PokemonIconAnimHelper's two loops (gamefix.c "party icons of destroyed slots dropped"): every
  // 200 ms and every frame of a jump they set the y of all the helper's icons, and the starter
  // select screen's helper keeps ~90 icons, still moved all run long while the screen is hidden
  // (log145: 6-10% of a battle frame's JS). An icon Phaser won't draw (itself or a container it is
  // in has visible false) is skipped and remembered with its outermost hidden object; just before a frame is
  // drawn (the game's prerender event), a helper whose hidden object is shown again sets its icons
  // as the loop would have, from the same state (the loops run whenever that state changes). So a
  // drawn icon always has the y the game's code gives it. Destroyed icons are dropped (0.86).
  {
    const pending = new Set();
    let hooked = false;
    // The outermost hidden container from c up (null: all shown), once per container in a loop (the
    // starter screen's icons are each in a slot of their own: hidden slots in a hidden screen); the
    // pending helpers then wait on that one screen rather than on each slot (1.1.20: the jump loop
    // runs every frame of a jump, and flush checked ~90 slots every frame).
    const rootOf = (c, memo) => {
      if (!c) return null;
      let r = memo.get(c);
      if (r !== undefined) return r;
      r = rootOf(c.parentContainer, memo) || (c.visible === false ? c : null);
      memo.set(c, r);
      return r;
    };
    // An icon remembers the hidden object it waited on (_pkrRoot): while that one is still hidden
    // and still the icon or above it, the icon is still not drawn, and the walk up to it (2-3
    // parents) replaces the search through a new memo (1.2: the starter screen's 87 icons kept
    // after a run starts, 0.06 ms a sync on the desktop each frame of a jump).
    const under = (icon, r) => {
      for (let c = icon; c; c = c.parentContainer) if (c === r) return true;
      return false;
    };
    const sync = (h, defer) => {
      let roots = null, memo = null, last = null;
      h.icons.forEach((d, icon) => {
        if (!icon.scene) { h.icons.delete(icon); return; }
        let r = null;
        if (defer) {
          const k = icon._pkrRoot;
          if (k && k.visible === false && k.scene && under(icon, k)) r = k;
          else r = icon._pkrRoot = rootOf(icon.parentContainer, memo || (memo = new Map())) || (icon.visible === false ? icon : null);
        }
        if (r) { if (r !== last) (roots || (roots = new Set())).add(r), (last = r); return; }
        icon.y = d.restY + h.getCurrentOffset(d.mode);
      });
      h._pkrRoots = roots;
      if (roots) pending.add(h); else pending.delete(h);
    };
    const flush = () => {
      for (const h of pending) {
        for (const r of h._pkrRoots) if (r.visible !== false || !r.scene) { sync(h, true); break; }
      }
    };
    Object.defineProperty(g, "__pkrIcons", { value: { sync, flush } }); // tests/smoke
    Object.defineProperty(g, "__pkrIconSync", { value: (h) => {
      const game = rt.renderer && rt.renderer.game;
      if (!hooked && game && game.events) game.events.on("prerender", flush), (hooked = true);
      sync(h, hooked);
    } });
  }

  rt.frameHooks = [];
  rt.onFrame = function (nowAbs) {
    const now = nowAbs;
    for (const h of rt.frameHooks) { try { h(now); } catch (e) { report(e); } }
    const q = rafQueue;
    rafQueue = [];
    const ts = now - start;
    for (const r of q) {
      const queued = rafQueue.length;
      try { r.fn(ts); } catch (e) {
        reportOnce(e);
        // Phaser asks for its next frame at the end of its step: one exception (log225: out of
        // memory in a text's drawing) would stop the game for good while its sound plays on. A
        // callback that threw before asking again is called again next frame, under the same id
        // (up to 300 frames in a row: a one-off callback that always throws isn't kept forever).
        if ((r.retries = (r.retries || 0) + 1) <= 300 && !rafQueue.slice(queued).some((n) => n.fn === r.fn)) rafQueue.push(r);
      }
    }
    // Timers due by the frame's start, in due order, after the game's frame: when a frame runs
    // long, the game sees released buttons (in its frame) before its button-repeat intervals fire;
    // run first, those repeated a press the player had already let go of (cursor skipping an entry
    // after a slow frame). New timers scheduled meanwhile wait for the next frame.
    const due = [];
    for (const [id, t] of pending) if (t.at <= now) due.push([id, t]);
    due.sort((a, b) => a[1].at - b[1].at);
    for (const [id, t] of due) {
      if (!pending.has(id)) continue;
      if (t.interval) t.at = now + t.interval; else pending.delete(id);
      try { typeof t.fn === "function" ? t.fn(...t.args) : (0, eval)(String(t.fn)); } catch (e) { report(e); }
    }
  };

  // ---------------------------------------------------------------- events
  class Event {
    constructor(type, init = {}) {
      this.type = type;
      this.bubbles = !!init.bubbles;
      this.cancelable = !!init.cancelable;
      this.composed = !!init.composed;
      this.defaultPrevented = false;
      this.timeStamp = g.performance.now();
      this.target = this.currentTarget = this.srcElement = null;
      this.isTrusted = false;
      this._stop = false;
      this._stopNow = false;
    }
    preventDefault() { if (this.cancelable) this.defaultPrevented = true; }
    stopPropagation() { this._stop = true; }
    stopImmediatePropagation() { this._stop = this._stopNow = true; }
    composedPath() { return this._path || []; }
    get returnValue() { return !this.defaultPrevented; }
  }
  class CustomEvent extends Event { constructor(t, i = {}) { super(t, i); this.detail = i.detail ?? null; } }
  class UIEvent extends Event { constructor(t, i = {}) { super(t, i); this.view = g; this.detail = i.detail || 0; } }
  class KeyboardEvent extends UIEvent {
    constructor(t, i = {}) {
      super(t, i);
      Object.assign(this, { key: i.key || "", code: i.code || "", keyCode: i.keyCode || 0, which: i.keyCode || 0,
        charCode: 0, location: 0, repeat: !!i.repeat, altKey: !!i.altKey, ctrlKey: !!i.ctrlKey,
        metaKey: !!i.metaKey, shiftKey: !!i.shiftKey, isComposing: false });
    }
    getModifierState() { return false; }
  }
  class MouseEvent extends UIEvent {
    constructor(t, i = {}) {
      super(t, i);
      const x = i.clientX || 0, y = i.clientY || 0;
      Object.assign(this, { clientX: x, clientY: y, pageX: x, pageY: y, screenX: x, screenY: y, x, y,
        offsetX: x, offsetY: y, movementX: 0, movementY: 0, button: i.button || 0, buttons: i.buttons || 0,
        altKey: false, ctrlKey: false, metaKey: false, shiftKey: false, relatedTarget: null });
    }
    getModifierState() { return false; }
  }
  class PointerEvent extends MouseEvent {
    constructor(t, i = {}) {
      super(t, i);
      Object.assign(this, { pointerId: i.pointerId || 1, pointerType: i.pointerType || "mouse", isPrimary: true,
        width: 1, height: 1, pressure: i.pressure || 0 });
    }
  }
  class TouchEvent extends UIEvent {
    constructor(t, i = {}) { super(t, i); this.touches = i.touches || []; this.changedTouches = i.changedTouches || []; this.targetTouches = i.targetTouches || []; }
  }
  class WheelEvent extends MouseEvent { constructor(t, i = {}) { super(t, i); this.deltaX = i.deltaX || 0; this.deltaY = i.deltaY || 0; this.deltaZ = 0; this.deltaMode = 0; } }
  class FocusEvent extends UIEvent {}
  class ErrorEvent extends Event { constructor(t, i = {}) { super(t, i); this.message = i.message || ""; this.error = i.error; } }
  class ProgressEvent extends Event { constructor(t, i = {}) { super(t, i); this.lengthComputable = !!i.lengthComputable; this.loaded = i.loaded || 0; this.total = i.total || 0; } }
  class GamepadEvent extends Event { constructor(t, i = {}) { super(t, i); this.gamepad = i.gamepad || null; } }
  class PromiseRejectionEvent extends Event { constructor(t, i = {}) { super(t, i); this.promise = i.promise; this.reason = i.reason; } }

  const listenersKey = Symbol("listeners");
  class EventTarget {
    addEventListener(type, fn, opts) {
      if (!fn) return;
      const map = (this[listenersKey] ||= new Map());
      let list = map.get(type);
      if (!list) map.set(type, (list = []));
      const capture = typeof opts === "boolean" ? opts : !!(opts && opts.capture);
      if (list.some((l) => l.fn === fn && l.capture === capture)) return;
      list.push({ fn, capture, once: !!(opts && opts.once), signal: opts && opts.signal });
      if (opts && opts.signal) opts.signal.addEventListener("abort", () => this.removeEventListener(type, fn, opts));
    }
    removeEventListener(type, fn, opts) {
      const list = this[listenersKey] && this[listenersKey].get(type);
      if (!list) return;
      const capture = typeof opts === "boolean" ? opts : !!(opts && opts.capture);
      const i = list.findIndex((l) => l.fn === fn && l.capture === capture);
      if (i >= 0) list.splice(i, 1);
    }
    // Dispatch along the parent chain (capture, target, bubble). Elements expose parentNode;
    // document's parent is window.
    dispatchEvent(ev) {
      const path = [];
      for (let n = this; n; n = n === g.document ? g : n.parentNode || (n.nodeType ? null : null)) {
        path.push(n);
        if (n === g) break;
      }
      ev.target = ev.srcElement = this;
      ev._path = path;
      const invoke = (node, phase) => {
        const list = node[listenersKey] && node[listenersKey].get(ev.type);
        if (list) {
          ev.currentTarget = node;
          ev.eventPhase = phase;
          for (const l of list.slice()) {
            if (phase === 1 && !l.capture) continue;
            if (phase === 3 && l.capture) continue;
            if (l.once) node.removeEventListener(ev.type, l.fn, l.capture);
            try { typeof l.fn === "function" ? l.fn.call(node, ev) : l.fn.handleEvent(ev); } catch (e) { report(e); }
            if (ev._stopNow) break;
          }
        }
        const handler = node["on" + ev.type];
        if (phase !== 1 && typeof handler === "function" && !ev._stopNow) {
          ev.currentTarget = node;
          try { if (handler.call(node, ev) === false) ev.preventDefault(); } catch (e) { report(e); }
        }
      };
      for (let i = path.length - 1; i > 0 && !ev._stop; i--) invoke(path[i], 1);
      if (!ev._stop) invoke(this, 2);
      if (ev.bubbles) for (let i = 1; i < path.length && !ev._stop; i++) invoke(path[i], 3);
      ev.currentTarget = null;
      return !ev.defaultPrevented;
    }
  }

  Object.assign(g, { Event, CustomEvent, UIEvent, KeyboardEvent, MouseEvent, PointerEvent, TouchEvent, WheelEvent,
    FocusEvent, ErrorEvent, ProgressEvent, GamepadEvent, PromiseRejectionEvent, EventTarget });

  // ---------------------------------------------------------------- AbortController / DOMException
  class DOMException extends Error {
    constructor(message = "", name = "Error") { super(message); this.name = name; }
  }
  class AbortSignal extends EventTarget {
    constructor() { super(); this.aborted = false; this.reason = undefined; this.onabort = null; }
    throwIfAborted() { if (this.aborted) throw this.reason; }
    static abort(reason) { const c = new AbortController(); c.abort(reason); return c.signal; }
    static timeout(ms) { const c = new AbortController(); g.setTimeout(() => c.abort(new DOMException("timeout", "TimeoutError")), ms); return c.signal; }
    static any(signals) { const c = new AbortController(); for (const s of signals) { if (s.aborted) c.abort(s.reason); else s.addEventListener("abort", () => c.abort(s.reason)); } return c.signal; }
  }
  class AbortController {
    constructor() { this.signal = new AbortSignal(); }
    abort(reason = new DOMException("The operation was aborted.", "AbortError")) {
      if (this.signal.aborted) return;
      this.signal.aborted = true;
      this.signal.reason = reason;
      this.signal.dispatchEvent(new Event("abort"));
    }
  }
  Object.assign(g, { DOMException, AbortSignal, AbortController });

  // ---------------------------------------------------------------- text encoding, base64
  class TextEncoder {
    get encoding() { return "utf-8"; }
    encode(s = "") { return new Uint8Array(N.utf8Encode(String(s))); }
    encodeInto(s, dest) { const b = this.encode(s); const n = Math.min(b.length, dest.length); dest.set(b.subarray(0, n)); return { read: s.length, written: n }; }
  }
  class TextDecoder {
    constructor(label = "utf-8") { this.encoding = String(label).toLowerCase(); }
    decode(buf) {
      if (buf == null) return "";
      if (this.encoding !== "utf-8" && this.encoding !== "utf8") {
        const u = ArrayBuffer.isView(buf) ? new Uint8Array(buf.buffer, buf.byteOffset, buf.byteLength) : new Uint8Array(buf);
        let s = "";
        for (let i = 0; i < u.length; i++) s += String.fromCharCode(u[i]);
        return s;
      }
      return N.utf8Decode(buf);
    }
  }
  // Native: offline saves are base64 of the whole save, too slow a character at a time in JS.
  g.btoa = (s) => {
    const r = N.btoa(String(s));
    if (r === null) throw new DOMException("Invalid character", "InvalidCharacterError");
    return r;
  };
  g.atob = (s) => {
    const r = N.atob(String(s));
    if (r === null) throw new DOMException("Invalid character", "InvalidCharacterError");
    return r;
  };
  Object.assign(g, { TextEncoder, TextDecoder });

  // ---------------------------------------------------------------- URL
  class URLSearchParams {
    constructor(init = "") {
      this._list = [];
      if (typeof init === "string") {
        for (const part of init.replace(/^\?/, "").split("&")) {
          if (!part) continue;
          const i = part.indexOf("=");
          const dec = (x) => decodeURIComponent(x.replace(/\+/g, " "));
          this._list.push(i < 0 ? [dec(part), ""] : [dec(part.slice(0, i)), dec(part.slice(i + 1))]);
        }
      } else if (init && typeof init === "object") {
        const entries = Symbol.iterator in init ? init : Object.entries(init);
        for (const [k, v] of entries) this._list.push([String(k), String(v)]);
      }
    }
    append(k, v) { this._list.push([String(k), String(v)]); this._update(); }
    delete(k) { this._list = this._list.filter(([x]) => x !== k); this._update(); }
    get(k) { const e = this._list.find(([x]) => x === k); return e ? e[1] : null; }
    getAll(k) { return this._list.filter(([x]) => x === k).map(([, v]) => v); }
    has(k) { return this._list.some(([x]) => x === k); }
    set(k, v) {
      const i = this._list.findIndex(([x]) => x === k);
      if (i < 0) this._list.push([String(k), String(v)]);
      else { this._list[i][1] = String(v); this._list = this._list.filter(([x], j) => x !== k || j === i); }
      this._update();
    }
    sort() { this._list.sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0)); this._update(); }
    forEach(fn, thisArg) { for (const [k, v] of this._list) fn.call(thisArg, v, k, this); }
    keys() { return this._list.map(([k]) => k)[Symbol.iterator](); }
    values() { return this._list.map(([, v]) => v)[Symbol.iterator](); }
    entries() { return this._list.map((e) => [e[0], e[1]])[Symbol.iterator](); }
    [Symbol.iterator]() { return this.entries(); }
    get size() { return this._list.length; }
    toString() { const enc = (x) => encodeURIComponent(x).replace(/%20/g, "+"); return this._list.map(([k, v]) => enc(k) + "=" + enc(v)).join("&"); }
    _update() { if (this._url) this._url._search = this._list.length ? "?" + this.toString() : ""; }
  }

  const URL_RE = /^([a-zA-Z][a-zA-Z0-9+.-]*:)(?:\/\/(?:([^:@/]*)(?::([^@/]*))?@)?([^:/?#]*)(?::(\d+))?)?([^?#]*)(\?[^#]*)?(#.*)?$/;
  const blobs = new Map();
  let blobSeq = 1;
  class URL {
    constructor(url, base) {
      url = String(url);
      if (base !== undefined && !/^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(url)) url = N.resolveURL(String(base instanceof URL ? base.href : base), url);
      const m = URL_RE.exec(url);
      if (!m) throw new TypeError("Invalid URL: " + url);
      this._protocol = m[1].toLowerCase();
      this.username = m[2] || "";
      this.password = m[3] || "";
      this._hostname = (m[4] || "").toLowerCase();
      this._port = m[5] || "";
      this._pathname = m[6] || (m[4] !== undefined ? "/" : "");
      this._search = m[7] && m[7] !== "?" ? m[7] : "";
      this._hash = m[8] && m[8] !== "#" ? m[8] : "";
      this._params = null;
    }
    get protocol() { return this._protocol; }
    set protocol(v) { this._protocol = String(v).replace(/:?$/, ":"); }
    get hostname() { return this._hostname; }
    set hostname(v) { this._hostname = String(v); }
    get port() { return this._port; }
    set port(v) { this._port = String(v); }
    get host() { return this._hostname + (this._port ? ":" + this._port : ""); }
    set host(v) { const [h, p] = String(v).split(":"); this._hostname = h; this._port = p || ""; }
    get origin() { return /^(https?|wss?):$/.test(this._protocol) ? this._protocol + "//" + this.host : "null"; }
    get pathname() { return this._pathname; }
    set pathname(v) { v = String(v); this._pathname = v.startsWith("/") ? v : "/" + v; }
    get search() { return this._search; }
    set search(v) { v = String(v); this._search = v && v !== "?" ? (v.startsWith("?") ? v : "?" + v) : ""; this._params = null; }
    get hash() { return this._hash; }
    set hash(v) { v = String(v); this._hash = v && v !== "#" ? (v.startsWith("#") ? v : "#" + v) : ""; }
    get searchParams() {
      if (!this._params) { this._params = new URLSearchParams(this._search); this._params._url = this; }
      return this._params;
    }
    get href() {
      const auth = this.username ? this.username + (this.password ? ":" + this.password : "") + "@" : "";
      const slashes = this._hostname || /^(https?|wss?|file|ftp):$/.test(this._protocol) ? "//" : "";
      return this._protocol + slashes + auth + this.host + this._pathname + this._search + this._hash;
    }
    set href(v) { Object.assign(this, new URL(v)); }
    toString() { return this.href; }
    toJSON() { return this.href; }
    static canParse(u, b) { try { new URL(u, b); return true; } catch { return false; } }
    static parse(u, b) { try { return new URL(u, b); } catch { return null; } }
    static createObjectURL(blob) { const id = "blob:" + g.location.origin + "/" + (blobSeq++).toString(16); blobs.set(id, blob); return id; }
    static revokeObjectURL(id) { blobs.delete(id); }
  }
  rt.blobs = blobs;
  Object.assign(g, { URL, URLSearchParams, webkitURL: URL });

  // ---------------------------------------------------------------- crypto
  function randomBytes(arr) {
    arr.set(new Uint8Array(N.randomBytes(arr.length)));
    return arr;
  }
  g.crypto = {
    getRandomValues(a) {
      const u8 = new Uint8Array(a.buffer, a.byteOffset, a.byteLength);
      randomBytes(u8);
      return a;
    },
    randomUUID() {
      const b = randomBytes(new Uint8Array(16));
      b[6] = (b[6] & 0x0f) | 0x40;
      b[8] = (b[8] & 0x3f) | 0x80;
      const h = [...b].map((x) => x.toString(16).padStart(2, "0")).join("");
      return h.slice(0, 8) + "-" + h.slice(8, 12) + "-" + h.slice(12, 16) + "-" + h.slice(16, 20) + "-" + h.slice(20);
    },
    subtle: undefined,
  };

  if (typeof g.structuredClone !== "function") {
    g.structuredClone = function clone(v, seen = new Map()) {
      if (v === null || typeof v !== "object") return v;
      if (seen.has(v)) return seen.get(v);
      if (v instanceof Date) return new Date(v.getTime());
      if (v instanceof RegExp) return new RegExp(v.source, v.flags);
      if (ArrayBuffer.isView(v)) return v.slice();
      if (v instanceof ArrayBuffer) return v.slice(0);
      if (v instanceof Map) { const m = new Map(); seen.set(v, m); for (const [k, x] of v) m.set(clone(k, seen), clone(x, seen)); return m; }
      if (v instanceof Set) { const s = new Set(); seen.set(v, s); for (const x of v) s.add(clone(x, seen)); return s; }
      const out = Array.isArray(v) ? [] : {};
      seen.set(v, out);
      for (const k of Object.keys(v)) out[k] = clone(v[k], seen);
      return out;
    };
  }

  // ---------------------------------------------------------------- Intl (minimal, English-centric)
  if (typeof g.Intl === "undefined") {
    const group = (s) => s.replace(/\B(?=(\d{3})+(?!\d))/g, ",");
    class NumberFormat {
      constructor(locale, opts = {}) { this.opts = opts; this.locale = Array.isArray(locale) ? locale[0] : locale || "en-US"; }
      format(n) {
        n = Number(n);
        if (!isFinite(n)) return String(n);
        const o = this.opts;
        let s;
        if (o.maximumFractionDigits !== undefined || o.minimumFractionDigits !== undefined) {
          const max = o.maximumFractionDigits ?? Math.max(o.minimumFractionDigits || 0, 3);
          s = n.toFixed(max);
          if ((o.minimumFractionDigits ?? 0) < max) s = s.replace(/(\.\d*?)0+$/, "$1").replace(/\.$/, "");
        } else {
          s = String(Math.round(n * 1000) / 1000);
        }
        const neg = s.startsWith("-");
        if (neg) s = s.slice(1);
        const [i, f] = s.split(".");
        let out = (o.useGrouping === false ? i : group(i)) + (f ? "." + f : "");
        if (o.style === "percent") out = group(String(Math.round(n * 100))) + "%";
        if (o.style === "currency") out = (o.currency === "USD" ? "$" : (o.currency || "") + " ") + out;
        return (neg ? "-" : "") + out;
      }
      formatToParts(n) { return [{ type: "integer", value: this.format(n) }]; }
      resolvedOptions() { return { locale: this.locale, ...this.opts }; }
      static supportedLocalesOf(l) { return Array.isArray(l) ? l : [l]; }
    }
    class PluralRules {
      constructor(locale, opts = {}) { this.type = opts.type || "cardinal"; this.locale = Array.isArray(locale) ? locale[0] : locale || "en"; }
      select(n) {
        n = Math.abs(Number(n));
        if (this.type === "ordinal") {
          const t = n % 10, h = n % 100;
          if (t === 1 && h !== 11) return "one";
          if (t === 2 && h !== 12) return "two";
          if (t === 3 && h !== 13) return "few";
          return "other";
        }
        return n === 1 ? "one" : "other";
      }
      resolvedOptions() {
        return { locale: this.locale, type: this.type,
          pluralCategories: this.type === "ordinal" ? ["one", "two", "few", "other"] : ["one", "other"] };
      }
      static supportedLocalesOf(l) { return Array.isArray(l) ? l : [l]; }
    }
    class DateTimeFormat {
      constructor(locale, opts = {}) { this.opts = opts; this.locale = Array.isArray(locale) ? locale[0] : locale || "en-US"; }
      format(d = new Date()) {
        d = new Date(d);
        const p = (x) => String(x).padStart(2, "0");
        return `${d.getMonth() + 1}/${d.getDate()}/${d.getFullYear()}` +
          (this.opts.hour ? `, ${p(d.getHours())}:${p(d.getMinutes())}` : "");
      }
      formatToParts(d) { return [{ type: "literal", value: this.format(d) }]; }
      resolvedOptions() { return { locale: this.locale, timeZone: "UTC", calendar: "gregory", numberingSystem: "latn", ...this.opts }; }
      static supportedLocalesOf(l) { return Array.isArray(l) ? l : [l]; }
    }
    class Collator {
      constructor(locale, opts = {}) { this.opts = opts; }
      compare(a, b) { a = String(a); b = String(b); if (this.opts.sensitivity === "base") { a = a.toLowerCase(); b = b.toLowerCase(); } return a < b ? -1 : a > b ? 1 : 0; }
      resolvedOptions() { return { locale: "en", ...this.opts }; }
    }
    class RelativeTimeFormat {
      format(v, unit) { unit = String(unit).replace(/s$/, ""); const n = Math.abs(v); const u = n === 1 ? unit : unit + "s"; return v < 0 ? `${n} ${u} ago` : `in ${n} ${u}`; }
    }
    class ListFormat { constructor(l, o = {}) { this.o = o; } format(list) { list = [...list]; if (list.length < 2) return list.join(""); return list.slice(0, -1).join(", ") + (this.o.type === "disjunction" ? " or " : " and ") + list[list.length - 1]; } }
    class Segmenter { segment(s) { return [...String(s)].map((c, i) => ({ segment: c, index: i, input: s })); } }
    class Locale { constructor(tag) { this.baseName = String(tag); const [l, r] = this.baseName.split("-"); this.language = l; this.region = r; } toString() { return this.baseName; } }
    g.Intl = { NumberFormat, PluralRules, DateTimeFormat, Collator, RelativeTimeFormat, ListFormat, Segmenter, Locale,
      getCanonicalLocales: (l) => (Array.isArray(l) ? l : l ? [l] : []), supportedValuesOf: () => [] };
    const nf = new NumberFormat("en-US");
    Number.prototype.toLocaleString = function (locale, opts) { return opts ? new NumberFormat(locale, opts).format(this) : nf.format(this); };
  }
})(globalThis);
