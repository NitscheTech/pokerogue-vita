// SPDX-License-Identifier: AGPL-3.0-only
// Faster rendering paths for Phaser 4 (written against 4.2.1, the game's since 2026-12) under QuickJS.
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
// 3. Batch flushes: the texture count and the program lookup remembered (1.1.13).
// 4. The update list: only sprites with a playing animation visited (Phaser 3.90's fast path 3).
// 5. Draws: WebGLRenderer.drawElements (GL state, program, VAO, texture units) in C (1.1.15).
// 6. Texts: drawn and uploaded when rendered, not at each change (Phaser 3.90's fast path 4, 1.1.22).
// 7. Animation removal listeners: a sprite's AnimationState in a set, not the manager's list (1.1.22).
// 8. Object setup: canvas pool, display list and container membership, array removal, text styles (1.1.23).
// 9. Tweens: the common case of Tween.update and TweenData.update in C (Phaser 3.90's fast path 19, 1.2.1).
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

  const groups = []; // { name, swaps: [[object, key, phaser's, fast]] }
  // checks: [[function, expected shape ("a|b": either, e.g. as published and as the game's bundler
  // folds it), label]]
  function offer(name, checks, swaps) {
    let off = false;
    try { off = g.localStorage.getItem("PKR_FP4_" + name) === "0"; } catch (e) { /* keep */ }
    const changed = checks.filter(([f, want]) => !want.split("|").includes(shape(f)));
    if (changed.length) {
      N.log("[fastpath4] " + name + ": Phaser's code changed (" + changed.map(([f, , l]) => l + " " + shape(f)).join(", ") + "); its own code runs");
      return;
    }
    if (off) { N.log("[fastpath4] " + name + ": off (localStorage)"); return; }
    groups.push({ name, swaps: swaps.map(([o, k, f]) => [o, k, o[k], f]) });
  }

  // 1. Uniforms.
  const WPW = W.Wrappers.WebGLProgramWrapper.prototype, PMP = W.ProgramManager.prototype;
  const MapP = P.Structs.Map.prototype;
  let fastBind = function notInstalled() {}; // group 5 binds programs in C when this is the bind
  if (N.p4BindUniforms) {
    const processRequest = WPW._processUniformRequest, wpwSetUniform = WPW.setUniform;
    const bindJS = WPW.bind, applyJS = PMP.applyUniforms;
    const bind = function bind() {
      const req = this.uniformRequests;
      if (this._processUniformRequest !== processRequest || req.each !== MapP.each) return bindJS.call(this);
      this.renderer.glWrapper.updateBindingsProgram(this.glState);
      N.p4BindUniforms(this, req.entries, this.renderer.gl, this.renderer.shaderSetters.constants);
      req.size = 0;
    };
    const applyUniforms = function applyUniforms(program) {
      const req = program.uniformRequests;
      if (program.setUniform !== wpwSetUniform || !req || req.set !== MapP.set || req.has !== MapP.has) return applyJS.call(this, program);
      req.size = N.p4ApplyUniforms(this.uniforms, req.entries, req.size);
    };
    offer("uniforms", [
      [bindJS, "f34c37f9", "WebGLProgramWrapper.bind"], [processRequest, "68eee205", "WebGLProgramWrapper._processUniformRequest"],
      [wpwSetUniform, "c10efb3", "WebGLProgramWrapper.setUniform"], [applyJS, "26ac88e8", "ProgramManager.applyUniforms"],
      [MapP.each, "82392df7", "Map.each"], [MapP.set, "36180364", "Map.set"], [MapP.has, "19b802a2", "Map.has"], [MapP.clear, "fb63b408", "Map.clear"],
    ], [[WPW, "bind", bind], [PMP, "applyUniforms", applyUniforms]]);
    fastBind = bind;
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
    N.log("[fastpath4] texts: drawn when rendered");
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
      [SQ.run, "7ceab4a5", "SubmitterQuad.run"], [SQ.setRenderOptions, "852287c7", "SubmitterQuad.setRenderOptions"],
      [BHQ.batch, "2361106a", "BatchHandlerQuad.batch"], [BHQ.updateRenderOptions, "c153660d", "BatchHandlerQuad.updateRenderOptions"],
      [BHQ.batchTextures, "da8a83d8", "BatchHandlerQuad.batchTextures"], [fns.texRun, "fbc5bf18", "TexturerImage.run"],
      [fns.trRun, "9235e69c", "TransformerImage.run"], [RNP.onRunBegin, "811c9dc5", "RenderNode.onRunBegin"], [RNP.onRunEnd, "811c9dc5", "RenderNode.onRunEnd"],
      [GOP.willRender, "af765324", "GameObject.willRender"], [GOP.willRoundVertices, "7d267a06", "GameObject.willRoundVertices"],
      [CamP.getViewMatrix, "6d2c7fd8", "Camera.getViewMatrix"], [BaseCamP.addToRenderList, "1cf57af1", "BaseCamera.addToRenderList"],
      [fns.spriteRender, "3d495fa9", "SpriteWebGLRenderer"], [fns.imageRender, "3d495fa9", "ImageWebGLRenderer"], [fns.textRender, "7f26556a", "TextWebGLRenderer"],
      [fns.containerJS, "21ad0f71", "ContainerWebGLRenderer"], [fns.renderStep, "8462466d", "RenderSteps.renderWebGLStep"],
      [C.Alpha.setAlpha, "5fafc27b", "Alpha.setAlpha"], [cornerGets[0], "e7f8b95a", "Alpha.alphaTopLeft"],
      [C.ScrollFactor.setScrollFactor, "cd8a8a52", "ScrollFactor.setScrollFactor"],
      [AS.setAlpha, "1c6d7117", "AlphaSingle.setAlpha"], [AS.alpha.set, "bf1acdd6", "AlphaSingle.alpha"], [AS.alpha.get, "d8816112", "AlphaSingle.alpha get"],
      [ctSetScrollFactor, "2c57683c", "Container.setScrollFactor"],
      [fns.nineJS, "477716f7", "NineSliceWebGLRenderer"], [fns.btJS, "460ee7bb", "BitmapTextWebGLRenderer"],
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
  if (SPF && PM_CHANGES.every((m) => typeof PMP[m] === "function")) {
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
      [ASP.update, "dfb7a30c", "AnimationState.update"], [ASP.destroy, "5f55fb5f", "AnimationState.destroy"],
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
  const AMP = P.Animations && P.Animations.AnimationManager && P.Animations.AnimationManager.prototype;
  const AEV = P.Animations && P.Animations.Events;
  if (ASP && AMP && AEV && AEV.REMOVE_ANIMATION && !fpOff && !Object.prototype.hasOwnProperty.call(AMP, "_pkrStates")) {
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
  const setupStats = { canvasTexturesSkipped: 0, styles: 0, metricsHits: 0, lazyCopies: 0 };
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
      [ContainerP.removeHandler, "1ddc47bd", "Container.removeHandler"],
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
    const GOE = GO.Events, origRemoveHandler = ContainerP.removeHandler;
    ContainerP.removeHandler = function (child) {
      if (child && typeof child.off === "function") child.off(GOE.DESTROY, this.onChildDestroyed, this);
      return origRemoveHandler.call(this, child);
    };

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
      rt.fp4OrigSetStyle = origSetStyle; // tests
      TSP.setStyle = function setStyle(e, t, n) {
        if (rt.fastStyle === false) return origSetStyle.apply(this, arguments);
        setupStats.styles++;
        if (t === undefined) t = true;
        if (n === undefined) n = false;
        // A key the config doesn't have gives the default (or the current value): Phaser's GetValue
        // only reads own properties. The game's configs have a few of the ~30 keys.
        const own = e && (typeof e === "object" || typeof e === "function") ? new Set(Object.getOwnPropertyNames(e)) : null;
        for (let i = 0; i < STYLE_MAP.length; i++) {
          const s = STYLE_MAP[i], c = n ? s.def : this[s.k];
          if (s.k !== "fontSize" && (!own || (!own.has(s.top) && !own.has(s.path)))) this[s.k] = c;
          else if (s.raw) this[s.k] = getValue(e, s.path, s.parts, c);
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
  const RP = W.WebGLRenderer && W.WebGLRenderer.prototype, DCP = W.DrawingContext && W.DrawingContext.prototype;
  const GWP = W.Wrappers.WebGLGlobalWrapper && W.Wrappers.WebGLGlobalWrapper.prototype;
  const TUP = W.Wrappers.WebGLTextureUnitsWrapper && W.Wrappers.WebGLTextureUnitsWrapper.prototype;
  const VAOP = W.Wrappers.WebGLVAOWrapper && W.Wrappers.WebGLVAOWrapper.prototype;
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
      [TUP.bind, "3cf82539", "WebGLTextureUnitsWrapper.bind"], [TUP.bindUnits, "3fa38f63", "WebGLTextureUnitsWrapper.bindUnits"],
      [TUP.unbindTexture, "c2e09860", "WebGLTextureUnitsWrapper.unbindTexture"], [VAOP.bind, "13bbfd9f", "WebGLVAOWrapper.bind"],
      [GWP.update, "b9845244", "WebGLGlobalWrapper.update"],
      ...Object.keys(gwShapes).map((k) => [GWP[k], gwShapes[k], "WebGLGlobalWrapper." + k]),
    ], [[RP, "drawElements", drawElements]]);
    if (groups.length > before) {
      N.p4DrawSetup({
        beginDraw: DCP.beginDraw, update: GWP.update, unbindTexture: TUP.unbindTexture, bindUnits: TUP.bindUnits,
        tuBind: TUP.bind, vaoBind: VAOP.bind, programBind: fastBind, processRequest: WPW._processUniformRequest, mapEach: MapP.each,
      });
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
    if (!easesSame) N.log("[fastpath4] tweens: Phaser's eases changed; its own code runs");
    // (the C code reads the states as these numbers)
    else if (S.PLAYING_FORWARD === 5 && S.PLAYING_BACKWARD === 6 && S.COMPLETE === 9 && S.ACTIVE === 21 && S.PENDING_REMOVE === 25) {
      offer("tweens", [
        [TWP.update, "841f6640", "Tween.update"], [TDP.update, "c095ed7e|e1996af7", "TweenData.update"],
        [TDP.dispatchEvent, "f279074c", "TweenData.dispatchEvent"],
      ], [[TWP, "update", N.tweenSetup(TWP.update, eases, TWS.Events.TWEEN_UPDATE, TDP.update)]]);
    } else N.log("[fastpath4] tweens: Phaser's tween states changed; its own code runs");
  }

  let on = false;
  rt.fastpath4 = {
    groups,
    get on() { return on; },
    // Installs (true) or removes (false) all of them; tests switch them per frame.
    set(v) {
      on = !!v;
      textsOn = on;
      for (const gr of groups) for (const [o, k, orig, fast] of gr.swaps) o[k] = on ? fast : orig;
      if (renderOn) N.p4RenderEnable(on);
    },
  };
  N.log("[fastpath4] ready: " + (groups.map((gr) => gr.name).join(", ") || "none"));
})(globalThis);
