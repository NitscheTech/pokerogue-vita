// SPDX-License-Identifier: AGPL-3.0-only
// Entry point: install the browser shim, then load the live page like a browser would.
//   1. fetch index.html, parse it into document
//   2. register @font-face rules from <style> blocks with document.fonts
//   3. run inline classic scripts, fire DOMContentLoaded
//   4. import the module entry script(s); fire window "load"
(function (g) {
  "use strict";
  const N = g.__native;
  for (const f of ["core.js", "i18n_cache.js", "dom.js", "canvas2d.js", "webgl.js", "net.js", "storage.js", "compat.js", "input.js", "modal_nav.js", "audio.js", "savecrypt.js", "sprite_gc.js"]) {
    N.loadScript(f);
  }
  const rt = g.__rt, doc = g.document;
  rt.onPhaserLoaded = rt.onPhaserLoaded || []; // shim code that needs Phaser registers here

  // Debugging aid (debug builds): <data>/debug.js, if present, runs before the game loads (hooks).
  // g.__shaderHook(source), if a debug script defines it, can rewrite shader sources.
  // Where the game is, for reading logs (only with a log): a line when the wave changes, and the
  // wave on every [perf] line. Read-only; the game's shapes may change, so any error just stops it.
  if (N.logging && N.setPerfTag) {
    let lastPoll = 0, lastWave = -1;
    const poll = () => {
      const now = N.now();
      if (now - lastPoll < 500) return;
      lastPoll = now;
      const game = rt.renderer && rt.renderer.game, s = game && game.scene.getScene("battle");
      const b = s && s.currentBattle;
      const wave = b ? b.waveIndex | 0 : 0;
      if (wave === lastWave) return;
      lastWave = wave;
      N.setPerfTag(wave ? "wave " + wave : "");
      if (!wave) return;
      const bg = s.arenaBg && s.arenaBg.texture && s.arenaBg.texture.key;
      const party = s.getPlayerParty ? s.getPlayerParty().length : "?", items = s.modifiers ? s.modifiers.length : "?";
      N.log("[game] wave " + wave + ": " + (bg ? String(bg).replace(/_bg$/, "") : "?") + ", " + (b.trainer ? "trainer" : "wild") +
        (b.double ? ", double" : "") + " | party " + party + ", items " + items);
    };
    const hook = () => {
      try { poll(); } catch (e) { rt.frameHooks.splice(rt.frameHooks.indexOf(hook), 1); N.log("[game] wave lines stopped: " + e); }
    };
    rt.frameHooks.push(hook);
  }

  // The game's "Gamepad Support" setting, switched off, makes its input controller ignore every
  // button, and nothing else reaches the game here (js/storage.js keepGamepad has the story). The
  // setting is stored as on; this puts the running game's switch back, checked twice a second, by
  // the scene's inputController.gamepadSupport / setGamepadSupport. Any error stops it.
  {
    let n = 0;
    const guard = () => {
      if (++n % 30 || rt.keepGamepadSupport === false) return;
      const game = rt.renderer && rt.renderer.game, s = game && game.scene.getScene("battle");
      const ic = s && s.inputController;
      if (ic && ic.gamepadSupport === false && typeof ic.setGamepadSupport === "function") {
        ic.setGamepadSupport(true);
        N.log("[input] the game's Gamepad Support was switched off: back on");
      }
    };
    const hook = () => {
      try { guard(); } catch (e) { rt.frameHooks.splice(rt.frameHooks.indexOf(hook), 1); N.log("[input] Gamepad Support guard stopped: " + e); }
    };
    rt.frameHooks.push(hook);
  }

  // The game's start, covered (main.c host_boot_cover): from the frame its loading scene exists to
  // its first phase (the login or title screen), the runtime's loading screen stays up, with how
  // far the game's own loader is. Without it the console showed black, "Loading", black, "Loading"
  // for most of a minute (fork log of 2026-12-21). Read-only for the game; only a game with a
  // "loading" scene gets it; off after 5 minutes whatever happens, and by `__rt.bootCover = false`.
  if (N.bootCover) {
    let on = false, t0 = 0, shown = "";
    const stop = () => { rt.frameHooks.splice(rt.frameHooks.indexOf(hook), 1); if (on) N.bootCover(null); on = false; };
    const cover = () => {
      const game = rt.renderer && rt.renderer.game, scenes = game && game.scene;
      if (!scenes || typeof scenes.getScene !== "function") return;
      const battle = scenes.getScene("battle"), loading = scenes.getScene("loading");
      const pm = battle && battle.phaseManager;
      const ph = pm ? (typeof pm.getCurrentPhase === "function" ? pm.getCurrentPhase() : pm.currentPhase) : null;
      if (ph || rt.bootCover === false || (on && N.now() - t0 > 300000)) return stop();
      if (!loading && !on) return;
      if (!on) on = true, t0 = N.now();
      const load = loading && loading.load;
      const pct = load && load.totalToLoad > 0 && typeof load.progress === "number" && load.progress < 1 ? Math.floor(load.progress * 100) : -1;
      const text = "Starting PokeRogue\n\n" + (pct >= 0 ? "Game data " + pct + "%" : "Preparing the game");
      if (text !== shown) N.bootCover(shown = text);
    };
    const hook = () => {
      try { cover(); } catch (e) { N.log("[busy] start cover stopped: " + e); stop(); }
    };
    rt.frameHooks.push(hook);
  }

  // What the game waits in (only with a log): a line for each of the game's phases that lasted a
  // second or more, with its frames. Long frames have their own lines ([perf] slow frame, [stuck]);
  // this tells a wait at a good frame rate (a request, a load, a tween), which they don't show
  // (the fork's log of 2026-12-19: ~10 s between the reward shop and the next wave, no long frame).
  // Read-only, by PhaseManager's getCurrentPhase / currentPhase and a phase's phaseName; any error
  // stops it.
  if (N.logging) {
    let phase = null, since = 0, frames = 0;
    const nameOf = (ph) => String(ph.phaseName || (ph.constructor && ph.constructor.name) || "?");
    const watch = () => {
      const game = rt.renderer && rt.renderer.game, s = game && game.scene.getScene("battle");
      const pm = s && s.phaseManager;
      const ph = pm ? (typeof pm.getCurrentPhase === "function" ? pm.getCurrentPhase() : pm.currentPhase) || null : null;
      frames++;
      if (ph === phase) return;
      const now = N.now();
      if (phase && now - since >= 1000) {
        N.log("[phase] " + nameOf(phase) + ": " + ((now - since) / 1000).toFixed(1) + " s, " + frames + " frames" +
          (ph ? ", then " + nameOf(ph) : ""));
      }
      phase = ph, since = now, frames = 0;
    };
    const hook = () => {
      try { watch(); } catch (e) { rt.frameHooks.splice(rt.frameHooks.indexOf(hook), 1); N.log("[phase] lines stopped: " + e); }
    };
    rt.frameHooks.push(hook);
  }

  const debugScript = N.debug && N.readFile("debug.js");
  if (debugScript) {
    N.log("[debug] running debug.js from the data folder");
    try { (0, eval)(debugScript); } catch (e) { N.log("[debug] debug.js failed: " + e + "\n" + (e && e.stack)); }
  }

  // Runtime adjustments to Phaser, applied the moment the game's bundle assigns window.Phaser
  // (before any Phaser.Game exists):
  //  - pre-FX off: Phaser otherwise allocates 99 square render targets plus 3 full-screen ones up
  //    front (~180 MB of GPU memory at 1920x1080) for per-object effects PokeRogue never uses.
  //  - tweens with an onUpdate callback advance in steps of ~17 ms on slow frames (see below).
  //  - native render fast paths (js/fastpath.js); PKR_FASTPATH=0 in localStorage turns them off.
  let phaserValue;
  function onPhaser(P) {
    if (!P || !P.Renderer || !P.Renderer.WebGL || rt.phaserPatched) return;
    rt.phaserPatched = true;
    rt.compat.ok("all drawing speed-ups");
    // Phaser 4 (the game since 2026-12; exposed by src/gamefix.c's "Phaser reachable as
    // window.Phaser"): the renderer is found through Game.boot, and only what doesn't depend on
    // Phaser 3.90's internals runs (input hooks, lazy UI, the stat-sprite cleanup); the pipeline,
    // tween and timer patches and the native fast paths were written and checked for 3.90.
    rt.phaserMajor = parseInt(String(P.VERSION || "3"), 10) || 3;
    if (rt.phaserMajor >= 4) return onPhaser4(P);
    const PM = P.Renderer.WebGL.PipelineManager.prototype;
    const boot = PM.boot;
    PM.boot = function () {
      if (this.game && this.game.config) this.game.config.disablePreFX = true;
      return boot.apply(this, arguments);
    };
    // The renderer, so the host can tell it when GL state changed behind its back (debug line).
    const WR = P.Renderer.WebGL.WebGLRenderer.prototype, init = WR.init;
    WR.init = function () {
      rt.renderer = this;
      const r = init.apply(this, arguments);
      N.log("[phaser] renderer: " + this.maxTextures + " texture units per batch");
      return r;
    };
    // Game code written for 60 fps sometimes acts at most once per tween update: the shop reveals
    // one item per onUpdate of a 1250 ms counter (divided by the game speed), so at Vita frame
    // rates the last items never appeared. On frames longer than 25 ms, tweens with an onUpdate
    // callback take extra steps of the frame's time split up (at most 8); the others advance once
    // by the whole frame as before. Phaser 3.90's TweenManager.step otherwise.
    const TM = P.Tweens && P.Tweens.TweenManager && P.Tweens.TweenManager.prototype;
    if (TM && typeof TM.step === "function" && typeof TM.getDelta === "function" && g.localStorage.getItem("PKR_TWEEN_STEPS") !== "0") {
      const hasUpdateCb = (t) => !!(t.callbacks && t.callbacks.onUpdate);
      TM.step = function tweenStep(tick) {
        const e = this.getDelta(tick === true);
        if (e <= 0) return;
        this.processing = true;
        const list = this.tweens, done = [];
        const n = e > 25 ? Math.min(Math.ceil(e / 16.7), 8) : 1, sub = e / n;
        let finished = null;
        for (let k = 0; k < n - 1; k++) {
          for (let i = 0; i < list.length; i++) {
            const t = list[i];
            if (!hasUpdateCb(t) || (finished && finished.has(t))) continue;
            if (t.update(sub)) { (finished || (finished = new Set())).add(t); done.push(t); }
          }
        }
        for (let i = 0; i < list.length; i++) {
          const t = list[i];
          if (finished && finished.has(t)) continue;
          if (t.update(n > 1 && hasUpdateCb(t) ? sub : e)) done.push(t);
        }
        for (let i = 0; i < done.length && list.length; i++) {
          const t = done[i], j = list.indexOf(t);
          if (j > -1 && (t.isPendingRemove() || t.isDestroyed())) { list.splice(j, 1); t.destroy(); }
        }
        this.processing = false;
      };
    }
    // Phaser 3.90's TimerEvent.destroy() only clears the callback: the event stays in its Clock's
    // list, and with nothing left to dispatch it never completes, so the Clock steps it every frame
    // for the rest of the session. PokeRogue destroys timers that way (the play time timer at every
    // battle load, a fainting Pokémon's cry animation, ...): in log145 the Clock's update was 1.5%
    // of a battle frame's JS early on and 11.7% after 25 minutes. A destroyed event is now taken out
    // of its Clock's list (what Clock.removeEvent does) at the Clock's next preUpdate. Destroyed, it
    // has no callback, so the game sees no difference; re-adding it (addEvent with the event itself,
    // or reset) makes it live again. PKR_TIMER_CLEANUP=0 in localStorage turns this off.
    const TE = P.Time && P.Time.TimerEvent, CK = P.Time && P.Time.Clock && P.Time.Clock.prototype;
    if (TE && CK && typeof CK.preUpdate === "function" && g.localStorage.getItem("PKR_TIMER_CLEANUP") !== "0") {
      const TEP = TE.prototype, destroy = TEP.destroy, reset = TEP.reset, addEvent = CK.addEvent, preUpdate = CK.preUpdate;
      let destroyed = 0;
      TEP.destroy = function () { this._pkrDead = true; destroyed++; return destroy.apply(this, arguments); };
      TEP.reset = function () { this._pkrDead = false; return reset.apply(this, arguments); };
      CK.addEvent = function (config) { if (config instanceof TE) config._pkrDead = false; return addEvent.apply(this, arguments); };
      CK.preUpdate = function () {
        const r = preUpdate.apply(this, arguments);
        if (this._pkrSeen !== destroyed) {
          this._pkrSeen = destroyed;
          const a = this._active;
          for (let i = a.length - 1; i >= 0; i--) if (a[i]._pkrDead) a.splice(i, 1);
        }
        return r;
      };
      rt.timerSwap = { destroy, preUpdate }; // tests/phaser
    }
    // The game's stat-change animation (playStatChangeAnimation) adds a TileSprite of its full size
    // (936x1896 at the Vita's scale), fades it out and never destroys it: each one keeps a texture
    // and the CanvasTexture's pixel copy (7 MB each) for the rest of the session, and a long one ran
    // out of memory (log79: a stat change failed in getImageData and the battle stopped). Every few
    // seconds, such a sprite that has faded to alpha 0 with no tween left on it is destroyed, as the
    // game's own code would have done. PKR_STAT_SPRITE_CLEANUP=0 in localStorage turns this off.
    statSpriteCleanup(P);
    for (const f of rt.onPhaserLoaded) f(P);
    N.loadScript("fastpath.js");
    N.loadScript("lazy_ui.js");
    const on = g.localStorage.getItem("PKR_FASTPATH") !== "0";
    rt.fastpath.set(on);
    N.log("[phaser] patched: pre-FX disabled, fast path " + (on ? "enabled" : "disabled"));
  }
  // The game's own shader programs made when the game adds their render nodes, not at their first
  // draw. Phaser 3 made every pipeline's program at start, during the loading screen, which is when
  // src/gl.c builds a program's variant copies ahead of use (the "Precompile shaders" setting).
  // Phaser 4 makes a program at its first draw: the Pokémon sprite shader's in a battle's first
  // frame, which then built its copies there, with no loading notice: ~0.1 s from vitaGL's cache on
  // the card, 5.8 s when the card was busy (log322, a black screen after Continue). Made here, its
  // copies are built behind the loading screen and on the title screen. The program is the one the
  // first draw would have made (the same configuration; Phaser keeps it by that), and making it
  // only creates GL objects through Phaser's own wrappers. Nodes of Phaser's own are left alone.
  function programsAhead(game, P) {
    const RN = P.Renderer && P.Renderer.WebGL && P.Renderer.WebGL.RenderNodes, ours = new Set(), done = new Set();
    if (RN) for (const k in RN) if (typeof RN[k] === "function") ours.add(RN[k]);
    const mgrOf = () => game.renderer && game.renderer.renderNodes;
    // Runs before frames only while there is something to do: from the start, and again when a node
    // is added (it looked through the nodes before every frame for 10 minutes until 1.4.2: ~2% of a
    // battle frame's JS on the console).
    let learned = null, listening = false; // (learned: once the renderer has its render nodes)
    const listen = (on) => {
      if (on === listening) return;
      listening = on;
      if (on) game.events.on("prerender", check); else game.events.off("prerender", check);
    };
    const check = () => {
      const mgr = mgrOf(), nodes = mgr && mgr._nodes;
      if (!nodes) return;
      if (!learned) {
        learned = programsLearned(game, P, ours);
        const add = mgr.addNode;
        if (typeof add === "function") mgr.addNode = function () {
          const r = add.apply(this, arguments);
          learned.nodeAdded();
          listen(true);
          return r;
        };
      }
      for (const name in nodes) {
        const n = nodes[name], pm = n && n.programManager;
        if (!pm || done.has(n) || ours.has(n.constructor) || typeof pm.getCurrentProgramSuite !== "function") continue;
        done.add(n);
        if (pm.programs && Object.keys(pm.programs).length) continue; // drawn already
        const t0 = Date.now();
        try {
          pm.getCurrentProgramSuite();
          N.log("[phaser] " + name + ": shader program made ahead of its first draw (" + (Date.now() - t0) + " ms)");
        } catch (e) {
          N.log("[phaser] " + name + ": shader program not made ahead (" + e + ")");
        }
      }
      if (!learned.step()) listen(false);
    };
    rt.programsAheadListening = () => listening; // (tests/phaser4)
    listen(true);
  }
  // Phaser's own programs, and the game's in other configurations, made ahead too. Phaser builds a
  // program the first time a node draws with a configuration it hasn't drawn with: a shape with a
  // gradient, a stencil's alpha discard, a texture count. Building one stalls that frame on the
  // console: 3.4 s in battle for a shape program before vitaGL's cache had it (log338), 20-50 ms
  // from the cache. Each program Phaser builds is remembered in
  // <data>/shader-programs.json (its node, the shader additions switched on, the features), and
  // from the next start they are built while the game loads, one per frame, so a draw finds them.
  // The additions are taken from the node as it is, by name, so a Phaser or game update that changes
  // a shader's source builds the new one; an addition the node doesn't have (a variant made by a
  // render node, such as a texture count) is built from the source kept in the file. Only programs
  // the game drew with: one that doesn't build throws in Phaser and isn't remembered. (Making the
  // gradient shape's at every start crashed 1.3.1 on the console: it doesn't compile there, and
  // vitaGL's shader cache then crashed; patches/vitagl-0004.) Only programs: the node's own record
  // of them (with their vertex arrays) is still made at its draw, which is cheap.
  function programsLearned(game, P, phaserNodes) {
    const FILE = "shader-programs.json", MAX = 64;
    const r = game.renderer, mgr = r.renderNodes, factory = r.shaderProgramFactory;
    const none = { step() { return false; }, nodeAdded() {} };
    if (!mgr || !factory || typeof factory.createShaderProgram !== "function" || typeof factory.getShaderProgram !== "function") return none;
    let list = [];
    try {
      const v = JSON.parse(N.readFile(FILE) || "null");
      if (v && Array.isArray(v.programs)) list = v.programs.filter((e) => e && typeof e.node === "string" && Array.isArray(e.adds));
    } catch (e) { N.log("[phaser] " + FILE + " unreadable, starting a new one: " + e); }
    const idOf = (e) => e.node + "|" + e.base + "|" + e.adds.map((a) => a.name).join(",") + "|" + e.features.join(",");
    const known = new Set(list.map(idOf));
    const queue = list.slice();
    let replaying = false, made = 0, madeMs = 0, saving = false;
    rt.shaderProgramsAhead = { remembered: list.length, made: () => made }; // (tests/phaser4)
    const save = () => {
      if (saving) return;
      saving = true;
      // (written after the frame, by the file thread)
      Promise.resolve().then(() => {
        saving = false;
        while (list.length > MAX) known.delete(idOf(list.shift()));
        (N.writeFileLater || N.writeFile)(FILE, JSON.stringify({ phaser: P.VERSION, programs: list }));
      });
    };
    const nodeOf = (base) => {
      for (const name in mgr._nodes) {
        const pm = mgr._nodes[name] && mgr._nodes[name].programManager;
        if (pm && pm.currentConfig && pm.currentConfig.base === base) return name;
      }
      return null;
    };
    const create = factory.createShaderProgram;
    factory.createShaderProgram = function (name, base, additions, features) {
      const t0 = Date.now(), program = create.apply(this, arguments);
      if (!replaying) {
        try {
          const node = nodeOf(base);
          const e = node && {
            node, base: base.name,
            adds: (additions || []).filter((a) => !a.disable).map((a) => ({ name: a.name, additions: a.additions })),
            features: (features || []).slice().sort(),
          };
          const fresh = !!e && !known.has(idOf(e));
          if (fresh) known.add(idOf(e)), list.push(e), save();
          N.log("[phaser] shader program " + name + " built at its first draw (" + (Date.now() - t0) + " ms)" +
            (fresh ? "; made ahead from the next start" : e ? "" : "; not remembered (no render node has its shader)"));
        } catch (err) { N.log("[phaser] shader program " + name + " not remembered: " + err); }
      }
      return program;
    };
    // One a frame, once its node exists (Phaser's own nodes are made for it, as their first use would).
    // Returns whether to go on at the next frame: not once every entry left waits for a node of the
    // game's that isn't there yet.
    let waited = 0;
    const step = () => {
      if (!queue.length) return false;
      const e = queue[0];
      let n = mgr._nodes[e.node];
      if (!n) {
        const ctor = mgr._nodeConstructors && mgr._nodeConstructors[e.node];
        if (!ctor || !phaserNodes.has(ctor)) { queue.push(queue.shift()); return ++waited < queue.length; }
        n = mgr.getNode(e.node);
      }
      waited = 0;
      queue.shift();
      build(n, e);
      if (!queue.length && made) N.log("[phaser] " + made + " shader programs made ahead of their first draw (" + madeMs + " ms)");
      return queue.length > 0;
    };
    const build = (n, e) => {
      const cfg = n && n.programManager && n.programManager.currentConfig;
      if (!cfg || (e.base && cfg.base.name !== e.base)) return;
      const cur = new Map(cfg.additions.map((a) => [a.name, a]));
      const adds = e.adds.map((a) => ({ name: a.name, additions: (cur.get(a.name) || a).additions, disable: false }));
      const features = (e.features || cfg.features).slice();
      if (factory.programs[factory.getKey(cfg.base, adds, features.slice())]) return;
      const t0 = Date.now();
      replaying = true;
      try {
        factory.getShaderProgram(cfg.base, adds, features);
        made++;
        madeMs += Date.now() - t0;
      } catch (err) {
        N.log("[phaser] shader program for " + e.node + " not made ahead (" + err + ")");
      } finally { replaying = false; }
    };
    return { step, nodeAdded() { waited = 0; } };
  }
  function onPhaser4(P) {
    const GP = P.Game && P.Game.prototype, gboot = GP && GP.boot;
    if (typeof gboot === "function") {
      GP.boot = function () {
        const r = gboot.apply(this, arguments);
        if (this.renderer) rt.renderer = this.renderer, N.log("[phaser] " + P.VERSION + " renderer: " + (this.renderer.type === 2 ? "WebGL" : this.renderer.type));
        if (this.renderer && this.renderer.gl && N.precompile) programsAhead(this, P);
        return r;
      };
    }
    statSpriteCleanup(P);
    viewReport();
    for (const f of rt.onPhaserLoaded) f(P);
    // An error in one of them (a Phaser with other classes) must not stop the game from loading.
    for (const [f, what] of [["lazy_ui.js", "menus built on first use"], ["fastpath4.js", "all drawing speed-ups"]]) {
      try { N.loadScript(f); } catch (e) {
        N.log("[phaser] " + f + " failed: " + e + "\n" + (e && e.stack));
        rt.compat.add(what, f + " failed: " + e);
      }
    }
    const on = g.localStorage.getItem("PKR_FASTPATH") !== "0";
    if (rt.fastpath4) rt.fastpath4.set(on);
    N.log("[phaser] " + P.VERSION + ": Phaser 4 fast paths " + (on ? "enabled" : "disabled") + "; Phaser 3.90's patches are off");
  }
  // Phaser 4's view of the screen, twice, for the console's log (1.1.9: the battle drawn at twice
  // its size on the Vita, right on the desktop): sizes, cameras, its viewport and projection.
  function viewReport() {
    let frames = 0;
    const hook = () => {
      const r = rt.renderer, game = r && r.game;
      if (!game || (++frames !== 300 && frames !== 3000)) return; // frames since the game's renderer started
      try {
        const c = r.gl && r.gl.canvas, st = r.glWrapper && r.glWrapper.state, out = [];
        out.push("canvas " + (c && c.width + "x" + c.height) + ", renderer " + r.width + "x" + r.height +
          ", scale " + (game.scale && game.scale.width + "x" + game.scale.height) + ", viewport " + (st && st.viewport && st.viewport.join(",")) +
          ", framebuffer " + (st && st.bindings && st.bindings.framebuffer ? "a render target" : "the screen"));
        for (const scene of game.scene.getScenes(true)) {
          const cam = scene.cameras && scene.cameras.main;
          if (cam) out.push(scene.sys.settings.key + ": camera " + [cam.x, cam.y, cam.width, cam.height].join(",") + " zoom " + cam.zoom +
            " scroll " + cam.scrollX + "," + cam.scrollY + (cam.filters && (cam.filters.internal.list.length || cam.filters.external.list.length) ? " filters" : ""));
        }
        const w = (r.glProgramWrappers || []).find((p) => p.glUniforms && p.glUniforms.get && p.glUniforms.get("uProjectionMatrix"));
        const m = w && w.glUniforms.get("uProjectionMatrix").value;
        if (m) out.push("projection " + [m[0], m[5], m[12], m[13]].map((x) => +(+x).toFixed(6)).join(","));
        N.log("[phaser] view at frame " + frames + ": " + out.join(" | "));
      } catch (e) { N.log("[phaser] view: " + e); }
      if (frames >= 3000) rt.frameHooks.splice(rt.frameHooks.indexOf(hook), 1);
    };
    rt.frameHooks.push(hook);
  }
  function statSpriteCleanup(P) {
    const TS = P.GameObjects && P.GameObjects.TileSprite;
    if (TS && g.localStorage.getItem("PKR_STAT_SPRITE_CLEANUP") !== "0") {
      let frames = 0, removed = 0;
      rt.frameHooks.push(() => {
        if (++frames % 120 || !rt.renderer || !rt.renderer.game) return;
        for (const scene of rt.renderer.game.scene.scenes) {
          const list = scene.sys && scene.sys.displayList && scene.sys.displayList.list;
          if (!list) continue;
          for (const o of list.slice()) {
            if (!(o instanceof TS) || o.alpha !== 0 || !o.displayTexture || o.displayTexture.key !== "battle_stats") continue;
            if (scene.tweens && scene.tweens.isTweening(o)) continue;
            o.destroy();
            if (++removed <= 5 || removed % 20 === 0) N.log("[phaser] removed a finished stat-change sprite (" + removed + " so far)");
          }
        }
      });
    }
  }
  // Phaser caches GL state (bound program, textures, buffers, blending). Around native drawing over
  // its frame, flush and suspend it, then have it set everything up again.
  rt.beforeExternalGL = () => { const r = rt.renderer; if (r && r.pipelines) r.pipelines.clear(); };
  rt.afterExternalGL = () => { const r = rt.renderer; if (r && r.pipelines) r.pipelines.rebind(); };
  Object.defineProperty(g, "Phaser", {
    configurable: true,
    enumerable: true,
    get() { return phaserValue; },
    set(v) { phaserValue = v; onPhaser(v); },
  });

  function fontFacesFromCSS(css) {
    const out = [];
    for (const m of css.matchAll(/@font-face\s*{([^}]*)}/g)) {
      const body = m[1];
      const fam = /font-family\s*:\s*['"]?([^'";]+)['"]?/.exec(body);
      const src = /src\s*:\s*(url\([^)]*\))/.exec(body);
      if (!fam || !src) continue;
      const weight = (/font-weight\s*:\s*([^;]+)/.exec(body) || [])[1];
      const style = (/font-style\s*:\s*([^;]+)/.exec(body) || [])[1];
      out.push(new FontFace(fam[1].trim(), src[1], { weight: weight && weight.trim(), style: style && style.trim() }));
    }
    return out;
  }

  async function boot() {
    const t0 = N.now();
    const res = await g.fetch(g.location.href, { cache: "no-store" });
    if (!res.ok) throw new Error("page fetch failed: HTTP " + res.status);
    const html = await res.text();
    N.log("[boot] fetched page (" + html.length + " bytes) in " + (N.now() - t0).toFixed(0) + " ms");

    // Parse into a scratch root, then move <head>/<body> content into the real document.
    const scratch = new DocumentFragment();
    rt.parseInto(scratch, html, true);
    const find = (tag) => scratch.querySelector(tag);
    const head = find("head"), body = find("body"), htmlEl = find("html");
    if (htmlEl) for (const [k, v] of Object.entries(htmlEl._attrs)) doc.documentElement.setAttribute(k, v);
    if (head) for (const n of head.childNodes.slice()) doc.head.appendChild(n);
    if (body) for (const n of body.childNodes.slice()) doc.body.appendChild(n);
    if (body) for (const [k, v] of Object.entries(body._attrs)) doc.body.setAttribute(k, v);
    const title = doc.querySelector("title");
    if (title) doc.title = title.textContent;

    for (const style of doc.querySelectorAll("style")) {
      for (const face of fontFacesFromCSS(style.textContent)) doc.fonts.add(face);
    }

    doc.readyState = "interactive";
    const scripts = doc.querySelectorAll("script");
    for (const s of scripts) {
      const type = (s.getAttribute("type") || "").toLowerCase();
      if (type === "module") continue;
      if (type && type !== "text/javascript" && type !== "application/javascript") continue;
      if (s.getAttribute("src")) { N.log("[boot] external classic script skipped: " + s.getAttribute("src")); continue; }
      try { (0, eval)(s.textContent); } catch (e) { N.log("[boot] inline script failed: " + e); }
    }
    doc.dispatchEvent(new Event("DOMContentLoaded", { bubbles: true }));

    // Module scripts present in the HTML; scripts added later by JS run via HTMLScriptElement.
    for (const s of scripts) {
      if ((s.getAttribute("type") || "").toLowerCase() === "module" && s.getAttribute("src")) {
        s._parsed = false;
        s._connected();
      }
    }
    g.setTimeout(() => {
      doc.readyState = "complete";
      g.dispatchEvent(new Event("load"));
      N.log("[boot] load event after " + (N.now() - t0).toFixed(0) + " ms");
    }, 0);
  }

  boot().catch((e) => {
    N.log("[boot] failed: " + e + "\n" + (e && e.stack || ""));
    const net = /fetch|resolve|connect|SSL|timed? ?out/i.test(String(e));
    // No network (Wi-Fi off, or not connected yet after waking the console): a choice instead of a
    // message that could only be left by quitting. Either way the app restarts (main.c relaunch):
    // straight back here, or to the start screen, where the offline game is.
    if (net && N.choose && N.choicePoll && N.relaunch && rt.frameHooks) {
      N.showMessage(null); // the "Connecting to ..." screen is drawn instead of dialogs while it is set
      N.choose("No connection to PokeRogue (" + String(e).replace(/^TypeError: (Failed to fetch: )?/, "") + "). " +
        "Check that Wi-Fi is on and connected (Settings > Network), then try again.",
        "Try again\nBack to the start screen");
      const hook = () => {
        const r = N.choicePoll();
        if (r < 0) return;
        rt.frameHooks.splice(rt.frameHooks.indexOf(hook), 1);
        N.relaunch(r !== 0);
      };
      rt.frameHooks.push(hook);
      return;
    }
    N.showMessage("PokeRogue could not start\n\n" + String(e).replace(/^TypeError: /, "") + "\n\n" +
      (net ? "Check that Wi-Fi is connected, then restart the app.\n\n" : "") +
      "Log: ux0:data/pokerogue/log.txt\nPress START + SELECT to quit.");
  });
})(globalThis);
