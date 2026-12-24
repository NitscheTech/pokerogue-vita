// SPDX-License-Identifier: AGPL-3.0-only
// Faster rendering paths for Phaser 4 under QuickJS (written against 4.2.1, the game's since 2026-12;
// ported to 4.3.0, the game's since 2026-12-19: 1.2.6).
// Each replaces a Phaser function with one that makes the same GL calls with the same data
// (tests/phaser4 records the GL calls with each on and off and compares them), and is installed only
// while Phaser's function still has the code it was written against: the property names it uses, in
// order, which the game's bundler keeps (its minifier renames only local names). A Phaser update
// that changes one of them leaves Phaser's own function in place and logs which one changed.
//
// 1. WebGLProgramWrapper.bind: the uniform requests compared and sent in C (src/fastpath4.c). Every
//    draw sets each of its shader's uniforms again (PokeRogue's sprite shaders have ~20, palettes of
//    up to 32 colours among them), and Phaser compares them value by value in JS: 15% of a battle
//    frame's JS on the Vita (runtime 1.1.10, log287). ProgramManager.applyUniforms with it.
// 2. Images, sprites, texts, containers and nine-slices in C (see below).
// 3. Batch flushes: the texture count and the program lookup remembered (1.1.13; Phaser 4.3 does it itself).
// 4. The update list: only sprites with a playing animation visited (Phaser 3.90's fast path 3).
// 5. Draws: WebGLRenderer.drawElements (GL state, program, VAO, texture units) in C (1.1.15).
// 6. Texts: drawn and uploaded when rendered, not at each change (Phaser 3.90's fast path 4, 1.1.22).
// 7. Animation removal listeners: a sprite's AnimationState in a set, not the manager's list (1.1.22;
//    Phaser 4.3 does it itself).
// 8. Object setup: canvas pool, display list and container membership, array removal, text styles (1.1.23).
// 9. Tweens: the common case of Tween.update and TweenData.update in C (Phaser 3.90's fast path 19, 1.2.1).
// 10. Covered objects: what a full-screen menu hides isn't drawn (Phaser 3.90's fast path 20, 1.2.2).
// 11. Trimmed quads: mostly transparent images drawn as their visible part (Phaser 3.90's, 1.2.2).
// 12. EventEmitter.emit in C (Phaser 3.90's fast path 17, 1.2.2).
// 13. The input plugin's object list kept with sets (Phaser 3.90's fast path 21, 1.2.2).
// 14. A new DynamicTexture's first GPU texture deleted when its drawing context's replaces it
//     (Phaser 4.2.1 leaks it: the game's mask filters lost ~2 MB on the console each, 1.2.5; 4.3 deletes it).
//
// 15. Batch flushes of Phaser 4.3 in C: BatchHandlerQuad.run and the functions it calls (1.4.2).
//
// localStorage PKR_FASTPATH=0 turns all of them off (as for Phaser 3), PKR_FP4_<name>=0 one of them.
(function (g) {
  "use strict";
  const P = g.Phaser, N = g.__native, rt = g.__rt;
  if (!P || !P.Renderer || !P.Renderer.WebGL || !N || !rt) return;
  const W = P.Renderer.WebGL;

  // The property names a function's code uses, sorted (minifiers reorder code, e.g. flip an if/else),
  // as a short hash (FNV-1a).
  function shape(f) {
    if (typeof f !== "function") return "none";
    const s = (String(f).match(/\.[A-Za-z_$][\w$]*/g) || []).sort().join("");
    let h = 0x811c9dc5;
    for (let i = 0; i < s.length; i++) h = Math.imul(h ^ s.charCodeAt(i), 16777619);
    return (h >>> 0).toString(16);
  }
  rt.fpShape = shape; // tests and probes

  // What each group is, for js/compat.js's message. One neither offered nor marked as not needed
  // wasn't tried: a class it is for is gone.
  const WHAT = { uniforms: "shader settings", texts: "text drawing", sprites: "sprite drawing", batches: "sprite batches", updates: "animation updates",
    animListeners: "animation events", setup: "creating objects", draws: "draw calls", flushes: "sprite batch drawing", tweens: "movement animations",
    covers: "skipping what a menu hides", emit: "event calls", inputList: "input checks", dynTexture: "leftover textures" };
  const REX = "menu text drawing", settled = new Set();
  const misfit = (name, why) => { settled.add(name); if (rt.compat) rt.compat.add(WHAT[name] || name, "js/fastpath4.js " + name + ": " + why); };
  const notNeeded = (name, why) => { settled.add(name); N.log("[fastpath4] " + name + ": not needed, " + why); };

  const groups = []; // { name, swaps: [[object, key, phaser's, fast]] }
  // checks: [[function, expected shape ("a|b": either, e.g. as published and as the game's bundler
  // folds it), label]]
  function offer(name, checks, swaps) {
    let off = false;
    try { off = g.localStorage.getItem("PKR_FP4_" + name) === "0"; } catch (e) { /* keep */ }
    const changed = checks.filter(([f, want]) => !want.split("|").includes(shape(f)));
    if (changed.length) {
      N.log("[fastpath4] " + name + ": Phaser's code changed (" + changed.map(([f, , l]) => l + " " + shape(f)).join(", ") + "); its own code runs");
      misfit(name, changed.map(([f, , l]) => l + " " + shape(f)).join(", ") + " changed");
      return;
    }
    settled.add(name);
    if (off) { N.log("[fastpath4] " + name + ": off (localStorage)"); return; }
    groups.push({ name, swaps: swaps.map(([o, k, f]) => [o, k, o[k], f]) });
  }

  // 1. Uniforms.
  const WPW = W.Wrappers.WebGLProgramWrapper.prototype, PMP = W.ProgramManager.prototype;
  const MapP = P.Structs.Map.prototype;
  let fastApply = function notInstalled() {}; // (group 15)
  let fastBind = function notInstalled() {}; // group 5 binds programs in C when this is the bind
  if (N.p4BindUniforms) {
    const processRequest = WPW._processUniformRequest, wpwSetUniform = WPW.setUniform;
    const bindJS = WPW.bind, applyJS = PMP.applyUniforms;
    const bind = function bind() {
      if (this._processUniformRequest !== processRequest) return bindJS.call(this);
      this.renderer.glWrapper.updateBindingsProgram(this.glState);
      N.p4BindUniforms(this, this.uniformRequests, this.renderer.gl, this.renderer.shaderSetters.constants);
    };
    const applyUniforms = function applyUniforms(program) {
      const req = program.uniformRequests;
      if (program.setUniform !== wpwSetUniform || !req || req.set !== MapP.set || req.has !== MapP.has) return applyJS.call(this, program);
      req.size = N.p4ApplyUniforms(this.uniforms, req.entries, req.size);
    };
    offer("uniforms", [
      [bindJS, "d1201914", "WebGLProgramWrapper.bind"], [processRequest, "68eee205", "WebGLProgramWrapper._processUniformRequest"],
      [wpwSetUniform, "c10efb3", "WebGLProgramWrapper.setUniform"], [applyJS, "26ac88e8", "ProgramManager.applyUniforms"],
      [MapP.set, "36180364", "Map.set"], [MapP.has, "19b802a2", "Map.has"], [MapP.clear, "fb63b408", "Map.clear"],
    ], [[WPW, "bind", bind], [PMP, "applyUniforms", applyUniforms]]);
    fastBind = bind;
    fastApply = applyUniforms;
  }

  // 2. Images, sprites and texts: SubmitterQuad.run with Phaser's TexturerImage and TransformerImage
  //    (matrices, rounding, tints) and BatchHandlerQuad.batch (the 28 vertex values) in C, ~20 JS
  //    calls per object. Containers (ContainerWebGLRenderer) in C too, passing their alpha and
  //    scroll factor to such children instead of setting them on the child and back (six calls
  //    each), and setting them directly on containers in containers. Nine-slices (the game's
  //    windows) in C too. The game's own submitters and batch handlers are called as Phaser calls them.
  const GO = P.GameObjects, C = GO.Components, RNs = W.RenderNodes;
  const SQ = RNs.SubmitterQuad.prototype, BHQ = RNs.BatchHandlerQuad.prototype, RNP = RNs.RenderNode.prototype;
  const TM = GO.Components.TransformMatrix.prototype, CamP = P.Cameras.Scene2D.Camera.prototype;
  const BaseCamP = P.Cameras.Scene2D.BaseCamera.prototype, GOP = GO.GameObject.prototype;
  const ContainerP = GO.Container.prototype;
  let renderOn = false;

  // 6. Texts (Phaser 3.90's fast path 4, js/fastpath.js; Phaser 4's Text.updateText is the same
  //    code): Phaser measures, wraps, draws and uploads a text's canvas on every change (setText,
  //    setStyle, setPadding...). The game sets its message again for each character it types, and
  //    a timer behind schedule catches up within one frame (Phaser's Clock calls it once per delay
  //    passed), so after one slow frame the next draws and uploads the whole message several times
  //    (log309, 1.1.21: frames of 0.2-0.45 s in setText while messages typed); its screens make
  //    each text ~5 changes in a row (constructor, padding, shadow, line spacing, text). Here a
  //    change only marks the text. It is measured (Phaser's updateText with the canvas's drawing
  //    calls and the upload switched off, so sizes and wrapping are Phaser's) when its size is first
  //    read, and drawn and uploaded once when it is rendered: by its render step here, or by
  //    src/fastpath4.c for a container's child. A destroyed text's texture is kept for a new text
  //    with the same inputs (the screens are built anew each time they open). Installed for good (a
  //    text keeps the render step it was made with); while the fast paths are off a change draws
  //    at once, as Phaser does. PKR_FP4_texts=0 in localStorage leaves Phaser's.
  const TP = GO.Text && GO.Text.prototype, textRenderJS = TP && TP.renderWebGL;
  let textsOn = false;
  let textLazy = function notInstalled() {}, textDraw = function notInstalled() {};
  const textStats = { updates: 0, measures: 0, draws: 0, reused: 0, same: 0, drawnInC: 0 };
  rt.textStats = () => Object.assign({}, textStats);
  let textsOff = false;
  try { textsOff = g.localStorage.getItem("PKR_FASTPATH") === "0"; } catch (e) { /* keep */ }
  const sizeKeys = ["width", "height", "_displayOriginX", "_displayOriginY"];
  const sizeDescs = TP ? sizeKeys.map((k) => Object.getOwnPropertyDescriptor(TP, k)) : [];
  if (TP && !textsOff && !Object.prototype.hasOwnProperty.call(TP, "_pkrLazy") &&
      sizeDescs.every((d) => d && "value" in d && d.writable)) {
    const before = groups.length;
    offer("texts", [
      [TP.updateText, "23ee3ef3|9a48bd90", "Text.updateText"], [TP.renderWebGL, "7f26556a", "TextWebGLRenderer"],
      [TP.preDestroy, "2b4df048", "Text.preDestroy"],
    ], []);
    if (groups.length > before) {
      groups.pop(); // nothing to switch: installed below for good, following the fast paths' switch
      installTexts();
    }
  }
  function installTexts() {
    TP._pkrLazy = true;
    const origUpdateText = TP.updateText, origTextRender = TP.renderWebGL, origPreDestroy = TP.preDestroy;
    const IDENTITY = [1, 0, 0, 1, 0, 0];
    const noop = () => undefined;
    // Stand-in for a canvas's native object while a text is only measured: font, measuring and
    // size calls go through; drawing and state calls do nothing. One shared prototype.
    let stubProto = null;
    const stubs = new WeakMap(); // native canvas object -> its measuring stand-in
    function measureStub(real) {
      if (!stubProto) {
        stubProto = { measureOnly: true, getTransform: () => IDENTITY };
        for (let p = Object.getPrototypeOf(real); p && p !== Object.prototype; p = Object.getPrototypeOf(p))
          for (const k of Object.getOwnPropertyNames(p)) if (!(k in stubProto) && typeof real[k] === "function") stubProto[k] = noop;
        for (const k of ["setFont", "measureText", "width", "height", "setFill", "setStroke", "resize"])
          stubProto[k] = function () { return this.real[k].apply(this.real, arguments); };
      }
      const stub = Object.create(stubProto);
      stub.real = real;
      return stub;
    }
    // useTex: the GPU texture the text takes (a kept one, see textCache), else it keeps its own.
    function measureNow(t, useTex) {
      textStats.measures++;
      t._pkrMeasureDirty = false;
      // measured in another state than its texture shows: the next render draws (drawText's skip
      // relies on the sizes of the last draw)
      if (!useTex) t._pkrSig = null;
      const ctx = t.context, real = ctx._n;
      const tex = useTex || (t.frame && t.frame.source && t.frame.source.glTexture) || null;
      const r = t.renderer;
      let stub = stubs.get(real);
      if (!stub) stubs.set(real, (stub = measureStub(real)));
      ctx._n = stub;
      // the upload at the end of updateText: the texture stays as it is
      r.canvasToTexture = () => tex;
      try { origUpdateText.call(t); } finally { ctx._n = real; delete r.canvasToTexture; }
    }
    // The size properties become accessors that measure first while a change is pending (width,
    // height and the display origin, which updateText derives from them).
    sizeKeys.forEach((k, i) => {
      const store = "_pkr_" + k;
      TP[store] = sizeDescs[i].value;
      Object.defineProperty(TP, k, {
        configurable: true, enumerable: true,
        get() { if (this._pkrMeasureDirty) measureNow(this); return this[store]; },
        set(v) { this[store] = v; },
      });
    });
    // Kept textures: least recently kept go first past TEXT_CACHE_BYTES; none over TEXT_CACHE_ONE (the
    // message window's lines, ~1 MB each, rarely repeat). Phaser's drawing is deterministic in a
    // text's inputs (text, style, padding, spacing), so the same inputs give the same pixels.
    const TEXT_CACHE_BYTES = 4 << 20, TEXT_CACHE_ONE = 256 << 10;
    const textCache = new Map(); // signature -> [texture wrappers]
    let textCacheBytes = 0;
    const texBytes = (tex) => (tex.width | 0) * (tex.height | 0) * 4;
    function textSignature(t) {
      const s = t.style, p = t.padding, m = s && s.metrics;
      if (typeof t._text !== "string" || !s || s.wordWrapCallback || typeof s.color !== "string" || typeof s.stroke !== "string" ||
          typeof s.shadowColor !== "string" || (s.backgroundColor !== null && typeof s.backgroundColor !== "string") || !m || !p ||
          !(t.splitRegExp instanceof RegExp)) return null;
      return [t._text, s._font, s.color, s.stroke, s.strokeThickness, s.backgroundColor, s.shadowOffsetX, s.shadowOffsetY,
        s.shadowColor, s.shadowBlur, s.shadowStroke, s.shadowFill, s.align, s.maxLines, s.fixedWidth, s.fixedHeight,
        s.resolution, s.rtl, s.wordWrapWidth, s.wordWrapUseAdvanced, m.ascent, m.descent, m.fontSize, p.left, p.right, p.top,
        p.bottom, t.lineSpacing, t.letterSpacing, t.autoRound, t.splitRegExp.source, rt.fontGeneration | 0].join("\u0001");
    }
    function textCacheTake(sig) {
      const list = textCache.get(sig);
      if (!list) return null;
      const tex = list.pop();
      if (!list.length) textCache.delete(sig);
      textCacheBytes -= texBytes(tex);
      return tex;
    }
    function textCachePut(sig, tex, renderer) {
      const bytes = texBytes(tex);
      if (!bytes || bytes > TEXT_CACHE_ONE) return false;
      const list = textCache.get(sig);
      if (list) { textCache.delete(sig); list.push(tex); textCache.set(sig, list); } else textCache.set(sig, [tex]);
      textCacheBytes += bytes;
      for (const [k, l] of textCache) {
        if (textCacheBytes <= TEXT_CACHE_BYTES) break;
        while (l.length && textCacheBytes > TEXT_CACHE_BYTES) {
          const old = l.shift();
          textCacheBytes -= texBytes(old);
          renderer.deleteTexture(old);
        }
        if (!l.length) textCache.delete(k);
      }
      return true;
    }
    rt.textCache = {
      stats: () => ({ entries: textCache.size, bytes: textCacheBytes }),
      clear() {
        const r = rt.renderer;
        for (const l of textCache.values()) for (const tex of l) if (r) r.deleteTexture(tex);
        textCache.clear();
        textCacheBytes = 0;
      },
    };
    // A pending change drawn: Phaser's updateText, or a kept texture, or nothing when the text was
    // changed back to what its texture shows (the same inputs draw the same pixels at the same size).
    function drawText(t) {
      t._pkrTextDirty = false;
      t._pkrMeasureDirty = false;
      const src = t.frame && t.frame.source;
      const sig = src && rt.textReuse !== false ? textSignature(t) : null;
      if (sig && sig === t._pkrSig && src.glTexture && t.canvas && t.canvas.width && rt.textSkipSame !== false) {
        textStats.same++;
        return;
      }
      textStats.draws++;
      // A text not drawn yet has Phaser's first texture (its blank canvas): a kept one replaces it.
      if (sig && !t._pkrDrawn) {
        const tex = textCacheTake(sig);
        if (tex) {
          const old = src.glTexture;
          measureNow(t, tex);
          if (old && old !== tex) t.renderer.deleteTexture(old);
          t._pkrDrawn = true;
          // the same inputs give the same size; anything else draws into it after all
          if (t.canvas.width === tex.width && t.canvas.height === tex.height) { textStats.reused++; t._pkrSig = sig; return; }
        }
      }
      origUpdateText.call(t);
      t._pkrDrawn = true;
      t._pkrSig = sig;
    }
    TP.updateText = function updateText() {
      const ctx = this.context;
      // (a text with input gets its hit area from updateText: measured at once)
      if (!textsOn || !this.renderer || !this.renderer.gl || !ctx || !ctx._n) {
        this._pkrMeasureDirty = false;
        this._pkrTextDirty = false;
        this._pkrSig = null;
        this._pkrDrawn = true;
        return origUpdateText.call(this);
      }
      textStats.updates++;
      this._pkrTextDirty = true;
      if (rt.lazyMeasure !== false && !this.input) this._pkrMeasureDirty = true;
      else measureNow(this);
      return this;
    };
    textLazy = TP.renderWebGL = function TextWebGLRenderer(renderer, src) {
      if (src._pkrTextDirty) drawText(src);
      return origTextRender.apply(this, arguments);
    };
    textDraw = (t) => { if (t._pkrTextDirty) textStats.drawnInC++, drawText(t); };
    rt.fp4DrawText = (t) => { if (t._pkrTextDirty) drawText(t); }; // tests and probes
    TP.preDestroy = function preDestroy() {
      const src = this.frame && this.frame.source, tex = src && src.glTexture;
      // _pkrSig: the inputs its texture was last drawn with
      if (tex && this._pkrSig && this.renderer && rt.textReuse !== false && textCachePut(this._pkrSig, tex, this.renderer)) src.glTexture = null;
      return origPreDestroy.call(this);
    };
    installRexHook();
    N.log("[fastpath4] texts: drawn when rendered");

    // 6b. The same for rex's BBCodeText (Phaser 3.90's fast path 4b; the game's phaser4-rex-plugins
    //     4.2 updateText is 1.80's: lays out the lines with canvasText.updatePenManager, sizes, draws
    //     and uploads with canvasToTexture). The game's rich text (menu options, the party screen's
    //     item lists) changes a new one ~5 times in a row before reading its width; the item
    //     transfer list makes ~10 each time it scrolls (~385 ms a press on the Vita, log200). A
    //     change only marks the text: it is measured (rex's own code, drawing switched off) when its
    //     size or lines are first read, and drawn and uploaded when rendered, or given the texture a
    //     destroyed text with the same inputs left. Patched when the game registers the plugin
    //     (window.RexPlugins.GameObjects.BBCodeText, set when its module loads).
    function installRexHook() {
      const PM = P.Plugins && P.Plugins.PluginManager && P.Plugins.PluginManager.prototype;
      const origReg = PM && PM.registerGameObject;
      if (typeof origReg !== "function") return;
      PM.registerGameObject = function (key) {
        if (key === "rexBBCodeText" && !rt.rexTextPatched) {
          const ns = g.RexPlugins && g.RexPlugins.GameObjects;
          const ok = patchRexText(ns && ns.BBCodeText);
          N.log("[fastpath4] rex BBCodeText: " + (ok ? "drawn when rendered" : "left as it is (not the code this was written for)"));
          if (rt.compat) { rt.compat.ok(REX); if (!ok) rt.compat.add(REX, "js/fastpath4.js 6b: BBCodeText changed"); }
        }
        return origReg.apply(this, arguments);
      };
      rt.patchRexText = patchRexText; // tests
      if (rt.compat) rt.compat.expect(REX, "js/fastpath4.js 6b: rexBBCodeText was never registered");
    }
    const rexStats = { updates: 0, measures: 0, draws: 0, reused: 0 };
    rt.rexTextStats = () => Object.assign({}, rexStats);
    function patchRexText(BB) {
      const RTP = BB && BB.prototype && Object.getPrototypeOf(BB.prototype);
      if (!RTP || Object.prototype.hasOwnProperty.call(RTP, "_pkrLazy") || typeof RTP.updateText !== "function" ||
          typeof RTP.renderWebGL !== "function" || typeof RTP.preDestroy !== "function") return false;
      // The game's code is compiled without its source: where it can't be read, the shape is
      // checked (these methods, and on first use the text's canvasText, see usable).
      const src = Function.prototype.toString.call(RTP.updateText);
      if (/\[native code\]/.test(src)) {
        if (RTP.updateText.length !== 1 || typeof RTP.setText !== "function" || typeof RTP.setPadding !== "function" ||
            typeof RTP.getWrappedText !== "function" || typeof BB.prototype.setDelimiters !== "function") return false;
      } else if (!/updatePenManager/.test(src) || !/canvasToTexture/.test(src)) return false;
      // The size becomes accessors that measure first while a change is pending: only if they are
      // plain data properties further up (Phaser's ComputedSize and Origin components).
      const descOf = (k) => { for (let p = RTP; p; p = Object.getPrototypeOf(p)) { const d = Object.getOwnPropertyDescriptor(p, k); if (d) return d; } return null; };
      if (sizeKeys.some((k) => { const d = descOf(k); return d && !("value" in d); })) return false;
      let shapeOk = null; // canvasText checked on the first text
      const usable = (t) => {
        if (shapeOk === null) {
          const ct = t.canvasText;
          if (!ct) return false;
          shapeOk = typeof ct.updatePenManager === "function" && typeof ct.draw === "function" && "linesWidth" in ct &&
            !!t.style && typeof t.style.toJSON === "function" && !!t.padding;
          if (!shapeOk && rt.compat) rt.compat.add(REX, "js/fastpath4.js 6b: canvasText changed");
          if (!shapeOk) N.log("[fastpath4] rex BBCodeText: its text layout isn't the one expected; left as it is");
        }
        return shapeOk;
      };
      const origUpdate = RTP.updateText, origRender = RTP.renderWebGL, origPreDestroyRex = RTP.preDestroy;
      RTP._pkrLazy = true;
      for (const k of sizeKeys) {
        const store = "_pkrR_" + k, d = descOf(k);
        RTP[store] = d ? d.value : undefined;
        Object.defineProperty(RTP, k, {
          configurable: true, enumerable: true,
          get() { if (this._pkrRexMeasure) rexMeasure(this); return this[store]; },
          set(v) { this[store] = v; },
        });
      }
      // So do the methods that read the laid-out lines (not canvasText itself: the constructor sets
      // its link cursor style through it, after the first setText).
      for (const k of ["getWrappedText", "getPlainText", "getText", "copyPenManager", "getPenManager", "setInteractive",
        "drawAreaBounds", "getHitArea"]) {
        const f = RTP[k];
        if (typeof f !== "function") continue;
        RTP[k] = function () { if (this._pkrRexMeasure) rexMeasure(this); return f.apply(this, arguments); };
      }
      for (let p = RTP; p; p = Object.getPrototypeOf(p)) {
        const d = Object.getOwnPropertyDescriptor(p, "contentHeight");
        if (!d) continue;
        if (typeof d.get === "function") {
          const get = d.get;
          Object.defineProperty(RTP, "contentHeight", { configurable: true, enumerable: d.enumerable, set: d.set,
            get() { if (this._pkrRexMeasure) rexMeasure(this); return get.call(this); } });
        }
        break;
      }
      // rex's updateText with the canvas's drawing calls switched off and the upload skipped.
      function rexMeasure(t, useTex) {
        rexStats.measures++;
        t._pkrRexMeasure = false;
        const wrap = t._pkrRexWrap;
        t._pkrRexWrap = false;
        const ctx = t.context, real = ctx._n, fsrc = t.frame && t.frame.source;
        const tex = useTex || (fsrc && fsrc.glTexture) || null;
        const r = t.renderer;
        let stub = stubs.get(real);
        if (!stub) stubs.set(real, (stub = measureStub(real)));
        ctx._n = stub;
        // (rex tags the texture it gets for a WebGL debugger, so a text without one yet gets a
        // stand-in for the call, then none again.)
        r.canvasToTexture = () => tex || {};
        try { origUpdate.call(t, wrap); } finally {
          ctx._n = real;
          delete r.canvasToTexture;
          if (fsrc) fsrc.glTexture = tex;
        }
      }
      // The inputs of a draw: rex's drawing is deterministic in its text, style (all of it, as
      // toJSON lists it), padding and lines' scroll. Texts with images are not kept.
      function rexSignature(t) {
        if (typeof t._text !== "string" || t._imageManager || !t.style || typeof t.style.toJSON !== "function" || !t.padding) return null;
        let style;
        try { style = JSON.stringify(t.style.toJSON()); } catch (e) { return null; }
        const p = t.padding;
        return ["rex", t.type, t._text, style, p.left, p.right, p.top, p.bottom, t._scrollY, rt.fontGeneration | 0].join("\u0001");
      }
      function rexDraw(t) {
        rexStats.draws++;
        const fsrc = t.frame && t.frame.source;
        const sig = fsrc && rt.textReuse !== false ? rexSignature(t) : null;
        if (sig && !fsrc.glTexture) {
          const tex = textCacheTake(sig);
          if (tex) {
            rexMeasure(t, tex); // sizes the canvas and takes tex as the text's texture
            if (t.canvas.width === tex.width && t.canvas.height === tex.height) { rexStats.reused++; t._pkrSig = sig; return; }
            // a different size after all: draw into it
          }
        }
        const wrap = t._pkrRexWrap;
        t._pkrRexWrap = false;
        t._pkrRexMeasure = false;
        origUpdate.call(t, wrap);
        t._pkrSig = sig;
      }
      RTP.updateText = function updateText(runWrap) {
        const ctx = this.context;
        if (!textsOn || rt.lazyRexText === false || !this.renderer || !this.renderer.gl || !ctx || !ctx._n || !usable(this)) {
          const pending = this._pkrRexWrap; // lines not laid out since an earlier change
          this._pkrRexDraw = this._pkrRexMeasure = this._pkrRexWrap = false;
          this._pkrSig = null;
          return origUpdate.call(this, runWrap === undefined || !!runWrap || !!pending);
        }
        rexStats.updates++;
        if (runWrap === undefined || runWrap) this._pkrRexWrap = true;
        this._pkrRexDraw = true;
        this._pkrSig = null;
        this._pkrRexMeasure = true;
        // an interactive text's hit area is sized here: measured at once
        if (this.input || rt.lazyMeasure === false) rexMeasure(this);
        return this;
      };
      RTP.renderWebGL = function WebGLRenderer(renderer, s) {
        if (s._pkrRexDraw) {
          s._pkrRexDraw = false;
          rexDraw(s);
        }
        return origRender.apply(this, arguments);
      };
      RTP.preDestroy = function preDestroy() {
        const fsrc = this.frame && this.frame.source, tex = fsrc && fsrc.glTexture;
        this._pkrRexMeasure = false; // nothing reads its size any more
        if (textsOn && tex && this._pkrSig && !this._pkrRexDraw && this.renderer && textCachePut(this._pkrSig, tex, this.renderer)) fsrc.glTexture = null;
        return origPreDestroyRex.apply(this, arguments);
      };
      rt.rexTextPatched = true;
      return true;
    }
  }

  if (N.p4RenderSetup && RNs.TexturerImage && RNs.TransformerImage) {
    const corners = ["alphaTopLeft", "alphaTopRight", "alphaBottomLeft", "alphaBottomRight"];
    const getterOf = (o, k) => {
      for (; o; o = Object.getPrototypeOf(o)) { const d = Object.getOwnPropertyDescriptor(o, k); if (d) return d.get; }
      return undefined;
    };
    // (Components are plain objects: an accessor is written there as { get, set }.)
    const cornerGets = corners.map((k) => getterOf(C.Alpha, k) || (C.Alpha[k] && C.Alpha[k].get));
    const setterOf = (o, k) => {
      for (; o; o = Object.getPrototypeOf(o)) { const d = Object.getOwnPropertyDescriptor(o, k); if (d) return d.set; }
      return undefined;
    };
    const AS = C.AlphaSingle, ctSetScrollFactor = ContainerP.setScrollFactor;
    // A child's prototype whose alpha corners, setAlpha, setScrollFactor and renderWebGLStep are
    // Phaser's: the native container can pass it the multipliers (1), or, a container's (Phaser's
    // AlphaSingle and Container.setScrollFactor), set them without calling those (2), or, with
    // AlphaSingle and ScrollFactor (nine-slices), pass them (3). src/fastpath4.c proto_fast.
    const protoOk = (p) => {
      if (p.renderWebGLStep !== C.RenderSteps.renderWebGLStep) return 0;
      if (corners.every((k, i) => cornerGets[i] && getterOf(p, k) === cornerGets[i]) &&
        p.setAlpha === C.Alpha.setAlpha && p.setScrollFactor === C.ScrollFactor.setScrollFactor) return 1;
      if ((p === ContainerP || ContainerP.isPrototypeOf(p)) && !(corners[0] in p) && getterOf(p, "alpha") === AS.alpha.get &&
        setterOf(p, "alpha") === AS.alpha.set && p.setAlpha === AS.setAlpha && p.setScrollFactor === ctSetScrollFactor) return 2;
      if (!(corners[0] in p) && getterOf(p, "alpha") === AS.alpha.get && setterOf(p, "alpha") === AS.alpha.set &&
        p.setAlpha === AS.setAlpha && p.setScrollFactor === C.ScrollFactor.setScrollFactor) return 3;
      return 0;
    };
    const fns = {
      runJS: SQ.run, setRenderOptions: SQ.setRenderOptions, batch: BHQ.batch, updateRenderOptions: BHQ.updateRenderOptions,
      batchTextures: BHQ.batchTextures, texRun: RNs.TexturerImage.prototype.run, trRun: RNs.TransformerImage.prototype.run,
      runBegin: RNP.onRunBegin, runEnd: RNP.onRunEnd, willRender: GOP.willRender, willRound: GOP.willRoundVertices,
      getViewMatrix: CamP.getViewMatrix, addToRenderList: BaseCamP.addToRenderList, spriteRender: GO.Sprite.prototype.renderWebGL,
      imageRender: GO.Image.prototype.renderWebGL, textRender: textRenderJS, containerJS: ContainerP.renderWebGL,
      renderStep: C.RenderSteps.renderWebGLStep, protoOk, nineJS: GO.NineSlice.prototype.renderWebGL,
      btJS: GO.BitmapText.prototype.renderWebGL, textLazy, textDraw,
    };
    // (getTintAppendFloatAlpha has no property names to check: its result is checked instead.)
    const tintOk = W.Utils.getTintAppendFloatAlpha(0x123456, 0.5) === 0x7f123456;
    const checks = [
      [SQ.run, "b3e62f48", "SubmitterQuad.run"], [SQ.setRenderOptions, "852287c7", "SubmitterQuad.setRenderOptions"],
      [BHQ.batch, "2361106a", "BatchHandlerQuad.batch"], [BHQ.updateRenderOptions, "c153660d", "BatchHandlerQuad.updateRenderOptions"],
      [BHQ.batchTextures, "da8a83d8", "BatchHandlerQuad.batchTextures"], [fns.texRun, "fbc5bf18", "TexturerImage.run"],
      [fns.trRun, "9235e69c", "TransformerImage.run"], [RNP.onRunBegin, "811c9dc5", "RenderNode.onRunBegin"], [RNP.onRunEnd, "811c9dc5", "RenderNode.onRunEnd"],
      [GOP.willRender, "af765324", "GameObject.willRender"], [GOP.willRoundVertices, "7d267a06", "GameObject.willRoundVertices"],
      [CamP.getViewMatrix, "6d2c7fd8", "Camera.getViewMatrix"], [BaseCamP.addToRenderList, "1cf57af1", "BaseCamera.addToRenderList"],
      [fns.spriteRender, "3d495fa9", "SpriteWebGLRenderer"], [fns.imageRender, "3d495fa9", "ImageWebGLRenderer"], [fns.textRender, "7f26556a", "TextWebGLRenderer"],
      [fns.containerJS, "a29b400e", "ContainerWebGLRenderer"], [fns.renderStep, "8462466d", "RenderSteps.renderWebGLStep"],
      [C.Alpha.setAlpha, "5fafc27b", "Alpha.setAlpha"], [cornerGets[0], "e7f8b95a", "Alpha.alphaTopLeft"],
      [C.ScrollFactor.setScrollFactor, "cd8a8a52", "ScrollFactor.setScrollFactor"],
      [AS.setAlpha, "1c6d7117", "AlphaSingle.setAlpha"], [AS.alpha.set, "bf1acdd6", "AlphaSingle.alpha"], [AS.alpha.get, "d8816112", "AlphaSingle.alpha get"],
      [ctSetScrollFactor, "2c57683c", "Container.setScrollFactor"],
      [fns.nineJS, "477716f7", "NineSliceWebGLRenderer"], [fns.btJS, "65565fca", "BitmapTextWebGLRenderer"],
      [GO.GetCalcMatrix, "d88b99f5", "GetCalcMatrix"], [TM.copyFrom, "9186664b", "TransformMatrix.copyFrom"], [tintOk ? W.Utils.getTintAppendFloatAlpha : null, "811c9dc5", "Utils.getTintAppendFloatAlpha"],
      [TM.copyWithScrollFactorFrom, "422a589f", "TransformMatrix.copyWithScrollFactorFrom"], [TM.multiply, "2b86ece6", "TransformMatrix.multiply"],
      [TM.applyITRS, "e28ec83f", "TransformMatrix.applyITRS"], [TM.setQuad, "97d88441", "TransformMatrix.setQuad"],
      [TM.loadIdentity, "442148", "TransformMatrix.loadIdentity"], [TM.translate, "442148", "TransformMatrix.translate"],
      [TM.rotate, "e28ec83f", "TransformMatrix.rotate"], [TM.scale, "442148", "TransformMatrix.scale"],
    ];
    const before = groups.length;
    offer("sprites", checks, []);
    if (groups.length > before) {
      const n = N.p4RenderSetup(Object.assign({ renderMask: GOP.constructor.RENDER_MASK !== undefined ? GOP.constructor.RENDER_MASK : GO.GameObject.RENDER_MASK,
        skipCheck: P.BlendModes.SKIP_CHECK }, fns));
      groups[groups.length - 1].swaps.push([SQ, "run", SQ.run, n.run], [BHQ, "batch", BHQ.batch, n.batch]);
      // Containers, nine-slices and bitmap texts keep the renderer they were made with (in their render steps):
      // the native one, which runs Phaser's while the fast paths are off.
      ContainerP.renderWebGL = n.container;
      GO.NineSlice.prototype.renderWebGL = n.nineSlice;
      GO.BitmapText.prototype.renderWebGL = n.bitmapText;
      renderOn = true;
    }
  }

  // 3. Batch flushes: before each draw BatchHandlerQuad.run sets the shader's texture count
  //    (finalizeTextureCount: two searches of the shader additions with filter, two new additions
  //    built from strings, two replacements found with findIndex), and ProgramManager.getCurrentProgramSuite
  //    builds the program's key, a string of all the additions' names, to look the program up:
  //    ~10 us per flush on the desktop, 15-25 flushes in a battle frame. Phaser changes a program
  //    manager's configuration only through its methods (and the additions' disable flags), so these
  //    count the changes: finalizeTextureCount, with nothing else changed, leaves the same count as
  //    it is and gives another count the additions Phaser made for it before (unchanged: same name,
  //    not disabled), as Phaser's would put equal ones there; getCurrentProgramSuite remembers the
  //    programs of the last few configurations, by change count and disable flags, and finds the
  //    last one seen for a change count with one lookup while no addition's flag changed (1.1.20:
  //    the scan of every remembered configuration's flags was ~10% of a frame's JS). Anything else
  //    runs Phaser's code.
  const SPF = W.ShaderProgramFactory && W.ShaderProgramFactory.prototype, Makers = W.ShaderAdditionMakers || {};
  const PM_CHANGES = ["addAddition", "removeAddition", "replaceAddition", "addFeature", "removeFeature", "clearFeatures",
    "setBaseShader", "resetCurrentConfig"];
  //    Phaser 4.3 does this itself (BatchHandlerQuad keeps the additions for each count and looks
  //    a program up only when the count changes; ProgramManager remembers its last configuration).
  const ownCache = String(PMP.getCurrentProgramSuite).includes("_lastSuite");
  if (ownCache) notNeeded("batches", "Phaser remembers programs itself");
  else settled.add("flushes"); // (written for the Phaser that does)
  if (SPF && !ownCache && PM_CHANGES.every((m) => typeof PMP[m] === "function")) {
    const ftcJS = BHQ.finalizeTextureCount, suiteJS = PMP.getCurrentProgramSuite, byTag = PMP.getAdditionsByTag;
    const replace = PMP.replaceAddition, getKey = SPF.getKey;
    let ver = 0; // change counts, unique across program managers
    const tagAt = (adds, tag) => {
      for (let i = 0; i < adds.length; i++) if (adds[i].tags && adds[i].tags.includes(tag)) return i;
      return -1;
    };
    // replaceAddition(name) replaces the first addition with that name: adds[i]'s, as Phaser means.
    const firstNamed = (adds, i) => {
      if (i < 0) return true;
      for (let k = 0; k < i; k++) if (adds[k].name === adds[i].name) return false;
      return true;
    };
    const usable = (a, name) => a === undefined || (!a.disable && a.name === name);
    let ftcSkips = 0, suiteSkips = 0;
    const finalizeTextureCount = function finalizeTextureCount(count) {
      const pm = this.programManager, cfg = pm.currentConfig, c = this._pkrTexCount;
      const n = this.renderOptions.lighting ? 1 : count;
      if (c && c.cfg === cfg && c.adds === cfg.additions && pm._pkrVer === c.ver && pm.getAdditionsByTag === byTag && pm.replaceAddition === countedReplace) {
        const adds = c.adds;
        if (c.n === n && !(c.i >= 0 && adds[c.i].disable) && !(c.j >= 0 && adds[c.j].disable)) { ftcSkips++; return; }
        const m = c.made.get(n);
        if (m && usable(m.tex, "GetTexture" + n) && usable(m.cnt, n + "TexCount")) {
          if (c.i >= 0) adds[c.i] = m.tex;
          if (c.j >= 0) adds[c.j] = m.cnt;
          pm._pkrVer = c.ver = m.ver;
          c.n = n;
          ftcSkips++;
          return;
        }
      }
      ftcJS.call(this, count);
      const adds = cfg.additions, i = tagAt(adds, "TEXTURE"), j = tagAt(adds, "TexCount");
      if (pm.currentConfig !== cfg || !firstNamed(adds, i) || !firstNamed(adds, j)) { this._pkrTexCount = null; return; }
      if (pm._pkrVer === undefined) pm._pkrVer = ++ver;
      // The additions made for other counts stay usable while the rest is the same.
      let keep = !!c && c.cfg === cfg && c.adds === adds && c.i === i && c.j === j && c.snap.length === adds.length;
      for (let k = 0; keep && k < adds.length; k++) keep = k === i || k === j || adds[k] === c.snap[k];
      const made = keep ? c.made : new Map();
      made.set(n, { tex: adds[i], cnt: adds[j], ver: pm._pkrVer });
      this._pkrTexCount = { cfg, adds, snap: adds.slice(), i, j, n, made, ver: pm._pkrVer };
    };
    // Additions' disable flags as accessors that count their changes (dver), so a configuration seen
    // before is found with one lookup by change count while no flag changed since. The value and the
    // property's enumerability stay as they were (a new property, for an addition without one, is
    // not enumerable).
    let dver = 0;
    const watched = new WeakSet();
    const watch = (a) => {
      if (watched.has(a)) return true;
      if (!a || typeof a !== "object" || !Object.isExtensible(a)) return false;
      const d = Object.getOwnPropertyDescriptor(a, "disable");
      if (d && !(d.configurable && d.writable && "value" in d)) return false;
      if (!d && "disable" in a) return false; // inherited: leave it
      let v = d ? d.value : undefined;
      Object.defineProperty(a, "disable", {
        configurable: true, enumerable: d ? d.enumerable : false,
        get() { return v; },
        set(x) { if (x !== v) { v = x; dver++; } },
      });
      watched.add(a);
      return true;
    };
    const getCurrentProgramSuite = function getCurrentProgramSuite() {
      const cfg = this.currentConfig, keys = this._pkrSuiteKeys, factory = this.renderer.shaderProgramFactory;
      if (keys && this._pkrVer !== undefined && factory.getKey === getKey) {
        const f = this._pkrFast && this._pkrFast.get(this._pkrVer);
        if (f && f.cfg === cfg && f.dver === dver && this.programs[f.key] === f.suite) { suiteSkips++; return f.suite; }
        for (let i = 0; i < keys.length; i++) {
          const k = keys[i];
          if (k.ver !== this._pkrVer || k.cfg !== cfg) continue;
          const a = k.a, on = k.on;
          let same = true;
          for (let x = 0; same && x < a.length; x++) same = !a[x].disable === on[x];
          const suite = same && this.programs[k.key];
          if (suite) {
            suiteSkips++;
            if (k.watched) (this._pkrFast || (this._pkrFast = new Map())).set(k.ver, { cfg, dver, key: k.key, suite });
            return suite;
          }
        }
      }
      const suite = suiteJS.call(this);
      if (suite && factory.getKey === getKey) {
        if (this._pkrVer === undefined) this._pkrVer = ++ver;
        // (getKey sorts the features in place, as Phaser's call just did: no change)
        const key = getKey.call(factory, cfg.base, cfg.additions, cfg.features), adds = cfg.additions;
        if (this.programs[key] === suite) {
          const list = this._pkrSuiteKeys || (this._pkrSuiteKeys = []);
          list.unshift({ ver: this._pkrVer, cfg, key, a: adds.slice(), on: adds.map((a) => !a.disable), watched: adds.every(watch) });
          if (list.length > 8) list.length = 8;
        }
      }
      return suite;
    };
    // The change counts: Phaser's methods, counting (installed for good when this group is).
    const counted = PM_CHANGES.map((m) => {
      const f = PMP[m];
      return [PMP, m, function () { this._pkrVer = ++ver; return f.apply(this, arguments); }];
    });
    const countedReplace = counted[PM_CHANGES.indexOf("replaceAddition")][2];
    offer("batches", [
      [ftcJS, "17540dfc", "BatchHandlerQuad.finalizeTextureCount"], [suiteJS, "d4ba8aa8", "ProgramManager.getCurrentProgramSuite"],
      [byTag, "191f63b6", "ProgramManager.getAdditionsByTag"], [replace, "25a87b1b", "ProgramManager.replaceAddition"],
      [getKey, "a483a649", "ShaderProgramFactory.getKey"], [Makers.MakeGetTexture, "539b29cf", "MakeGetTexture"],
      [Makers.MakeDefineTexCount, "811c9dc5", "MakeDefineTexCount"],
    ], [[BHQ, "finalizeTextureCount", finalizeTextureCount], [PMP, "getCurrentProgramSuite", getCurrentProgramSuite]]);
    if (groups.length && groups[groups.length - 1].name === "batches") for (const [o, m, f] of counted) o[m] = f;
    rt.fp4BatchStats = () => ({ ftcSkips, suiteSkips, flagChanges: dver });
  }

  // 4. The update list (Phaser 3.90's fast path 3, js/fastpath.js; Phaser 4's code is the same):
  //    UpdateList.sceneUpdate calls preUpdate on every object in a scene's update list each frame;
  //    for a Sprite that is anims.update(), which returns at once unless an animation is playing. The
  //    battle's list has ~440 sprites and few animate: sceneUpdate was ~9% of a battle frame's JS
  //    (1.1.12, desktop). Writes to AnimationState.isPlaying keep a set of the playing ones, and each
  //    frame visits those sprites plus the list's other objects (in list order, cached until the
  //    list changes). Animations update in no particular order between sprites. ProcessQueue's
  //    membership tests use sets instead of indexOf. Phaser registers sceneUpdate when each scene
  //    starts, so this group is installed for good (PKR_FASTPATH=0 or PKR_FP4_updates=0 at start
  //    leave Phaser's).
  const ASP = P.Animations && P.Animations.AnimationState && P.Animations.AnimationState.prototype;
  const aspDestroyJS = ASP && ASP.destroy; // (group 7 checks Phaser's, before group 4 wraps it)
  const PQ = P.Structs.ProcessQueue && P.Structs.ProcessQueue.prototype, ULP = GO.UpdateList && GO.UpdateList.prototype;
  let fpOff = false;
  try { fpOff = g.localStorage.getItem("PKR_FASTPATH") === "0"; } catch (e) { /* keep */ }
  if (ASP && PQ && ULP && !fpOff && !Object.getOwnPropertyDescriptor(ASP, "isPlaying")) {
    const before = groups.length;
    offer("updates", [
      [ULP.sceneUpdate, "65c590ce", "UpdateList.sceneUpdate"], [GO.Sprite.prototype.preUpdate, "2550e058", "Sprite.preUpdate"],
      [ASP.update, "dfb7a30c", "AnimationState.update"], [ASP.destroy, "4f005953", "AnimationState.destroy"],
      [PQ.update, "c7afd75b", "ProcessQueue.update"], [PQ.add, "b3d33126", "ProcessQueue.add"], [PQ.remove, "5587fb5f", "ProcessQueue.remove"],
      [PQ.isPending, "ab6a6033", "ProcessQueue.isPending"], [PQ.isActive, "813e81ab", "ProcessQueue.isActive"],
      [PQ.isDestroying, "c45afba3", "ProcessQueue.isDestroying"],
    ], []);
    if (groups.length > before) {
      groups.pop(); // nothing to switch: installed below for good
      installUpdates();
      N.log("[fastpath4] updates: installed for good");
    }
  }
  function installUpdates() {
    const playing = new Set();
    Object.defineProperty(ASP, "isPlaying", {
      configurable: true,
      get() { return this._pkrPlaying === true; },
      set(v) {
        v = !!v;
        if (v === (this._pkrPlaying === true)) return;
        this._pkrPlaying = v;
        if (v) playing.add(this); else playing.delete(this);
      },
    });
    const animDestroy = ASP.destroy;
    ASP.destroy = function () { playing.delete(this); return animDestroy.apply(this, arguments); };
    const PQ_ADD = P.Structs.Events.PROCESS_QUEUE_ADD, PQ_REMOVE = P.Structs.Events.PROCESS_QUEUE_REMOVE;
    const spritePreUpdate = GO.Sprite.prototype.preUpdate;
    // The queues' arrays as sets, followed incrementally; a size mismatch (an array changed
    // directly) rebuilds them.
    const pendingSet = (q) => {
      if (!q._pkrPending || q._pkrPendingArr !== q._pending || q._pkrPending.size !== q._pending.length) {
        q._pkrPending = new Set(q._pending);
        q._pkrPendingArr = q._pending;
      }
      return q._pkrPending;
    };
    const activeSet = (q) => {
      if (!q._pkrActive || q._pkrActiveArr !== q._active || q._pkrActive.size !== q._active.length) {
        q._pkrActive = new Set(q._active);
        q._pkrActiveArr = q._active;
      }
      return q._pkrActive;
    };
    // sceneUpdate's split of a list into sprites (members) and everything else (others, in order).
    const rebuildSplit = (q) => {
      const list = q._active, others = [], members = new Set();
      for (let i = 0; i < list.length; i++) {
        const go = list[i];
        if (go.preUpdate === spritePreUpdate) members.add(go); else others.push(go);
      }
      q._pkrList = list, q._pkrOthers = others, q._pkrMembers = members;
    };
    // ProcessQueue.update with the same effects (removals first, then additions, same events).
    PQ.update = function () {
      if (this._toProcess === 0) return this._active;
      const active = this._active, aset = activeSet(this);
      const split = this._pkrMembers && this._pkrList === active ? this : null;
      const d = this._destroy;
      for (let i = 0; i < d.length; i++) {
        const item = d[i];
        if (!aset.has(item)) continue;
        active.splice(active.indexOf(item), 1);
        aset.delete(item);
        if (split && !split._pkrMembers.delete(item)) {
          const k = split._pkrOthers.indexOf(item);
          if (k !== -1) split._pkrOthers.splice(k, 1);
        }
        this.emit(PQ_REMOVE, item);
      }
      d.length = 0;
      const p = this._pending;
      for (let i = 0; i < p.length; i++) {
        const item = p[i];
        if (this.checkQueue && aset.has(item)) continue;
        active.push(item);
        aset.add(item);
        if (split) { if (item.preUpdate === spritePreUpdate) split._pkrMembers.add(item); else split._pkrOthers.push(item); }
        this.emit(PQ_ADD, item);
      }
      p.length = 0;
      if (this._pkrPending) this._pkrPending.clear();
      this._toProcess = 0;
      return active;
    };
    PQ.isPending = function (item) { return this._toProcess > 0 && pendingSet(this).has(item); };
    PQ.isActive = function (item) { return activeSet(this).has(item); };
    PQ.add = function (item) {
      if ((this.checkQueue && this.isActive(item) && !this.isDestroying(item)) || this.isPending(item)) return item;
      this._pending.push(item);
      pendingSet(this).add(item);
      this._toProcess++;
      return item;
    };
    PQ.remove = function (item) {
      if (this.isPending(item)) {
        const t = this._pending, i = t.lastIndexOf(item);
        if (i !== -1) t.splice(i, 1);
        pendingSet(this).delete(item);
      } else if (this.isActive(item)) {
        this._destroy.push(item);
        this._toProcess++;
      }
      return item;
    };
    ULP.sceneUpdate = function sceneUpdate(time, delta) {
      const list = this._active;
      if (list !== this._pkrList || !this._pkrMembers || this._pkrMembers.size + this._pkrOthers.length !== list.length) rebuildSplit(this);
      const others = this._pkrOthers;
      for (let i = 0, n = others.length; i < n; i++) {
        const go = others[i];
        if (go.active) go.preUpdate.call(go, time, delta);
      }
      if (playing.size === 0) return;
      const members = this._pkrMembers, states = Array.from(playing);
      for (let i = 0; i < states.length; i++) {
        const a = states[i], go = a.parent;
        if (!a.isPlaying || !go || !go.active || !members.has(go)) continue;
        a.update(time, delta);
      }
    };
    rt.fp4Playing = playing; // tests
  }

  // 7. Animation removal listeners: each sprite's AnimationState adds itself to the scene's
  //    AnimationManager as a REMOVE_ANIMATION listener when made and takes itself off when
  //    destroyed. The listeners are one array (EventEmitter3), which off() copies without the one
  //    taken off: with ~2000 sprites alive, destroying a screen's worth costs a copy of the whole
  //    list each (log309, 1.1.21: the item bar, rebuilt after each item taken, 0.2-0.3 s per frame
  //    in AnimationState.destroy's removeListener). Here those listeners are a set behind one
  //    listener, which calls them in the order they were added, as the array did (the game itself
  //    never listens to the event). Installed for good.
  //    Phaser 4.3 does this itself (the manager's _animationStates set).
  const AMP = P.Animations && P.Animations.AnimationManager && P.Animations.AnimationManager.prototype;
  const AEV = P.Animations && P.Animations.Events;
  const ownStates = !!aspDestroyJS && String(aspDestroyJS).includes("_animationStates");
  if (ownStates) notNeeded("animListeners", "Phaser keeps its animation states in a set");
  if (ASP && AMP && !ownStates && AEV && AEV.REMOVE_ANIMATION && !fpOff && !Object.prototype.hasOwnProperty.call(AMP, "_pkrStates")) {
    const before = groups.length;
    offer("animListeners", [
      [ASP.globalRemove, "220e60a9", "AnimationState.globalRemove"], [aspDestroyJS, "5f55fb5f", "AnimationState.destroy"],
      [AMP.on, "811c9dc5", "EventEmitter.on"], [AMP.off, "1c63b2a5", "EventEmitter.off"],
      [AMP.removeAllListeners, "2bbf80ee", "EventEmitter.removeAllListeners"],
    ], []);
    if (groups.length > before) {
      groups.pop();
      const EV = AEV.REMOVE_ANIMATION, globalRemove = ASP.globalRemove, AS = P.Animations.AnimationState;
      const on0 = AMP.on, off0 = AMP.off, removeAll0 = AMP.removeAllListeners;
      AMP._pkrStates = null;
      // the one listener: the states as they were when the event was sent (as EventEmitter3 does)
      const dispatch = function (key, anim) {
        const list = Array.from(this._pkrStates);
        for (let i = 0; i < list.length; i++) globalRemove.call(list[i], key, anim);
      };
      AMP.on = AMP.addListener = function on(event, fn, context) {
        if (event === EV && fn === globalRemove && context instanceof AS) {
          if (!this._pkrStates) { this._pkrStates = new Set(); on0.call(this, EV, dispatch, this); }
          if (!this._pkrStates.has(context)) { this._pkrStates.add(context); return this; }
        }
        return on0.apply(this, arguments);
      };
      AMP.off = AMP.removeListener = function off(event, fn, context, once) {
        const set = this._pkrStates;
        if (set && event === EV && fn === globalRemove && !once) {
          if (context) { if (set.delete(context)) return this; } else set.clear();
        }
        return off0.apply(this, arguments);
      };
      AMP.removeAllListeners = function removeAllListeners(event) {
        if (this._pkrStates && (event === undefined || event === EV)) { this._pkrStates = null; }
        return removeAll0.apply(this, arguments);
      };
      rt.fp4AnimStates = (m) => (m && m._pkrStates ? m._pkrStates.size : 0); // tests
      N.log("[fastpath4] animation listeners: installed for good");
    }
  }

  // 8. Object setup (Phaser 3.90's fast paths 6-8, 11 and 12, js/fastpath.js; Phaser 4's code for
  //    these is the same): the game builds its screens anew each time they open (the party screen:
  //    ~40 texts, its slots' containers and sprites), and building them scanned lists that grow with
  //    the objects alive (log312, 1.1.22: the party screen took 0.35-0.43 s to open on the console,
  //    a third of it in CanvasPool's scans for each text's canvas and its style's measuring canvas).
  //    Installed for good; each only while Phaser's code is the one checked. PKR_FP4_setup=0 in
  //    localStorage leaves Phaser's.
  const setupStats = { canvasTexturesSkipped: 0, styles: 0, metricsHits: 0, lazyTextures: 0, lazyCopies: 0 };
  rt.fp4SetupStats = () => Object.assign({}, setupStats); // tests
  const CP = P.Display && P.Display.Canvas && P.Display.Canvas.CanvasPool;
  const DLP = GO.DisplayList && GO.DisplayList.prototype, AU = P.Utils.Array, WRP = W.WebGLRenderer.prototype;
  const TSP = GO.TextStyle && GO.TextStyle.prototype, TMP = P.Textures && P.Textures.TextureManager && P.Textures.TextureManager.prototype;
  if (CP && DLP && TSP && TMP && !fpOff && !Object.prototype.hasOwnProperty.call(CP, "_pkrFast")) {
    const before = groups.length;
    offer("setup", [
      [CP.create, "eeef7169", "CanvasPool.create"], [CP.remove, "117946a0", "CanvasPool.remove"],
      [DLP.exists, "66eb0b24", "DisplayList.exists"], [DLP.add, "ff0484c7", "DisplayList.add"], [DLP.remove, "51263c22", "DisplayList.remove"],
      [DLP.addChildCallback, "a5ca7d48", "DisplayList.addChildCallback"], [DLP.removeChildCallback, "967fe634", "DisplayList.removeChildCallback"],
      [GOP.addToDisplayList, "582f16fa", "GameObject.addToDisplayList"], [GOP.removeFromDisplayList, "6529351", "GameObject.removeFromDisplayList"],
      [ContainerP.add, "7919f61f", "Container.add"], [ContainerP.addHandler, "9bdcb6c8", "Container.addHandler"],
      [ContainerP.removeHandler, "1ddc47bd|f4e11ebf", "Container.removeHandler"],
      [AU.Remove, "cd7a8446", "Utils.Array.Remove"], [AU.RemoveAt, "6873079", "Utils.Array.RemoveAt"],
      [WRP.deleteTexture, "145eb061", "WebGLRenderer.deleteTexture"], [WRP.deleteFramebuffer, "133d0e65", "WebGLRenderer.deleteFramebuffer"],
      [WRP.deleteProgram, "edc6fb5e", "WebGLRenderer.deleteProgram"], [WRP.deleteBuffer, "dbb800b0", "WebGLRenderer.deleteBuffer"],
      [TSP.setStyle, "84c348f", "TextStyle.setStyle"], [TSP.update, "a6068bbf", "TextStyle.update"], [TMP.addCanvas, "cc79544c", "TextureManager.addCanvas"],
    ], []);
    if (groups.length > before) {
      groups.pop();
      CP._pkrFast = true;
      installSetup();
      N.log("[fastpath4] setup: installed for good");
    }
  }
  function installSetup() {
    // 8a. CanvasPool.create / remove: Phaser keeps one array of pooled canvases and scans all of it
    //     to find a free one (create) or the ones to release (remove). A free list and lookup maps
    //     make both constant-time; free canvases are reused most recently freed first.
    const pool = CP.pool, Smoothing = P.Display.Canvas.Smoothing, CANVAS = P.CANVAS;
    const origCreate = CP.create, origDisable = CP.disableSmoothing, origEnable = CP.enableSmoothing;
    let smoothingOff = false;
    const freeList = [], byCanvas = new Map(), byParent = new Map();
    for (const c of pool) { byCanvas.set(c.canvas, c); if (c.parent) track(c); else { c._pkrFree = true; freeList.push(c); } }
    function track(c) {
      let set = byParent.get(c.parent);
      if (!set) byParent.set(c.parent, (set = new Set()));
      set.add(c);
    }
    function release(c) {
      if (c.parent) {
        const set = byParent.get(c.parent);
        if (set) { set.delete(c); if (!set.size) byParent.delete(c.parent); }
      }
      c.parent = null;
      c.canvas.width = 1;
      c.canvas.height = 1;
      if (!c._pkrFree) { c._pkrFree = true; freeList.push(c); }
    }
    CP.disableSmoothing = function () { smoothingOff = true; return origDisable.apply(this, arguments); };
    CP.enableSmoothing = function () { smoothingOff = false; return origEnable.apply(this, arguments); };
    CP.create = function (parent, width = 1, height = 1, canvasType = CANVAS, selfParent = false) {
      if (canvasType !== CANVAS) return origCreate.apply(this, arguments); // not pooled
      let c = null;
      while (freeList.length) {
        const f = freeList.pop();
        f._pkrFree = false;
        if (!f.parent && f.type === CANVAS) { c = f; break; }
      }
      if (!c) {
        c = { parent, canvas: g.document.createElement("canvas"), type: canvasType };
        pool.push(c);
        byCanvas.set(c.canvas, c);
      } else {
        c.parent = parent;
      }
      const canvas = c.canvas;
      if (selfParent) c.parent = canvas;
      track(c);
      canvas.width = width;
      canvas.height = height;
      if (smoothingOff) Smoothing.disable(canvas.getContext("2d", { willReadFrequently: false }));
      return canvas;
    };
    CP.create2D = function (parent, width, height) { return CP.create(parent, width, height, CANVAS); };
    CP.remove = function (parent) {
      if (parent instanceof g.HTMLCanvasElement) {
        const c = byCanvas.get(parent);
        if (c) release(c);
        return;
      }
      const set = byParent.get(parent);
      if (set) for (const c of Array.from(set)) release(c);
    };
    // (CanvasPool.first, total and free still scan the pool, and stay right: the entries' parent
    // fields are kept as Phaser keeps them.)
    rt.fp4CanvasPool = () => ({ pool: pool.length, free: freeList.length, parents: byParent.size }); // tests

    // 8b. A new Text's first GPU texture: the Text constructor registers its 1x1 canvas with the
    //     texture manager (addCanvas makes, filters and uploads a GPU texture for it) and deletes that
    //     texture right away. For the canvas of a Text being built (CanvasPool.create with a Text as
    //     parent, then addCanvas of that canvas) no texture is made: the constructor then deletes
    //     null and sets null, as it would have.
    if (/deleteTexture\(this\.frame\.source\.glTexture\)/.test(String(GO.Text))) {
      const poolCreate = CP.create, origAddCanvas = TMP.addCanvas, TextClass = GO.Text;
      let pendingCanvas = null;
      CP.create = function (parent) {
        const c = poolCreate.apply(this, arguments);
        if (parent instanceof TextClass && !parent.texture) pendingCanvas = c; // (its TextStyle measures with other canvases next)
        return c;
      };
      const noTexture = () => null;
      TMP.addCanvas = function (key, source) {
        const r = this.game && this.game.renderer;
        if (source !== pendingCanvas || !r || !r.gl) return origAddCanvas.apply(this, arguments);
        pendingCanvas = null;
        setupStats.canvasTexturesSkipped++;
        const filter = r.setTextureFilter;
        r.createCanvasTexture = noTexture;
        r.setTextureFilter = function (t) { return t ? filter.apply(this, arguments) : this; };
        try { return origAddCanvas.apply(this, arguments); } finally { delete r.createCanvasTexture; delete r.setTextureFilter; }
      };
    }

    // 8d. A canvas texture's pixel copy (Phaser 3.90's fast path 6c; Phaser 4's CanvasTexture is
    //     the same): its constructor reads the whole canvas back (getImageData) and keeps the copy
    //     (imageData, data, buffer, pixels) for its pixel methods, which PokeRogue never calls; a
    //     large one was 7 MB of memory nothing read (log207). The copy is made when one of those
    //     four is first read, at the size the texture was made with; update() sets them as before.
    //     While the fast paths are off, Phaser's.
    const CTX = P.Textures && P.Textures.CanvasTexture;
    if (CTX && /imageData=this\.context\.getImageData\(0,\s*0,/.test(String(CTX))) {
      const addCanvas = TMP.addCanvas, tiny = () => new g.ImageData(1, 1);
      const KEYS = ["imageData", "data", "buffer", "pixels"];
      TMP.addCanvas = function (key, source) {
        const ctx = on && rt.lazyCanvasCopy !== false && source && typeof source.getContext === "function" ? source.getContext("2d") : null;
        if (!ctx || typeof ctx.getImageData !== "function" || Object.prototype.hasOwnProperty.call(ctx, "getImageData"))
          return addCanvas.apply(this, arguments);
        ctx.getImageData = tiny; // the constructor's read-back
        let tex;
        try { tex = addCanvas.apply(this, arguments); } finally { delete ctx.getImageData; }
        if (!tex || !(tex instanceof CTX)) return tex;
        const v = {};
        let loaded = false;
        const load = () => {
          if (loaded) return;
          loaded = true;
          setupStats.lazyCopies++;
          const id = tex.context.getImageData(0, 0, tex.width, tex.height);
          v.imageData = id, v.data = id.data, v.buffer = id.data.buffer, v.pixels = new Uint32Array(id.data.buffer);
        };
        for (const k of KEYS)
          Object.defineProperty(tex, k, { configurable: true, enumerable: true,
            get() { load(); return v[k]; },
            set(x) { loaded = true; v[k] = x; } });
        setupStats.lazyTextures++;
        return tex;
      };
      rt.canvasCopySwap = true; // tests
    }

    // 8c. Display list and container membership: Phaser checks membership by scanning the scene's
    //     display list (thousands of objects) when an object is added or moved into a container, and
    //     removes with indexOf and a JS shifting loop. An object's displayList / parentContainer field
    //     already says where it is (DisplayList's add and remove callbacks keep it), so those are used.
    const origDLAdd = DLP.add, origDLRemove = DLP.remove;
    DLP.exists = function (child) {
      if (!child || typeof child !== "object" || Array.isArray(child)) return this.list.indexOf(child) > -1;
      if (child.displayList === this) return true;
      this._pkrFresh = child; // not here: the add() that usually follows can skip its own scan
      return false;
    };
    DLP.add = function (child, skipCallback) {
      if (this._pkrFresh === child && child && !Array.isArray(child)) {
        this._pkrFresh = null;
        this.list.push(child);
        if (!skipCallback && this.addCallback) this.addCallback.call(this, child);
        return child;
      }
      this._pkrFresh = null;
      return origDLAdd.apply(this, arguments);
    };
    DLP.remove = function (child, skipCallback) {
      if (!child || Array.isArray(child)) return origDLRemove.apply(this, arguments);
      const i = this.list.lastIndexOf(child); // recently added objects are near the end
      if (i === -1) return null;
      this.list.splice(i, 1);
      if (!skipCallback && this.removeCallback) this.removeCallback.call(this, child);
      return child;
    };
    const origContainerAdd = ContainerP.add, Layer = GO.Layer;
    ContainerP.add = function (child) {
      // Exclusive containers set child.parentContainer; a child that isn't ours isn't in the list.
      // (Layers and full containers: Phaser's, which throws or drops them.)
      if (this.exclusive && child && !(this.maxSize > 0)) {
        if (!Array.isArray(child)) {
          if (child.parentContainer !== this && !(Layer && child instanceof Layer)) {
            this.list.push(child);
            this.addHandler(child);
            return this;
          }
        } else {
          // Phaser's Add drops (and splices out of the caller's array) children already in the list.
          let fresh = true;
          for (let i = 0; i < child.length; i++) if (!child[i] || child[i].parentContainer === this || (Layer && child[i] instanceof Layer)) { fresh = false; break; }
          if (fresh) {
            for (let i = 0; i < child.length; i++) {
              this.list.push(child[i]);
              this.addHandler(child[i]);
            }
            return this;
          }
        }
      }
      return origContainerAdd.apply(this, arguments);
    };
    // 8d. Container.removeHandler unsubscribes the child's DESTROY event from this.remove, but
    //     addHandler subscribed this.onChildDestroyed: every child taken out without being destroyed
    //     keeps a listener, and one added back gets another (Phaser 3.90's 7b; log225: ~1,200 per
    //     icon after 16 minutes on the starter screen, each removal then copying them all). The
    //     listener addHandler made is taken off with the child. The stale ones only ever ran when the
    //     child was destroyed: onChildDestroyed once per stale listener, for a child no longer in the list.
    //     Phaser 4.3 fixed it (its removeHandler takes off onChildDestroyed).
    const GOE = GO.Events, origRemoveHandler = ContainerP.removeHandler;
    if (!String(origRemoveHandler).includes("onChildDestroyed")) {
      ContainerP.removeHandler = function (child) {
        if (child && typeof child.off === "function") child.off(GOE.DESTROY, this.onChildDestroyed, this);
        return origRemoveHandler.call(this, child);
      };
    }

    // 8e. Utils.Array.Remove / RemoveAt (Container.remove, Structs.List): Phaser shifts the rest of the
    //     array down in a JS loop (SpliceOne); native splice does the same shift in C. The renderer's
    //     wrapper lists (one entry per texture) are only walked as a whole (context restore), so a
    //     deleted entry swaps with the last; the framebuffer stack keeps its order.
    const origArrRemove = AU.Remove, origRemoveAt = AU.RemoveAt;
    AU.Remove = function (array, item, callback, context) {
      if (Array.isArray(item)) return origArrRemove.apply(this, arguments);
      const i = array.indexOf(item);
      if (i === -1) return null;
      array.splice(i, 1);
      if (callback) callback.call(context === undefined ? array : context, item);
      return item;
    };
    AU.RemoveAt = function (array, index, callback, context) {
      if (!(index >= 0 && index < array.length)) return origRemoveAt.apply(this, arguments); // throws
      const item = array.splice(index, 1)[0];
      if (callback) callback.call(context === undefined ? array : context, item);
      return item;
    };
    const unordered = (array, item) => {
      const i = array.indexOf(item);
      if (i === -1) return;
      const last = array.pop();
      if (i < array.length) array[i] = last;
    };
    WRP.deleteTexture = function (t) {
      if (!t) return;
      unordered(this.glTextureWrappers, t);
      t.destroy();
      return this;
    };
    for (const [name, list] of [["deleteFramebuffer", "glFramebufferWrappers"], ["deleteProgram", "glProgramWrappers"], ["deleteBuffer", "glBufferWrappers"]]) {
      WRP[name] = function (w) {
        if (w) {
          unordered(this[list], w);
          w.destroy();
        }
        return this;
      };
    }

    // 8f. TextStyle.setStyle: every Text builds a TextStyle, which reads ~26 settings through
    //     GetAdvancedValue -> GetValue (two generic calls each, dotted paths split every time) and
    //     measures the font's ascent and descent on a pooled canvas. The same logic with the paths
    //     split once, and the metrics remembered per font and test string (cleared when a font loads).
    const STYLE_PATHS = {
      fontFamily: "fontFamily", fontSize: "fontSize", fontStyle: "fontStyle", backgroundColor: "backgroundColor",
      color: "color", stroke: "stroke", strokeThickness: "strokeThickness", shadowOffsetX: "shadow.offsetX",
      shadowOffsetY: "shadow.offsetY", shadowColor: "shadow.color", shadowBlur: "shadow.blur", shadowStroke: "shadow.stroke",
      shadowFill: "shadow.fill", align: "align", maxLines: "maxLines", fixedWidth: "fixedWidth", fixedHeight: "fixedHeight",
      resolution: "resolution", rtl: "rtl", testString: "testString", baselineX: "baselineX", baselineY: "baselineY",
      wordWrapWidth: "wordWrap.width", wordWrapCallback: "wordWrap.callback", wordWrapCallbackScope: "wordWrap.callbackScope",
      wordWrapUseAdvanced: "wordWrap.useAdvancedWrap",
    };
    let STYLE_MAP = null;
    try {
      // the defaults from a TextStyle built by Phaser's own code (so they are this build's)
      const probe = new GO.TextStyle({ updateText() { return this; } }, {});
      const keys = Object.keys(probe.toJSON()).filter((k) => k !== "metrics");
      if (keys.length === Object.keys(STYLE_PATHS).length && keys.every((k, i) => Object.keys(STYLE_PATHS)[i] === k)) {
        STYLE_MAP = keys.map((k) => {
          const path = STYLE_PATHS[k];
          const parts = path.includes(".") ? path.split(".") : null;
          return { k, path, parts, top: parts ? parts[0] : path, def: probe[k], raw: k === "wordWrapCallback" || k === "wordWrapCallbackScope" };
        });
      }
    } catch (e) { STYLE_MAP = null; }
    // Phaser's GetValue(source, path, def) for a dotted or plain path.
    function getValue(e, path, parts, def) {
      if (!e || typeof e === "number") return def;
      if (e.hasOwnProperty(path)) return e[path];
      if (!parts) return def;
      let a = e;
      for (let i = 0; i < parts.length; i++) {
        if (a && a.hasOwnProperty(parts[i])) a = a[parts[i]];
        else return def;
      }
      return a;
    }
    const RND = P.Math.RND;
    // Phaser's GetAdvancedValue.
    function getAdvanced(e, path, parts, def) {
      const a = getValue(e, path, parts, null);
      if (a === null) return def;
      if (Array.isArray(a)) return RND.pick(a);
      if (typeof a === "object") {
        if (a.hasOwnProperty("randInt")) return RND.integerInRange(a.randInt[0], a.randInt[1]);
        if (a.hasOwnProperty("randFloat")) return RND.realInRange(a.randFloat[0], a.randFloat[1]);
      } else if (typeof a === "function") return a(path);
      return a;
    }
    const metricsCache = new Map();
    let metricsGen = -1;
    const noop = function () { return this; };
    // MeasureText(style) is internal to Phaser; TextStyle.update(true) runs it (and then the
    // parent's updateText, switched off here).
    function measureFont(style) {
      if (metricsGen !== (rt.fontGeneration | 0)) { metricsCache.clear(); metricsGen = rt.fontGeneration | 0; }
      const key = style._font + "\u0001" + style.testString;
      const hit = metricsCache.get(key);
      if (hit) { setupStats.metricsHits++; return { ascent: hit.ascent, descent: hit.descent, fontSize: hit.fontSize }; }
      const p = style.parent, own = Object.prototype.hasOwnProperty.call(p, "updateText"), saved = p.updateText;
      p.updateText = noop;
      try { style.update(true); } finally { if (own) p.updateText = saved; else delete p.updateText; }
      const m = style.metrics;
      metricsCache.set(key, { ascent: m.ascent, descent: m.descent, fontSize: m.fontSize });
      return m;
    }
    rt.fp4MetricsClear = () => metricsCache.clear(); // tests
    if (STYLE_MAP) {
      const origSetStyle = TSP.setStyle;
      // Every setting's default assigned in one go (they are plain values).
      const setDefaults = STYLE_MAP.every((s) => s.def === null || typeof s.def !== "object" && typeof s.def !== "function" && s.def !== undefined) ?
        new Function("s", STYLE_MAP.map((s) => "s." + s.k + " = " + JSON.stringify(s.def) + ";").join("\n")) :
        (o) => { for (const s of STYLE_MAP) o[s.k] = s.def; };
      // The settings a config can change: a key it doesn't have gives the default (or the current
      // value), as Phaser's GetValue only reads own properties, but fontSize is also read inherited.
      // The game's configs have a few of the ~26 keys, in a handful of combinations.
      const entryLists = new Map();
      const onlySize = STYLE_MAP.filter((s) => s.k === "fontSize");
      const entriesOf = (e) => {
        if (!e || (typeof e !== "object" && typeof e !== "function")) return onlySize;
        const names = Object.getOwnPropertyNames(e), key = names.join();
        let list = entryLists.get(key);
        if (!list) {
          const own = new Set(names);
          list = STYLE_MAP.filter((s) => s.k === "fontSize" || own.has(s.top) || own.has(s.path));
          if (entryLists.size > 200) entryLists.clear();
          entryLists.set(key, list);
        }
        return list;
      };
      rt.fp4OrigSetStyle = origSetStyle; // tests
      TSP.setStyle = function setStyle(e, t, n) {
        if (rt.fastStyle === false) return origSetStyle.apply(this, arguments);
        setupStats.styles++;
        if (t === undefined) t = true;
        if (n === undefined) n = false;
        if (n) setDefaults(this);
        const set = entriesOf(e);
        for (let i = 0; i < set.length; i++) {
          const s = set[i], c = this[s.k];
          if (s.raw) this[s.k] = getValue(e, s.path, s.parts, c);
          else if (e && s.k === "fontSize" && typeof e.fontSize === "number") this[s.k] = e.fontSize.toString() + "px";
          else this[s.k] = getAdvanced(e, s.path, s.parts, c);
        }
        const font = getValue(e, "font", null, null);
        if (font !== null) this.setFont(font, false);
        this._font = [this.fontStyle, this.fontSize, this.fontFamily].join(" ").trim();
        const fill = getValue(e, "fill", null, null);
        if (fill !== null) this.color = fill;
        const d = getValue(e, "metrics", null, false);
        if (d) this.metrics = { ascent: getValue(d, "ascent", null, 0), descent: getValue(d, "descent", null, 0), fontSize: getValue(d, "fontSize", null, 0) };
        else if (t || !this.metrics) this.metrics = measureFont(this);
        return t ? this.parent.updateText() : this.parent;
      };
    }

    // 8g. Utils.String.UUID (a texture key for every Text): its String.replace with a callback
    //     answered in C (src/fastpath.c replaceWrap), only while UUID still uses that template.
    if (N.replaceWrap && !rt.uuidWrap && /xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx/.test(String(P.Utils.String.UUID))) {
      const wrapped = N.replaceWrap(String.prototype.replace);
      Object.defineProperty(String.prototype, "replace", { value: wrapped, writable: true, configurable: true, enumerable: false });
      rt.uuidWrap = true;
    }
  }

  // 5. Draws: WebGLRenderer.drawElements in C (src/fastpath4.c): the drawing context's state
  //    (WebGLGlobalWrapper.update, ~40 fields compared through ~30 small functions), the program
  //    (with group 1's bind), the VAO and the texture units, then the draw. ~26 us of JS per draw on
  //    the desktop, 20-30 draws per battle frame (1.1.14). When one of the objects' functions isn't
  //    Phaser's (replaced or wrapped) the draw runs Phaser's code.
  function drawJSOnly() {} // (group 5 not installed: no renderer has this one)
  const RP = W.WebGLRenderer && W.WebGLRenderer.prototype, DCP = W.DrawingContext && W.DrawingContext.prototype;
  const GWP = W.Wrappers.WebGLGlobalWrapper && W.Wrappers.WebGLGlobalWrapper.prototype;
  const TUP = W.Wrappers.WebGLTextureUnitsWrapper && W.Wrappers.WebGLTextureUnitsWrapper.prototype;
  const VAOP = W.Wrappers.WebGLVAOWrapper && W.Wrappers.WebGLVAOWrapper.prototype;
  let drawPair = { js: drawJSOnly, fast: drawJSOnly };
  if (N.p4Draw && RP && DCP && GWP && TUP && VAOP) {
    const drawJS = RP.drawElements;
    const drawElements = function drawElements(drawingContext, textures, program, vao, count, offset, topology) {
      if (!N.p4Draw(this, drawingContext, textures, program, vao, count, offset, topology))
        drawJS.call(this, drawingContext, textures, program, vao, count, offset, topology);
    };
    // WebGLGlobalWrapper.update's parts, which src/fastpath4.c follows step by step.
    const gwShapes = {updateBindings: "f188505", updateBindingsActiveTexture: "f870fb6e",
      updateBindingsArrayBuffer: "ac1dc83c", updateBindingsElementArrayBuffer: "2e54081a",
      updateBindingsFramebuffer: "2fee37f3", updateBindingsProgram: "67bb794f",
      updateBindingsRenderbuffer: "8e75a5ba", updateBlend: "7a09aab6", updateBlendColor: "312249e6",
      updateBlendEnabled: "453ca392", updateBlendEquation: "640307c2", updateBlendFunc: "8131a196",
      updateColorClearValue: "f2439a80", updateColorWritemask: "8d8f01a1", updateCullFace: "b173444b",
      updateDepthTest: "c8c7276b", updateScissor: "2eccf65f", updateScissorBox: "fe489fd8",
      updateScissorEnabled: "fe1c116b", updateStencil: "e5a5adc4", updateStencilClear: "2811657f",
      updateStencilEnabled: "62fdef31", updateStencilFunc: "4dff3d13", updateStencilOp: "1b70f4f7",
      updateStencilWriteMask: "c0021b0e", updateTexturing: "b3555aaf", updateTexturingFlipY: "dfb8f1ef",
      updateTexturingPremultiplyAlpha: "ab51f1f1", updateVAO: "a77838c5|b4c82515", updateViewport: "a9df7674" };
    const before = groups.length;
    offer("draws", [
      [drawJS, "edc280a8", "WebGLRenderer.drawElements"], [DCP.beginDraw, "fa5686c3", "DrawingContext.beginDraw"],
      [TUP.bind, "8d8e0d95", "WebGLTextureUnitsWrapper.bind"], [TUP.bindUnits, "3fa38f63", "WebGLTextureUnitsWrapper.bindUnits"],
      [TUP.unbindTexture, "c2e09860", "WebGLTextureUnitsWrapper.unbindTexture"], [VAOP.bind, "13bbfd9f", "WebGLVAOWrapper.bind"],
      [GWP.update, "b9845244", "WebGLGlobalWrapper.update"],
      ...Object.keys(gwShapes).map((k) => [GWP[k], gwShapes[k], "WebGLGlobalWrapper." + k]),
    ], [[RP, "drawElements", drawElements]]);
    if (groups.length > before) {
      drawPair = { js: drawJS, fast: drawElements };
      N.p4DrawSetup({
        beginDraw: DCP.beginDraw, update: GWP.update, unbindTexture: TUP.unbindTexture, bindUnits: TUP.bindUnits,
        tuBind: TUP.bind, vaoBind: VAOP.bind, programBind: fastBind, processRequest: WPW._processUniformRequest, mapEach: MapP.each,
      });
    }
  }

  // 15. Batch flushes (Phaser 4.3; group 3 is 4.2.1's): BatchHandlerQuad.run with the batch entries,
  //     texture count, program lookup, uniforms, vertex upload and draws it makes, in C
  //     (src/fastpath4.c "batch flushes"). Most of the game's sprites are a batch of their own: 29% of
  //     a battle frame's JS on the console (log338). The game's batch handlers override some of these
  //     and call them as super: their versions are called as Phaser calls them. The programs of the
  //     last few configurations are kept, not only the last one's.
  const BUFP = W.Wrappers.WebGLBufferWrapper && W.Wrappers.WebGLBufferWrapper.prototype;
  if (N.p4FlushSetup && ownCache && SPF && BUFP && RP && GWP) {
    const js = {
      run: BHQ.run, pushCurrentBatchEntry: BHQ.pushCurrentBatchEntry, finalizeTextureCount: BHQ.finalizeTextureCount,
      getCurrentProgramSuite: PMP.getCurrentProgramSuite, setupUniforms: BHQ.setupUniforms,
      setupTextureUniforms: BHQ.setupTextureUniforms, setUniform: PMP.setUniform,
      runBegin: RNP.onRunBegin, runEnd: RNP.onRunEnd, applyUniforms: PMP.applyUniforms, applyUniformsFast: fastApply,
      wpwSetUniform: WPW.setUniform, mapSet: MapP.set, mapHas: MapP.has, drawElementsFast: drawPair.fast, drawElements: drawPair.js,
      bufferUpdate: BUFP.update, bufferBind: BUFP.bind, updateBindingsArrayBuffer: GWP.updateBindingsArrayBuffer,
      setProjFromCtx: RP.setProjectionMatrixFromDrawingContext, setProj: RP.setProjectionMatrix,
    };
    const before = groups.length;
    offer("flushes", [
      [js.run, "8e03ccc2", "BatchHandlerQuad.run"],
      [js.pushCurrentBatchEntry, "da51ef42", "BatchHandlerQuad.pushCurrentBatchEntry"],
      [js.finalizeTextureCount, "4780dcc7", "BatchHandlerQuad.finalizeTextureCount"],
      [js.getCurrentProgramSuite, "ce61f436", "ProgramManager.getCurrentProgramSuite"],
      [js.setupUniforms, "a11cd8f7", "BatchHandlerQuad.setupUniforms"],
      [js.setupTextureUniforms, "4fd8eb51", "BatchHandlerQuad.setupTextureUniforms"],
      [js.setUniform, "e993bda4", "ProgramManager.setUniform"],
      [js.runBegin, "811c9dc5", "RenderNode.onRunBegin"],
      [js.runEnd, "811c9dc5", "RenderNode.onRunEnd"],
      [js.bufferUpdate, "aa09a975", "WebGLBufferWrapper.update"],
      [js.bufferBind, "2aaceee9", "WebGLBufferWrapper.bind"],
      [js.updateBindingsArrayBuffer, "ac1dc83c", "WebGLGlobalWrapper.updateBindingsArrayBuffer"],
      [js.setProjFromCtx, "4d9a1652", "WebGLRenderer.setProjectionMatrixFromDrawingContext"],
      [js.setProj, "ac11289d", "WebGLRenderer.setProjectionMatrix"],
      [SPF.getKey, "8e07bb3a", "ShaderProgramFactory.getKey"], [SPF.getBaseKey, "34be138c", "ShaderProgramFactory.getBaseKey"],
    ], []);
    if (groups.length > before) {
      const n = N.p4FlushSetup(js), swaps = groups[groups.length - 1].swaps;
      for (const k of ["run", "pushCurrentBatchEntry", "finalizeTextureCount", "setupUniforms", "setupTextureUniforms"]) swaps.push([BHQ, k, js[k], n[k]]);
      for (const k of ["getCurrentProgramSuite", "setUniform"]) swaps.push([PMP, k, js[k], n[k]]);
    }
  }

  // 9. Tweens (Phaser 3.90's fast path 19, js/fastpath.js; src/fastpath.c "tweens"): Tween.update
  //    and a running tween's data playing forward or backward stepped in C (the ease for Linear,
  //    Sine and Cubic computed there, others called; onUpdate only when someone listens). Starting,
  //    finishing, repeats, yoyos, holds, delays and destroyed targets stay in Phaser's code, whose
  //    code for the rest is 3.90's. The tween manager was 76% of a battle frame's update on the
  //    Vita (log316, 1.1.23).
  const TWS = P.Tweens, E = P.Math && P.Math.Easing;
  if (N.tweenSetup && TWS && TWS.Tween && TWS.TweenData && TWS.Events && TWS.States && E && E.Sine && E.Cubic) {
    const S = TWS.States, TWP = TWS.Tween.prototype, TDP = TWS.TweenData.prototype;
    const eases = [E.Linear, E.Sine.In, E.Sine.Out, E.Sine.InOut, E.Cubic.In, E.Cubic.Out, E.Cubic.InOut];
    // The formulas src/fastpath.c computes for these, compared by value (their code is too short
    // for a shape to tell them apart).
    const want = [(v) => v, (v) => v === 0 ? 0 : v === 1 ? 1 : 1 - Math.cos(v * Math.PI / 2),
      (v) => v === 0 ? 0 : v === 1 ? 1 : Math.sin(v * Math.PI / 2), (v) => v === 0 ? 0 : v === 1 ? 1 : 0.5 * (1 - Math.cos(Math.PI * v)),
      (v) => v * v * v, (v) => --v * v * v + 1, (v) => (v *= 2) < 1 ? 0.5 * v * v * v : 0.5 * ((v -= 2) * v * v + 2)];
    const at = [0, 0.1, 0.25, 1 / 3, 0.5, 0.7, 0.99, 1];
    const easesSame = eases.every((f, i) => typeof f === "function" && at.every((v) => Object.is(f(v), want[i](v))));
    if (!easesSame) misfit("tweens", "Phaser's eases changed");
    // (the C code reads the states as these numbers)
    else if (S.PLAYING_FORWARD === 5 && S.PLAYING_BACKWARD === 6 && S.COMPLETE === 9 && S.ACTIVE === 21 && S.PENDING_REMOVE === 25) {
      offer("tweens", [
        [TWP.update, "841f6640", "Tween.update"], [TDP.update, "c095ed7e|e1996af7", "TweenData.update"],
        [TDP.dispatchEvent, "f279074c", "TweenData.dispatchEvent"],
      ], [[TWP, "update", N.tweenSetup(TWP.update, eases, TWS.Events.TWEEN_UPDATE, TDP.update)]]);
    } else misfit("tweens", "Phaser's tween states changed");
  }

  // 10. Covered objects (Phaser 3.90's fast path 20, js/fastpath.js): PokeRogue's menus (party,
  //     summary, starter select, egg gacha and list...) are screen-filling opaque images over the
  //     battle, which goes on being drawn underneath: JS and GPU work for pixels the menu paints
  //     over (log319: the party screen at ~20 fps, GPU 30-36 ms a frame). When a top-level child of
  //     the scene holds an image that covers the whole camera view and hides what is under it
  //     (alpha 1 down its containers, normal blending, Phaser's own render nodes, multiply tint, no
  //     lighting, mask, filters, rotation or crop, every texel of its frame at alpha 255 by
  //     src/gl.c's map), the top-level children before it aren't drawn. Of those, the interactive
  //     ones still go in the camera's render list, in drawing order (the input plugin orders the
  //     objects under the pointer by it). The image is looked for every COVER_SEARCH frames (a
  //     menu's first frames are drawn in full) and checked again every frame. PKR_FP4_covers=0 or
  //     PKR_COVER=0 in localStorage: off.
  const alphaBox = N.alphaBox, TMC = GO.Components.TransformMatrix;
  const camNode = W.RenderNodes && W.RenderNodes.Camera && W.RenderNodes.Camera.prototype;
  const IPP = P.Input && P.Input.InputPlugin && P.Input.InputPlugin.prototype;
  let coverOff = false;
  try { coverOff = g.localStorage.getItem("PKR_COVER") === "0"; } catch (e) { /* keep */ }
  if (alphaBox && RP && camNode && IPP && P.Geom && P.Geom.Rectangle && !coverOff) {
    const renderJS = RP.render, COVER_SEARCH = 30;
    const coverStats = { frames: 0, skipped: 0 };
    rt.coverStats = () => Object.assign({}, coverStats);
    const tmpA = new TMC(), tmpB = new TMC(), tmpRect = new P.Geom.Rectangle();
    const frameOpaque = (frame) => {
      if (frame._pkrOpaque !== undefined) return frame._pkrOpaque;
      const tex = frame.source && frame.source.glTexture;
      if (!tex || !tex.webGLTexture) return false;
      const b = alphaBox(tex.webGLTexture, frame.cutX, frame.cutY, frame.cutWidth, frame.cutHeight);
      return (frame._pkrOpaque = !!(b && b[4]) && !frame.rotated);
    };
    const own = (o) => { // drawn by Phaser's own render nodes
      const c = o.customRenderNodes;
      if (c) for (const k in c) if (c[k]) return false;
      return true;
    };
    const filtered = (o) => {
      const f = o.filters;
      return !!f && (f.internal.getActive().length > 0 || f.external.getActive().length > 0);
    };
    // What doesn't change while an object keeps its frame: kept on it (_pkrCov*).
    const coverKind = (o) => {
      const f = o.frame;
      if (o._pkrCovF === f) return o._pkrCovOk;
      const t = o.type;
      const ok = (t === "Image" || t === "Sprite" || t === "NineSlice") && !!f && f.cutWidth >= 64 && f.cutHeight >= 64 && frameOpaque(f);
      // a frame whose texture isn't uploaded yet gets judged again
      if (ok || (f && f._pkrOpaque !== undefined) || t !== "Image" && t !== "Sprite" && t !== "NineSlice") o._pkrCovF = f, o._pkrCovOk = ok;
      return ok;
    };
    // o hides everything drawn before it by this camera (see above).
    const covers = (o, camera) => {
      if (!coverKind(o) || !o.scene || !o.willRender(camera) || o.mask || filtered(o) || !own(o) || o.isCropped ||
          o.blendMode !== 0 || (o.tintMode !== undefined && o.tintMode !== 0) || o.lighting) return false;
      if (o.alphaTopLeft !== undefined ? !(o._alphaTL === 1 && o._alphaTR === 1 && o._alphaBL === 1 && o._alphaBR === 1) : o.alpha !== 1) return false;
      for (let p = o.parentContainer; p; p = p.parentContainer)
        if (!p.willRender(camera) || p.alpha !== 1 || (p.blendMode !== -1 && p.blendMode !== 0) || p.mask || filtered(p)) return false;
      const m = o.getWorldTransformMatrix(tmpA, tmpB);
      if (Math.abs(m.b) > 1e-9 || Math.abs(m.c) > 1e-9) return false;
      const b = o.getBounds(tmpRect), v = camera.worldView;
      // off whole pixels, pixel rounding may move it by up to one
      const tol = Number.isInteger(b.x) && Number.isInteger(b.y) ? 0 : 1;
      return b.x <= v.x - tol && b.y <= v.y - tol && b.x + b.width >= v.x + v.width + tol && b.y + b.height >= v.y + v.height + tol;
    };
    // The last cover in drawing order: the top of a reverse walk.
    const findCover = (list, camera) => {
      for (let i = list.length - 1; i >= 0; i--) {
        const o = list[i];
        if (!o.willRender(camera)) continue;
        if (o.type === "Container" && o.list) {
          if (o.mask || filtered(o)) continue; // (what it holds is drawn through them)
          const c = findCover(o.list, camera);
          if (c) return c;
        } else if (covers(o, camera)) return o;
      }
      return null;
    };
    // What the renderer adds to the render list, for the children not drawn.
    const listSkipped = (list, camera) => {
      for (let i = 0; i < list.length; i++) {
        const o = list[i];
        if (!o.willRender(camera)) continue;
        camera.addToRenderList(o);
        if (o.type === "Container" && o.list) listSkipped(o.list, camera);
      }
    };
    // Only the input plugin reads the render list (sortGameObjects: which of the objects under a
    // pointer is on top, by their order in it), so of the children not drawn only the interactive
    // ones need to be there, in drawing order.
    const listInteractive = (scene, children, k, camera) => {
      const inp = scene.sys.input, il = inp && inp._list;
      if (!Array.isArray(il)) {
        for (let i = 0; i < k; i++) {
          camera.addToRenderList(children[i]);
          if (children[i].type === "Container" && children[i].list) listSkipped(children[i].list, camera);
        }
        return;
      }
      let found = null;
      for (let j = 0; j < il.length; j++) {
        const o = il[j];
        if (!o.willRender(camera)) continue;
        const path = [];
        let top = o, ok = true;
        while (top.parentContainer) {
          const p = top.parentContainer;
          if (!p.willRender(camera)) { ok = false; break; }
          path.push(p.list.indexOf(top));
          top = p;
        }
        if (!ok) continue;
        const t = children.indexOf(top);
        if (t < 0 || t >= k) continue;
        path.push(t);
        (found || (found = [])).push([path.reverse(), o]);
      }
      if (!found) return;
      if (found.length > 1) found.sort((a, b) => {
        const p = a[0], q = b[0];
        for (let i = 0; i < p.length && i < q.length; i++) if (p[i] !== q[i]) return p[i] - q[i];
        return p.length - q.length; // a container before what it holds
      });
      for (let i = 0; i < found.length; i++) camera.addToRenderList(found[i][1]);
    };
    const render = function render(scene, children, camera) {
      if (this.contextLost || !Array.isArray(children) || children.length < 2 || camera.scrollX !== 0 || camera.scrollY !== 0 ||
          camera.alpha !== 1 || camera.rotation !== 0 || camera.mask || camera.forceComposite || filtered(camera))
        return renderJS.call(this, scene, children, camera);
      let c = camera._pkrCover;
      if (c && (c.scene !== scene || !covers(c, camera))) c = null;
      if (!(camera._pkrCoverIn > 0)) {
        camera._pkrCoverIn = COVER_SEARCH;
        c = findCover(children, camera);
      }
      camera._pkrCoverIn--;
      camera._pkrCover = c;
      if (!c) return renderJS.call(this, scene, children, camera);
      let top = c;
      while (top.parentContainer) top = top.parentContainer;
      const k = children.indexOf(top);
      if (k <= 0) return renderJS.call(this, scene, children, camera);
      coverStats.frames++;
      coverStats.skipped += k;
      listInteractive(scene, children, k, camera);
      return renderJS.call(this, scene, children.slice(k), camera);
    };
    offer("covers", [
      [renderJS, "724712b1", "WebGLRenderer.render"], [camNode.run, "4e1d9788", "RenderNodes.Camera.run"],
      [CamP.preRender, "c01bd2a6|47513e86", "Camera.preRender"], [BaseCamP.addToRenderList, "1cf57af1", "BaseCamera.addToRenderList"],
      [IPP.sortGameObjects, "bb42ca17", "InputPlugin.sortGameObjects"],
    ], [[RP, "render", render]]);
    rt.coverFind = (list, camera) => findCover(list, camera); // probes
  }

  // 11. Trimmed quads (Phaser 3.90's, js/fastpath.js; src/fastpath4.c try_trim): a large, mostly
  //     transparent image (the arena's ground layers: 1920x792 on screen, 5-13% visible) is drawn as
  //     the part of its quad that can have visible texels. Decided here once per batch handler (its
  //     shader must draw a transparent texel as nothing: Phaser's BatchHandlerQuad, or the game's
  //     FieldSpriteBatchHandler while its shader addition is the one checked, which changes a colour
  //     only where alpha > 0) and once per frame (its box of visible texels by src/gl.c's map, when
  //     under 80% of it; Phaser 4 samples textures uploaded flipped, which the map says).
  //     localStorage PKR_TRIM=0: off.
  let trimFn = null;
  if (N.p4TrimSetup && alphaBox && renderOn) {
    let trimOff = false;
    try { trimOff = g.localStorage.getItem("PKR_TRIM") === "0"; } catch (e) { /* keep */ }
    const BHQClass = W.RenderNodes.BatchHandlerQuad;
    const hash = (t) => {
      let h = 0x811c9dc5;
      for (let i = 0; i < t.length; i++) h = Math.imul(h ^ t.charCodeAt(i), 16777619);
      return (h >>> 0).toString(16);
    };
    const FIELD_PROCESS = ["608f08e"]; // the game's FieldSpriteEffects fragmentProcess (2026-12-12): only touches alpha > 0, from the pixel's own uv
    const handlerOk = (bh) => {
      if (bh.constructor === BHQClass) return true;
      if (bh.name !== "FieldSpriteBatchHandler" || !bh.programManager) return false;
      const a = bh.programManager.getAddition && bh.programManager.getAddition("FieldSpriteEffects");
      const fp = a && a.additions && a.additions.fragmentProcess;
      if (typeof fp !== "string") return false;
      const ok = FIELD_PROCESS.includes(hash(fp));
      if (!ok) N.log("[fastpath4] trim: the game's field shader changed (" + hash(fp) + "); its sprites are drawn whole");
      if (!ok && rt.compat) rt.compat.add("sprites without their empty edges", "js/fastpath4.js trim: the field shader is " + hash(fp));
      return ok;
    };
    const trimInfo = (bh, frame) => {
      if (bh._pkrTrim === undefined) bh._pkrTrim = handlerOk(bh);
      if (frame._pkrTrim !== undefined) return;
      let t = false;
      const tex = frame.source && frame.source.glTexture, w = frame.cutWidth, h = frame.cutHeight;
      if (tex && tex.webGLTexture && !frame.rotated && w >= 32 && h >= 32) {
        const b = alphaBox(tex.webGLTexture, frame.cutX, frame.cutY, w, h);
        // under 80% of the frame: worth the four extra multiplications. Rows count from the
        // image's bottom, as Phaser 4's quad (P0 to P1) and v run on its flipped upload
        // (tests/phaser4 checks it on an image whose box isn't symmetric)
        if (b && b[5] && (b[2] - b[0]) * (b[3] - b[1]) < 0.8 * w * h) t = [b[0] / w, 1 - b[3] / h, b[2] / w, 1 - b[1] / h];
      }
      frame._pkrTrim = t;
    };
    if (trimOff) N.log("[fastpath4] trim: off (localStorage)");
    else trimFn = trimInfo;
    rt.trimInfo = trimInfo; // tests
  }

  // 12. eventemitter3's emit in C (Phaser 3.90's fast path 17; src/fastpath.c js_ee_emit, the same
  //     calls in the same order). Phaser 4.3's emit is the same code; ~20 events per battle frame.
  //     Only while events are stored under plain names (the native emit looks them up so).
  let EEP = P.Events && P.Events.EventEmitter && P.Events.EventEmitter.prototype;
  while (EEP && !Object.prototype.hasOwnProperty.call(EEP, "emit")) EEP = Object.getPrototypeOf(EEP);
  if (EEP && N.emitSetup) {
    let plain = false;
    try { const ee = new P.Events.EventEmitter(); ee.on("x", () => {}); plain = !!(ee._events && ee._events.x); } catch (e) { /* no */ }
    if (plain) {
      const nat = N.emitSetup([]); // no empty listeners to skip: Phaser 4 has no WebGLPipeline
      offer("emit", [[EEP.emit, "121ba79b", "EventEmitter.emit"]], [[EEP, "emit", nat]]);
      rt.emitSwap = [[EEP, "emit", EEP.emit, nat]]; // scripts/probe_verify_emit.js
    }
  }

  // 13. The input plugin's object list (Phaser 3.90's fast path 21; Phaser 4.3's preUpdate is the
  //     same code, its queueForInsertion first takes the object out of the pending removals): an object made interactive is queued only if it isn't
  //     in the pending list or the list, each checked with indexOf, and each one removed is found
  //     with indexOf and spliced out; the game's item bar remakes its ~46 interactive icons at every
  //     item change, over a list of hundreds (~250 ms on the Vita, log209). Here membership is kept
  //     in sets (rebuilt whenever something else changed the arrays, or the group was switched) and
  //     removals done in one pass; the lists, their order and the clear() calls are Phaser's.
  const IPL = P.Input && P.Input.InputPlugin && P.Input.InputPlugin.prototype, IEV = P.Input && P.Input.Events;
  let inputEpoch = 0;
  if (IPL && IEV && IEV.PRE_UPDATE) {
    const sets = (p) => {
      let s = p._pkrSets;
      if (!s || s.epoch !== inputEpoch) {
        if (!s) Object.defineProperty(p, "_pkrSets", { value: null, writable: true });
        p._pkrSets = s = { epoch: inputEpoch, list: null, listLen: -1, pendArr: null, pendLen: -1 };
      }
      if (s.list !== p._list || s.listLen !== p._list.length) s.list = p._list, s.listLen = p._list.length, s.inList = new Set(p._list);
      if (s.pendArr !== p._pendingInsertion || s.pendLen !== p._pendingInsertion.length)
        s.pendArr = p._pendingInsertion, s.pendLen = p._pendingInsertion.length, s.pend = new Set(p._pendingInsertion);
      return s;
    };
    const queueForInsertion = function queueForInsertion(child) {
      // Phaser 4.3: one queued for removal this frame and made interactive again stays
      const rm = this._pendingRemoval, at = rm.indexOf(child);
      if (at > -1) rm.splice(at, 1);
      const s = sets(this);
      if (!s.pend.has(child) && !s.inList.has(child)) {
        this._pendingInsertion.push(child);
        s.pend.add(child), s.pendLen++;
      }
      return this;
    };
    const preUpdate = function preUpdate() {
      this.pluginEvents.emit(IEV.PRE_UPDATE);
      const removeList = this._pendingRemoval, insertList = this._pendingInsertion;
      if (removeList.length === 0 && insertList.length === 0) return;
      const s = sets(this);
      let current = this._list;
      if (removeList.length) {
        const gone = new Set(), cleared = [];
        for (let i = 0; i < removeList.length; i++) {
          const o = removeList[i];
          if (s.inList.has(o) && !gone.has(o)) gone.add(o), cleared.push(o);
        }
        if (gone.size) {
          current = current.filter((o) => !gone.has(o));
          for (const o of gone) s.inList.delete(o);
          for (let i = 0; i < cleared.length; i++) this.clear(cleared[i], true);
        }
        this._pendingRemoval.length = 0;
      }
      const inserted = insertList.splice(0);
      this._list = current.concat(inserted);
      for (let i = 0; i < inserted.length; i++) s.inList.add(inserted[i]);
      s.list = this._list, s.listLen = this._list.length;
      s.pend = new Set(), s.pendArr = this._pendingInsertion, s.pendLen = 0;
    };
    offer("inputList", [
      [IPL.preUpdate, "abdffa88", "InputPlugin.preUpdate"], [IPL.queueForInsertion, "d2dda261", "InputPlugin.queueForInsertion"],
    ], [[IPL, "preUpdate", preUpdate], [IPL, "queueForInsertion", queueForInsertion]]);
  }

  // 14. DynamicTexture's first texture. Its TextureSource makes a GPU texture of the texture's size
  //     (TextureSource.init, as for any render texture), then the DynamicTexture constructor sets the
  //     source's glTexture to its drawing context's own texture, and nothing deletes the first one:
  //     it stays in renderer.glTextureWrappers, unreachable, until the game ends. The game's mask
  //     filters (FilterMask.updateDynamicTexture) each make a full-screen one, again and again: a
  //     desktop bot run had 9 leaked after 5 minutes; the console's textures grew 63 -> 98 MB in 17
  //     minutes (log326), past video RAM into the game's heap. Here the first texture is deleted at
  //     the moment the source's glTexture is set to another (an empty texture nothing drew into or
  //     holds); a source whose texture is never replaced keeps it.
  const TS = P.Textures && P.Textures.TextureSource && P.Textures.TextureSource.prototype;
  const DT = P.Textures && P.Textures.DynamicTexture;
  const dynStats = { made: 0, deleted: 0, mb: 0 };
  rt.dynTextureStats = dynStats; // tests
  //     Phaser 4.3 deletes it itself.
  const ownDelete = !!DT && /deleteTexture\(\w+\.source\.glTexture\)/.test(String(DT));
  if (ownDelete) notNeeded("dynTexture", "Phaser deletes the first texture itself");
  if (TS && DT && !ownDelete && typeof TS.init === "function") {
    const origInit = TS.init;
    const init = function init(game) {
      origInit.call(this, game);
      const first = this.glTexture, renderer = this.renderer;
      if (!this.isRenderTexture || !first || !renderer || !renderer.gl) return;
      dynStats.made++;
      const src = this;
      Object.defineProperty(src, "glTexture", {
        configurable: true, enumerable: true,
        get() { return first; },
        set(v) {
          Object.defineProperty(src, "glTexture", { value: v, writable: true, configurable: true, enumerable: true });
          if (v !== first) {
            dynStats.deleted++, dynStats.mb += (first.width * first.height * 4) / 1048576;
            renderer.deleteTexture(first);
            if (dynStats.deleted === 1 || dynStats.deleted % 25 === 0)
              N.log("[fastpath4] dynTexture: " + dynStats.deleted + " leftover first textures deleted (" + dynStats.mb.toFixed(0) + " MB as Phaser sizes them)");
          }
        },
      });
    };
    offer("dynTexture", [
      [TS.init, "762b9d11|13dade19", "TextureSource.init"], [DT, "4e133e22", "DynamicTexture"],
    ], [[TS, "init", init]]);
  }

  if (!fpOff) for (const name in WHAT) if (!settled.has(name) && !(name === "covers" && coverOff)) misfit(name, "not tried, something it is for is gone");

  let on = false;
  rt.fastpath4 = {
    groups,
    get on() { return on; },
    // Installs (true) or removes (false) all of them; tests switch them per frame.
    set(v) {
      on = !!v;
      textsOn = on;
      inputEpoch++; // group 13's sets: rebuilt from the arrays
      for (const gr of groups) for (const [o, k, orig, fast] of gr.swaps) o[k] = on ? fast : orig;
      if (renderOn) N.p4RenderEnable(on);
      if (trimFn) N.p4TrimSetup(on ? trimFn : null);
    },
  };
  N.log("[fastpath4] ready: " + (groups.map((gr) => gr.name).join(", ") || "none") + (trimFn ? " | trimmed quads" : ""));
})(globalThis);
