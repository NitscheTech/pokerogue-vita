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
  // checks: [[function, expected shape, label]]
  function offer(name, checks, swaps) {
    let off = false;
    try { off = g.localStorage.getItem("PKR_FP4_" + name) === "0"; } catch (e) { /* keep */ }
    const changed = checks.filter(([f, want]) => shape(f) !== want);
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
      [fns.nineJS, "477716f7", "NineSliceWebGLRenderer"], [GO.GetCalcMatrix, "d88b99f5", "GetCalcMatrix"], [TM.copyFrom, "9186664b", "TransformMatrix.copyFrom"], [tintOk ? W.Utils.getTintAppendFloatAlpha : null, "811c9dc5", "Utils.getTintAppendFloatAlpha"],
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
      groups[groups.length - 1].swaps.push([SQ, "run", SQ.run, n.run]);
      // Containers and nine-slices keep the renderer they were made with (in their render steps): the native one,
      // which runs Phaser's while the fast paths are off.
      ContainerP.renderWebGL = n.container;
      GO.NineSlice.prototype.renderWebGL = n.nineSlice;
      renderOn = true;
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
