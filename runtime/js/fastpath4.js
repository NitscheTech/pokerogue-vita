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
      imageRender: GO.Image.prototype.renderWebGL, textRender: GO.Text.prototype.renderWebGL, containerJS: ContainerP.renderWebGL,
      renderStep: C.RenderSteps.renderWebGLStep, protoOk, nineJS: GO.NineSlice.prototype.renderWebGL,
      btJS: GO.BitmapText.prototype.renderWebGL,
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

  let on = false;
  rt.fastpath4 = {
    groups,
    get on() { return on; },
    // Installs (true) or removes (false) all of them; tests switch them per frame.
    set(v) {
      on = !!v;
      for (const gr of groups) for (const [o, k, orig, fast] of gr.swaps) o[k] = on ? fast : orig;
      if (renderOn) N.p4RenderEnable(on);
    },
  };
  N.log("[fastpath4] ready: " + (groups.map((gr) => gr.name).join(", ") || "none"));
})(globalThis);
