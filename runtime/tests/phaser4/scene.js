// SPDX-License-Identifier: AGPL-3.0-only
// Checks the Phaser 4 fast paths (js/fastpath4.js, src/fastpath4.c) against Phaser 4.2.1's own code
// on a still scene built from what PokeRogue draws: containers (nested, scaled, rotated, with alpha
// and scroll factors), images and sprites from an atlas (flips, tints, tint modes, rotation, origins,
// per-corner alpha), text, bitmap text, nine-slices, shapes, a masked text, a filtered image, and a submitter /
// single-sprite batch handler pair that sets uniforms (arrays among them) for every sprite, as
// PokeRogue's field and Pokémon sprites do. scripts/probe_verify_gl4.js records every GL call with
// the fast paths on and off, two frames each; the frames must match call for call. Logs
// "[test] PASS/FAIL" lines and "[test] DONE ...".
import * as Phaser from "./phaser4.js";
import * as partyChunk from "./partyslots-Pk7rTstJ.js"; // a chunk: src/gamefix.c rewrites it

// The game's bundle assigns window.Phaser the same way; the runtime patches Phaser the moment it is
// assigned (js/bootstrap.js).
globalThis.Phaser = Phaser;

const results = [];
function report(name, ok, detail) {
  results.push(ok);
  if (detail && detail.length > 600) detail = detail.slice(0, 600) + "…";
  console.log("[test] " + (ok ? "PASS " : "FAIL ") + name + (detail ? ": " + detail : ""));
}
function done() {
  const failed = results.filter((r) => !r).length;
  console.log("[test] DONE passed=" + (results.length - failed) + " failed=" + failed);
}

// Like PokeRogue's FieldSpriteSubmitter / FieldSpriteBatchHandler: the submitter passes per-object
// data in the render options, the batch handler (one sprite per draw) turns it into uniforms.
const RN = Phaser.Renderer.WebGL.RenderNodes;
const HEADER = `
uniform vec4 uTone;
uniform vec3 uPal[4];
uniform float uFlash;
uniform bool uSwap;
`;
const PROCESS = `
fragColor.rgb = mix(fragColor.rgb, uTone.rgb, uTone.a) + uPal[1] * uFlash + uPal[3] * 0.25;
if (uSwap) fragColor.rgb = fragColor.bgr;
`;
class TestSubmitter extends RN.SubmitterQuad {
  constructor(manager, config) {
    super(manager, { name: "TestSubmitter", ...config });
    this.out = null;
  }
  setRenderOptions(go, normalMap, normalMapRotation) {
    super.setRenderOptions(go, normalMap, normalMapRotation);
    const d = go.renderNodeData[this.name] || {};
    this.out = { tone: d.tone || [0, 0, 0, 0], pal: d.pal || new Float32Array(12), flash: d.flash || 0, swap: !!d.swap };
    this._renderOptions.testData = this.out;
  }
}
class TestBatchHandler extends RN.BatchHandlerQuadSingle {
  constructor(manager, config) {
    super(manager, { name: "TestBatchHandler", shaderName: "PKR_TEST_SINGLE", instancesPerBatch: 1, ...config });
    this.current = { tone: [0, 0, 0, 0], pal: new Float32Array(12), flash: 0, swap: false };
    this.programManager.addAddition({ name: "TestEffects", additions: { fragmentHeader: HEADER, fragmentProcess: PROCESS } });
  }
  batch(...args) {
    this.current = args[19].testData || this.current;
    super.batch(...args);
  }
  setupUniforms(ctx) {
    super.setupUniforms(ctx);
    const pm = this.programManager, c = this.current;
    pm.setUniform("uTone", c.tone);
    pm.setUniform("uPal[0]", c.pal);
    pm.setUniform("uFlash", c.flash);
    pm.setUniform("uSwap", c.swap);
  }
}

class TestScene extends Phaser.Scene {
  constructor() { super("test"); }
  create() {
    // An atlas drawn on a canvas: 8 frames of 16x16 in distinct colours with a marked corner, so
    // flips and frame offsets change the output.
    const tex = this.textures.createCanvas("atlas", 128, 32);
    const ctx = tex.getContext();
    for (let i = 0; i < 8; i++) {
      ctx.fillStyle = `hsl(${i * 45}, 80%, 50%)`;
      ctx.fillRect(i * 16, 0, 16, 16);
      ctx.fillStyle = "#ffffff";
      ctx.fillRect(i * 16, 0, 4, 4);
      tex.add("f" + i, 0, i * 16, 0, 16, 16);
    }
    ctx.fillStyle = "#334455";
    ctx.fillRect(0, 16, 24, 16);
    ctx.fillStyle = "#aabbcc";
    ctx.fillRect(4, 20, 16, 8);
    tex.add("panel", 0, 0, 16, 24, 16);
    tex.refresh();
    // A second texture: batches with one and with two texture units, one after the other.
    const tex2 = this.textures.createCanvas("atlas2", 64, 16);
    const ctx2 = tex2.getContext();
    for (let i = 0; i < 4; i++) {
      ctx2.fillStyle = `hsl(${i * 90 + 20}, 60%, 40%)`;
      ctx2.fillRect(i * 16, 0, 16, 16);
      ctx2.fillStyle = "#000000";
      ctx2.fillRect(i * 16 + 12, 12, 4, 4);
      tex2.add("g" + i, 0, i * 16, 0, 16, 16);
    }
    tex2.refresh();
    // A third with smooth pixel art: its draws send the size of each texture (setupTextureUniforms).
    const tex3 = this.textures.createCanvas("atlas3", 32, 16), ctx3 = tex3.getContext();
    ctx3.fillStyle = "#cc8822";
    ctx3.fillRect(2, 2, 28, 12);
    tex3.refresh();
    tex3.setSmoothPixelArt(true);
    this.cameras.main.setBackgroundColor("#202830");

    // Loose sprites and images straight on the display list.
    for (let i = 0; i < 24; i++) {
      const s = (i % 2 ? this.add.sprite : this.add.image).call(this.add, 20 + i * 38, 30, "atlas", "f" + (i % 8));
      s.setScale(1 + (i % 3) * 0.5).setFlipX(i % 4 === 1).setFlipY(i % 5 === 2).setAngle(i * 7);
      if (i % 3 === 0) s.setTint(0xff8080, 0x80ff80, 0x8080ff, 0xffffff);
      if (i % 7 === 4) s.setTint(0x40c0ff).setTintMode(Phaser.TintModes.FILL);
      if (i % 6 === 5) s.setAlpha(0.9, 0.6, 0.3, 1);
      s.setOrigin((i % 3) / 2, (i % 2) / 2);
    }
    for (let i = 0; i < 6; i++) this.add.image(30 + i * 50, 62, i % 2 ? "atlas" : "atlas2", (i % 2 ? "f" : "g") + (i % 4));
    for (let i = 0; i < 4; i++) this.add.image(350 + i * 40, 62, i % 3 ? "atlas3" : "atlas").setScale(1.3).setAngle(i * 9);
    // Animations (the update list visits the sprites whose animation plays): looping, loose and in a
    // container, and one that plays once.
    const frames = (n) => Array.from({ length: n }, (_, i) => ({ key: "atlas", frame: "f" + i }));
    this.anims.create({ key: "spin", frames: frames(8), frameRate: 30, repeat: -1 });
    this.anims.create({ key: "once", frames: frames(4), frameRate: 30, repeat: 0 });
    this.onceDone = 0;
    this.spinners = [this.add.sprite(900, 30, "atlas", "f0").play("spin")];
    this.once = this.add.sprite(930, 30, "atlas", "f0").play("once");
    this.once.on("animationcomplete", () => this.onceDone++);
    // Containers: nested, scaled, rotated, with alpha.
    const outer = this.add.container(40, 80).setAlpha(0.8);
    for (let r = 0; r < 4; r++) {
      const row = this.add.container(0, r * 40).setScale(1 + r * 0.25).setAngle(r * 3);
      if (r === 2) row.setAlpha(0.6).setScrollFactor(0.5, 0.75); // multiplied with the outer's
      (this.rows = this.rows || []).push(row);
      if (r === 1) row.add(this.spinners[this.spinners.length] = this.add.sprite(300, 0, "atlas", "f3").play({ key: "spin", startFrame: 3 }));
      for (let i = 0; i < 12; i++) {
        const s = this.add.sprite(i * 24, 0, "atlas", "f" + ((i + r) % 8));
        if ((i + r) % 4 === 0) s.setTint(0xffd080);
        if (i % 5 === 3) s.setFlipX(true);
        if (i % 7 === 6) s.setAlpha(0.5);
        row.add(s);
      }
      outer.add(row);
    }
    // Scroll factors inside a container (the battle UI uses them; the camera is scrolled below).
    const hud = this.add.container(600, 100);
    for (let i = 0; i < 6; i++) hud.add(this.add.image(i * 20, 0, "atlas", "f" + i).setScrollFactor(i % 2 ? 0 : 1));
    // Per-sprite uniforms (one draw each), loose and in a container, between ordinary sprites.
    const sub = new TestSubmitter(this.renderer.renderNodes), bh = new TestBatchHandler(this.renderer.renderNodes);
    const field = this.field = this.add.container(600, 160).setAlpha(0.75).setScrollFactor(0.5, 1);
    for (let i = 0; i < 8; i++) {
      const pal = new Float32Array(12);
      for (let k = 0; k < 12; k++) pal[k] = ((i * 7 + k * 3) % 10) / 10;
      const s = this.add.sprite(i * 22, 0, "atlas", "f" + i)
        .setRenderNodeRole("Submitter", sub, { tone: [i / 8, 0.2, 1 - i / 8, (i % 4) / 4], pal, flash: (i % 3) * 0.1, swap: i % 2 === 1 })
        .setRenderNodeRole("BatchHandler", bh);
      field.add(s);
      if (i % 3 === 0) field.add(this.add.image(i * 22, 20, "atlas", "f" + (7 - i)));
      if (i === 5) s.setAlpha(0.9, 0.4, 0.7, 1).setScrollFactor(0.25);
    }
    for (let i = 0; i < 4; i++) {
      this.add.image(600 + i * 30, 220, "atlas", "f" + (7 - i)).setScale(1.5)
        .setRenderNodeRole("Submitter", sub, { tone: [1, 0, 0, i / 4], pal: [0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 1, 0, 0.5] })
        .setRenderNodeRole("BatchHandler", bh);
    }
    // Text, nine-slices and shapes.
    this.add.text(40, 260, "PokeRogue Vita", { fontFamily: "sans-serif", fontSize: "20px", color: "#ffffff" });
    const box = this.add.container(40, 300);
    box.add(this.add.text(0, 0, "in a container", { fontSize: "14px", color: "#ffee88", stroke: "#000000", strokeThickness: 2 }));
    box.add(this.add.nineslice(200, 10, "atlas", "panel", 120, 40, 4, 4, 4, 4));
    // Nine-slices (the game's windows): rotated, faded, scroll factor, in a container with alpha.
    box.add(this.add.nineslice(30, 60, "atlas", "panel", 90, 30, 5, 5, 5, 5).setAlpha(0.7).setAngle(4).setScrollFactor(0.5));
    outer.add(this.add.nineslice(10, 170, "atlas", "panel", 150, 28, 4, 4, 4, 4).setOrigin(0).setScale(1.5, 1));
    this.add.nineslice(500, 300, "atlas", "panel", 200, 60, 6, 6, 6, 6).setTint(0x88ccff);
    this.add.graphics().fillStyle(0x44aa66, 0.8).fillRect(760, 260, 60, 20);
    this.add.rectangle(760, 380, 50, 16, 0xcc4444, 0.9).setOrigin(0, 0);
    this.add.rectangle(830, 380, 50, 16, 0x44cccc).setStrokeStyle(2, 0xffffff);
    // Filters: render targets bound and unbound between draws, as the game's summary does (a text
    // masked by a shape: its scrolling move descriptions) and with a colour matrix.
    const masked = this.add.text(500, 400, "a masked text that runs past its window", { fontSize: "16px", color: "#ffffff" });
    const maskShape = this.make.graphics({}, false).fillStyle(0xffffff).fillRect(520, 396, 160, 30);
    masked.enableFilters().filters.external.addMask(maskShape);
    const tinted = this.add.image(700, 470, "atlas", "f5").setScale(3);
    tinted.enableFilters().filters.internal.addColorMatrix().colorMatrix.sepia();

    // Bitmap texts (the game's item counts): a retro font drawn on a canvas, loose (scaled, rotated,
    // tinted, two lines, a coloured range, a drop shadow) and in containers with alpha and scroll factors.
    const ftex = this.textures.createCanvas("font", 88, 8);
    const fctx = ftex.getContext();
    for (let i = 0; i < 11; i++) {
      fctx.fillStyle = `hsl(${i * 33}, 70%, 70%)`;
      fctx.fillRect(i * 8 + 1, 1, 6, 6);
      fctx.fillStyle = "#000000";
      fctx.fillRect(i * 8 + 1 + (i % 5), 2 + (i % 3), 2, 2);
    }
    ftex.refresh();
    this.cache.bitmapFont.add("rf", Phaser.GameObjects.RetroFont.Parse(this, {
      image: "font", width: 8, height: 8, chars: "0123456789x", charsPerRow: 11, spacing: { x: 0, y: 0 } }));
    this.add.bitmapText(40, 470, "rf", "x12 345", 8).setScale(2);
    this.add.bitmapText(200, 470, "rf", "6789\nx0", 16).setAngle(10).setTint(0xff8080, 0x80ff80, 0x8080ff, 0xffffff).setOrigin(0.5);
    this.add.bitmapText(300, 470, "rf", "", 8); // nothing to draw
    this.add.bitmapText(340, 470, "rf", "x99 x10", 8).setCharacterTint(1, 2, Phaser.TintModes.FILL, 0x00ff00).setDropShadow(1, 1, 0x000000, 0.5);
    this.add.bitmapText(340, 490, "rf", "123", 8).setAlpha(0.9, 0.5, 0.7, 0.2).setTintMode(Phaser.TintModes.FILL).setTint(0xffff00);
    const counts = this.add.container(420, 480).setAlpha(0.7).setScrollFactor(0.5);
    for (let i = 0; i < 6; i++) {
      const t = this.add.bitmapText(i * 30, 0, "rf", "x" + (i * 7), 8).setOrigin(1, 0.5);
      if (i % 2) t.setDropShadow(1, 1, 0x222222, 0.8);
      if (i === 3) t.setScrollFactor(0, 1);
      counts.add(t);
    }
    outer.add(this.add.bitmapText(200, 200, "rf", "x42", 8).setScale(1.5));

    this.cameras.main.setScroll(4, 2);
    this.frames = 0;
    this.game.events.on("postrender", () => this.frames++);
  }
}

const OPAQUE_PNG = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAEAAAABACAYAAACqaXHeAAAAgElEQVR42u3YMREAIAwEwciJiIhFDq7AAdSELShTsNXNR+ZYpzerju/1+wAAAAAAAAA+Buj+wds9AAAAAAAA8DOAEgQAAAAAAADsAUoQAAAAAAAAsAcoQQAAAAAAAMAeoAQBAAAAAAAAe4ASBAAAAAAAAOwBShAAAAAAAABoB7ABq8Jx8LibvVIAAAAASUVORK5CYII=";
// (64x64, every texel opaque: a cover for js/fastpath4.js 10)
const TRIM_PNG = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAIAAAABACAYAAADS1n9/AAADpElEQVR42u3SIavyCgCH8ZeBoFhsNpvNdtppp73tbfcTrKysDC4rgzEOLJyVnTA4rKwMm81ms9m8MBgIE0E2GAwERZAJz/0QN3n5/z7Cw/Prl4iIiIiIiIiIiIiIiIiIiIiIiIjI/9g/5t9+YXqU5icH84vK/OZk/nA2MxpzSWuu6Mw1F3PD1dxyN3c8zD1PswTziGHWDMyOoXljbPao6KsNYHl+YX1SWl8crG8q64eTlXG2ljTWitZa01kbLtaWq7Xjbu15WCVP6whWjWF1DKwbQ6tnbBka4OUGsD/9wv6itL852D9UdsbJXnK2VzT2mtbe0NlbLvaOq73nbpc87CNPuwa7w7BvDOyeoW0wtkca4OUGcL78wvmmdH44OBmVs+TkrDg7axpnQ+ts6ZwdF2fP1Sm5O0ceTs3T6cC5YTg9A8dg6IwYOxMN8HIDuN9+4f5QuhkHd0nlrji5a87uhsbd0ro7OnfPxS25ukfubs3D7Xi6N3B7DNdg4I4YuhPG7lQDvNwA3o9feBmlt+Tgrai8NSdvw9nb0ng7Wm9P55VcvCNXr+budTy8G0+vB8/A8EYMvAlDb8rYm2mAlxsgyPwiWFIGKw7BmirYcAq2nIMdTbCnDUq64MglqLkGHffgxiPoeQYGBCOMYMIgmDIMZoyDuQZ4uQHCpV+EK8pwzSHcUIVbTuGOc7inCUva8EgX1lzCjmt44x72PEKDZziCcIIRThmEM4bhnHG40AAvN0C08otoTRltOERbqmjHKdpzjkqa6Egb1XRRxyW6cY167pHBIxrxjCYQTTGiGYNozjBaMI7eNMDLDRCv/SLeUMZbDvGOKt5zikvO8ZEmrmnjji6+cYl7rrHBPR7xiCc84ynEM4x4ziBeMIzfGMfvGuDlBkg2fpFsKZMdh2RPlZSckiPnpKZJOtrkRpf0XBKDazLinkx4JFOeyQySOUayYJC8MUzeGScfGuDlBki3fpHuKNM9h7SkSo+c0ppz2tGkN9q0p0sNLumIazrhnk55pDOe6RzSBUb6xiB9Z5h+ME5/a4CXGyDb+UW2p8xKDtmRKqs5ZR3n7EaT9bSZQZeNuGQTrtmUezbjkc15ZgvI3jCydwbZB8PsN+PsjwZ4uQHyvV/kJWV+5JDXVHnHKb9xznua3KDNR3T5hEs+5ZrPuOdzHvmCZ/4G+TtG/sEg/80w/8M4/0sDiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIiIjIf/Qv9TgOfJxyyN0AAAAASUVORK5CYII=";
// (mostly transparent: trimmed quads, js/fastpath4.js 11)
const addBase64 = (scene, key, data) => new Promise((res) => {
  scene.textures.once("addtexture-" + key, res);
  scene.textures.addBase64(key, data);
});
const nextFrames = (game, n) => new Promise((res) => {
  let k = 0;
  const f = () => { if (++k >= n) { game.events.off("postrender", f); res(); } };
  game.events.on("postrender", f);
});

async function probe(game, file, fn, frames) {
  globalThis.__vf4Frames = frames;
  const armed = (0, eval)(await (await fetch(file)).text());
  if (armed !== "armed") return report(file, false, String(armed));
  await nextFrames(game, frames + 4);
  const out = globalThis[fn]();
  const parts = out.split(" | ");
  const bad = parts.filter((p) => !/: identical \(\d+ calls\)$/.test(p) || / \(0 calls\)$/.test(p));
  report(file, bad.length === 0 && parts.length === frames - 2, bad.length ? bad.join(" | ") : parts[0]);
}

async function run() {
  const game = new Phaser.Game({
    type: Phaser.WEBGL, width: 960, height: 544, parent: document.body, banner: false,
    scene: TestScene, render: { antialias: false, pixelArt: true },
  });
  await new Promise((res) => game.events.once("ready", res));
  await nextFrames(game, 10);

  const rt = globalThis.__rt, fp = rt.fastpath4;
  report("phaser4: runtime saw Phaser " + Phaser.VERSION, rt.phaserMajor === 4);
  const groups = fp ? fp.groups.map((g) => g.name) : [];
  const expected = ["uniforms", "sprites", "draws"];
  report("phaser4: fast paths installed", fp && fp.on && expected.every((n) => groups.includes(n)), groups.join(", ") || "none");
  report("phaser4: scene renders frames", game.scene.getScene("test").frames >= 10);
  const gl = game.renderer.gl;
  const startup = [];
  for (let e; (e = gl.getError()) && startup.length < 8;) startup.push("0x" + e.toString(16));
  if (startup.length) console.log("[test] note: GL errors during start-up: " + startup.join(" "));
  await nextFrames(game, 10);
  const e = gl.getError();
  report("phaser4: no GL errors while rendering", e === 0, e ? "0x" + e.toString(16) : "");

  // The native paths ran: objects drawn with Phaser's batch handler and with the test's own, container
  // children passed the multipliers, and others (nine-slices, text in a container...) Phaser's way.
  const s0 = globalThis.__native.p4RenderStats();
  await nextFrames(game, 2);
  const s1 = globalThis.__native.p4RenderStats(), d = {};
  for (const k in s1) d[k] = (s1[k] - s0[k]) / 2;
  report("phaser4: native sprite path used", d.native >= 50 && d.custom >= 12 && d.childFast >= 40 && d.childContainer >= 1 && d.nineSlice >= 4 && d.childSlow >= 1 && d.childSlowSetInC >= 8 && d.childSlowSubmitted >= 6 && d.batchCalls >= 12, JSON.stringify(d));
  // Bitmap texts drawn natively, loose and in containers (11 with something to draw, 40 characters
  // and 14 shadows).
  report("phaser4: bitmap texts drawn natively", d.bitmapText === 11 && d.bitmapChars === 54, JSON.stringify({ texts: d.bitmapText, chars: d.bitmapChars }));
  // Every draw went through the native drawElements (js/fastpath4.js 5).
  report("phaser4: draws made natively", d.drawsNative >= 20 && d.drawsJS === 0, JSON.stringify({ native: d.drawsNative, js: d.drawsJS }));
  // Containers in containers get the parent's alpha and scroll factor set for their render and back.
  // So do the children drawn Phaser's way (here the sprites with the test's submitter, whose
  // setRenderOptions reads the object while its container's multipliers are set on it).
  const rows = game.scene.getScene("test").rows, field = game.scene.getScene("test").field;
  const state = () => JSON.stringify(rows.map((c) => [c.alpha, c.renderFlags, c.scrollFactorX, c.scrollFactorY])
    .concat(field.list.map((c) => [c.alphaTopLeft, c.alphaTopRight, c.alphaBottomLeft, c.alphaBottomRight, c.renderFlags, c.scrollFactorX, c.scrollFactorY])));
  const before = state();
  await nextFrames(game, 2);
  report("phaser4: container children keep their alpha and scroll factor", state() === before, before);
  // Batch flushes in C (js/fastpath4.js 15): every flush of Phaser's batch handler and of the test's
  // own; programs found among the remembered ones, not looked up by key each time. The probe below
  // compares the GL calls with Phaser's.
  report("phaser4: batch flushes made natively", groups.includes("flushes") && d.flushes >= 12 && d.flushDraws >= d.flushes && d.suiteJS === 0 && d.suiteLast + d.suiteKept >= 12,
    JSON.stringify({ flushes: d.flushes, draws: d.flushDraws, last: d.suiteLast, kept: d.suiteKept, js: d.suiteJS }));
  // The same configurations in turn, native and Phaser's: the same program, and Phaser's own records
  // (the additions in place, _lastSuite) as its code leaves them.
  {
    const bh = game.renderer.renderNodes.getNode("BatchHandlerQuad"), pm = bh.programManager, bad = [];
    const adds = pm.currentConfig.additions, adds0 = adds.slice(), max = Math.min(4, bh.maxTexturesPerBatch);
    const names = () => adds.map((a) => (a.disable ? "-" : "") + a.name).join(",");
    for (let round = 0; round < 3; round++) for (let n = 1; n <= max; n++) for (const feature of [null, "PKRTEST"]) {
      if (feature) pm.addFeature(feature);
      const one = (fast) => {
        fp.set(fast);
        bh.finalizeTextureCount(n);
        const s = pm.getCurrentProgramSuite(), l = pm._lastSuite;
        return [s, names(), pm.currentConfig.features.join(), l.suite === s && pm.programs[l.key] === s && l.names.length === adds0.length];
      };
      const a = one(true), b = one(false), c = one(true);
      if (!a[0] || a[0] !== b[0] || c[0] !== a[0] || a[1] !== b[1] || a[2] !== b[2] || !a[3] || !b[3] || !c[3]) bad.push(n + (feature || "") + ": " + a[1] + " / " + b[1]);
      if (feature) pm.removeFeature(feature);
    }
    // An addition renamed in place is another configuration; a program no longer the manager's isn't given.
    fp.set(true);
    const s0 = pm.getCurrentProgramSuite(), a = adds[0], name = a.name;
    a.name = name + "2";
    const s1 = pm.getCurrentProgramSuite();
    a.name = name;
    const s2 = pm.getCurrentProgramSuite();
    if (s1 === s0 || s2 !== s0) bad.push("renamed addition");
    const key = pm._lastSuite.key;
    delete pm.programs[key];
    const s3 = pm.getCurrentProgramSuite();
    if (s3 === s0 || pm.programs[key] !== s3) bad.push("deleted program");
    adds.length = 0;
    adds.push(...adds0);
    report("phaser4: native program lookups pick Phaser's program", bad.length === 0, bad.join("; ") || max + " texture counts");
  }
  // The look for shader programs to make ahead (js/bootstrap.js programsAhead) stops when nothing is
  // left to make, and starts again for a node added later.
  {
    const mgr = game.renderer.renderNodes, before = rt.programsAheadListening();
    const late = new TestBatchHandler(mgr, { name: "TestLate" });
    late.programManager.addAddition({ name: "TestLateAddition", additions: {} });
    mgr.addNode("TestLate", late);
    const during = rt.programsAheadListening();
    await nextFrames(game, 3);
    const made = Object.keys(late.programManager.programs).length;
    report("phaser4: shader programs looked for only when a node is added", !before && during && !rt.programsAheadListening() && made === 1,
      JSON.stringify({ before, during, after: rt.programsAheadListening(), made }));
  }
  // Shader additions switched on and off again (smooth pixel art, as BatchHandlerQuad.updateShaderConfig
  // does): the program found is Phaser's for each setting.
  {
    const pm = game.renderer.renderNodes.getNode("BatchHandlerQuad").programManager;
    const adds = [pm.getAddition("SmoothPixelArt"), pm.getAddition("GetTexRes")];
    const set = (off) => { for (const a of adds) a.disable = off; };
    const pick = () => { const fast = pm.getCurrentProgramSuite(); fp.set(false); const own = pm.getCurrentProgramSuite(); fp.set(true); return [fast, own]; };
    const ok = adds.every((a) => a && a.disable);
    const [a0, b0] = pick(), [a0b] = pick();
    set(false);
    const [a1, b1] = pick();
    set(true);
    const [a2, b2] = pick();
    report("phaser4: shader additions switched on and off pick Phaser's program", ok && a0 === b0 && a0b === a0 && a1 === b1 && a1 !== a0 && a2 === b2 && a2 === a0,
      rt.fp4BatchStats ? "flag changes " + rt.fp4BatchStats().flagChanges : "");
  }
  // Programs made ahead (js/bootstrap.js programsLearned): a program built at a draw (the one above
  // with the additions switched off) is remembered in <data>/shader-programs.json, and on the next
  // start (the page runs twice) remembered programs are made ahead.
  {
    await nextFrames(game, 1); // (saved after the frame that built it)
    if (globalThis.__native.waitWrites) globalThis.__native.waitWrites();
    let saved = null;
    try { saved = JSON.parse(globalThis.__native.readFile("shader-programs.json")); } catch (e) { saved = String(e); }
    const kept = saved && Array.isArray(saved.programs) ? saved.programs : [];
    const quad = kept.some((e) => e.node === "BatchHandlerQuad" && e.adds.some((a) => a.name === "SmoothPixelArt"));
    const ahead = rt.shaderProgramsAhead, made = ahead ? ahead.made() : -1;
    report("phaser4: shader programs remembered and made ahead at the next start",
      quad && saved.phaser === Phaser.VERSION && !!ahead && (ahead.remembered === 0 || made >= 1),
      JSON.stringify({ remembered: ahead && ahead.remembered, made, kept: kept.map((e) => e.node + ":" + e.adds.map((a) => a.name).join("+")) }));
  }
  // The update list (js/fastpath4.js 4): playing animations advance, a finished one stops, a sprite
  // added later animates too, and stopped ones leave the set.
  const scene = game.scene.getScene("test"), playing = rt.fp4Playing;
  const at = () => scene.spinners.map((sp) => sp.frame.name).join(",");
  const a0 = at();
  await nextFrames(game, 5);
  const late = scene.add.sprite(870, 30, "atlas", "f0").play("spin");
  scene.spinners.push(late);
  const a1 = at(), l0 = late.frame.name;
  await nextFrames(game, 5);
  const anim = { before: a0, after: a1, late: l0 + ">" + late.frame.name, onceDone: scene.onceDone, playing: playing ? playing.size : -1 };
  report("phaser4: animations play through the update list", !!playing && a0 !== a1 && l0 !== late.frame.name &&
    scene.onceDone === 1 && !scene.once.anims.isPlaying && playing.size === 3, JSON.stringify(anim));
  for (const sp of scene.spinners) sp.anims.stop();
  scene.once.destroy();
  await nextFrames(game, 2);
  report("phaser4: stopped animations leave the update", playing.size === 0, String(playing.size));
  // Texts drawn when rendered (js/fastpath4.js 6): a text changed as the game makes and types one
  // (padding, shadow, spacing, then its text a character at a time, all in one frame) has Phaser's
  // sizes when read, and its canvas Phaser's pixels once rendered: drawn once, loose and as a
  // container's child (src/fastpath4.c). A destroyed text's texture goes to a new one with the same inputs.
  {
    let family = "sans-serif"; // (no font here: nothing drawn, sizes still compared)
    try {
      const r = await fetch("./test-font.ttf");
      if (r.ok) { await new FontFace("pkrtestfont", await r.arrayBuffer()).load(); family = "pkrtestfont"; }
    } catch (e) { /* none */ }
    if (family !== "pkrtestfont") console.log("[test] note: no test font here: text pixels not compared");
    const mk = () => scene.add.text(560, 300, "", { fontFamily: family, fontSize: "16px", color: "#ffffff", wordWrap: { width: 120 } });
    const type = (t) => {
      t.setPadding(2, 1).setShadow(1, 1, "#000000").setLineSpacing(3);
      const msg = "a message typed one character at a time";
      for (let i = 1; i <= msg.length; i++) t.setText(msg.slice(0, i));
      return t;
    };
    const size = (t) => JSON.stringify([t.width, t.height, t.displayOriginX, t.displayOriginY, t.canvas.width, t.canvas.height, t.frame.width]);
    const px = (t) => {
      const d = t.context.getImageData(0, 0, t.canvas.width, t.canvas.height).data;
      let h = 0x811c9dc5;
      for (let i = 0; i < d.length; i++) h = Math.imul(h ^ d[i], 16777619);
      return (h >>> 0).toString(16);
    };
    fp.set(false);
    const own = type(mk());
    fp.set(true);
    const t0 = rt.textStats();
    const loose = type(mk());
    const t1 = rt.textStats();
    const looseSize = size(loose);
    const box = scene.add.container(700, 380);
    const boxed = type(mk());
    box.add(boxed);
    await nextFrames(game, 2);
    const t2 = rt.textStats();
    report("phaser4: texts drawn once when rendered, with Phaser's sizes and pixels",
      looseSize === size(own) && size(boxed) === size(own) && px(loose) === px(own) && px(boxed) === px(own) &&
      t1.draws === t0.draws && t2.draws - t1.draws === 2 && t2.drawnInC - t1.drawnInC === 1 && t1.updates - t0.updates >= 40,
      JSON.stringify({ size: size(own), loose: looseSize, px: [px(own), px(loose), px(boxed)], draws: t2.draws - t1.draws, inC: t2.drawnInC - t1.drawnInC, updates: t1.updates - t0.updates }));
    loose.destroy();
    const again = type(mk());
    await nextFrames(game, 1);
    const t3 = rt.textStats();
    report("phaser4: a destroyed text's texture goes to a new one with the same inputs", t3.reused === t2.reused + 1 && size(again) === size(own),
      JSON.stringify({ reused: t3.reused - t2.reused, size: size(again) }));
    for (const t of [own, again, boxed, box]) t.destroy();
    rt.textCache.clear(); // (the probe below compares frames: no texture left over from here)
  }
  // Animation removal listeners (js/fastpath4.js 7, or Phaser 4.3's own _animationStates): one per
  // sprite in a set; a removed animation stops the sprites playing it (AnimationState.globalRemove),
  // and destroyed sprites leave the set.
  {
    const count = (m) => (m._animationStates ? m._animationStates.size : rt.fp4AnimStates(m));
    const am = scene.anims, n0 = count(am);
    const extra = Array.from({ length: 5 }, (_, i) => scene.add.sprite(20 + i * 10, 520, "atlas", "f0"));
    const n1 = count(am);
    am.create({ key: "tmp", frames: [{ key: "atlas", frame: "f1" }, { key: "atlas", frame: "f2" }], frameRate: 30, repeat: -1 });
    extra[0].play("tmp");
    extra[1].play("tmp");
    extra[2].play("spin");
    for (const sp of extra.slice(3)) sp.destroy();
    const n2 = count(am);
    am.remove("tmp");
    const stopped = !extra[0].anims.isPlaying && !extra[1].anims.isPlaying && extra[2].anims.isPlaying;
    for (const sp of extra.slice(0, 3)) sp.destroy();
    const n3 = count(am);
    report("phaser4: animation removal listeners kept in a set", n0 > 0 && n1 === n0 + 5 && n2 === n1 - 2 && n3 === n0 && stopped,
      JSON.stringify({ n0, n1, n2, n3, stopped }));
  }
  // Object setup (js/fastpath4.js 8): pooled canvases reused and released, no GPU texture made and
  // deleted for a new text, membership from the objects' fields, the DESTROY listener of a child
  // taken out of a container removed with it, and text styles as Phaser's setStyle sets them.
  {
    const ss0 = rt.fp4SetupStats(), CPool = Phaser.Display.Canvas.CanvasPool;
    const t1 = scene.add.text(0, 0, "a"), t2 = scene.add.text(0, 0, "b");
    const p0 = CPool.pool.length;
    t1.destroy();
    const t3 = scene.add.text(0, 0, "c");
    const reused = CPool.pool.length === p0 && CPool.total() === CPool.pool.filter((c) => c.parent).length;
    const own = CPool.pool.filter((c) => c.parent === t2 || c.parent === t3).length === 2;
    const ss1 = rt.fp4SetupStats();
    const ct = scene.add.container(0, 0), img = scene.add.image(0, 0, "atlas", "f0");
    const inScene = () => scene.children.list.filter((o) => o === img).length;
    const steps = [inScene()];
    for (let i = 0; i < 5; i++) { ct.add(img); steps.push(inScene(), ct.list.length); ct.remove(img); steps.push(inScene(), ct.list.length); }
    const listeners = img.listenerCount(Phaser.GameObjects.Events.DESTROY);
    ct.add([img, scene.add.image(0, 0, "atlas", "f1")]);
    ct.add(img); // already there: Phaser keeps one
    const twice = ct.list.length === 2 && ct.list.indexOf(img) === 0;
    let layerThrows = false;
    try { ct.add(scene.add.layer()); } catch (e) { layerThrows = true; }
    ct.destroy();
    report("phaser4: object setup (canvas pool, membership, container listeners)",
      reused && own && ss1.canvasTexturesSkipped - ss0.canvasTexturesSkipped === 3 &&
      steps.join() === "1,0,1,1,0,0,1,1,0,0,1,1,0,0,1,1,0,0,1,1,0" && listeners === 0 && twice && layerThrows,
      JSON.stringify({ reused, own, skipped: ss1.canvasTexturesSkipped - ss0.canvasTexturesSkipped, steps: steps.join(), listeners, twice, layerThrows }));
    for (const t of [t2, t3]) t.destroy();
    // Styles: the fast setStyle against Phaser's on the same configs (TextStyle.toJSON), with and
    // without remembered font metrics.
    const fam = "monospace";
    const configs = [{}, { fontFamily: fam, fontSize: "96px", color: "#f8f8f8" }, { fontSize: 48, fontStyle: "bold" },
      { font: "24px " + fam, fill: "#ff0000", stroke: "#000000", strokeThickness: 3 },
      { fontFamily: fam, fontSize: "20px", shadow: { offsetX: 4, offsetY: 3, color: "#101010", fill: true }, wordWrap: { width: 300, useAdvancedWrap: true } },
      { fontFamily: fam, align: "center", maxLines: 2, fixedWidth: 100, padding: { x: 2 }, metrics: { ascent: 10, descent: 3, fontSize: 13 } },
      { fontFamily: fam, fontSize: "16px", backgroundColor: "#202020", rtl: false, testString: "Wy", baselineX: 1.1, resolution: 2 }];
    const parent = () => ({ updateText() { return this; } });
    const bad = [];
    for (const [i, c] of configs.entries()) {
      for (const pass of [0, 1]) {
        const a = new Phaser.GameObjects.TextStyle(parent(), {}), b = new Phaser.GameObjects.TextStyle(parent(), {});
        a.setStyle(c, true, true);
        rt.fp4OrigSetStyle.call(b, c, true, true);
        const ja = JSON.stringify(a.toJSON()), jb = JSON.stringify(b.toJSON());
        if (ja !== jb || a._font !== b._font) bad.push(i + "/" + pass + ": " + ja + " vs " + jb);
      }
    }
    const ss2 = rt.fp4SetupStats();
    report("phaser4: text styles set as Phaser's setStyle sets them", bad.length === 0 && ss2.metricsHits > ss1.metricsHits, bad.join(" | ") || "hits " + (ss2.metricsHits - ss1.metricsHits));
  }
  // Tweens (js/fastpath4.js 9, src/fastpath.c "tweens"): the same tweens stepped with the fast paths
  // off and on give the same values, states and callbacks at every step. Eases computed in C and
  // called, yoyo, repeat, hold, delays, a time scale, a counter, an interpolation, a chain, a seek,
  // a target destroyed midway, and onUpdate as a callback and as a listener. The manager is paused:
  // the test steps each tween itself.
  {
    const TM = scene.tweens;
    const run = () => {
      const log = [], objs = [];
      const obj = (v) => { const o = { x: v, y: -v, alpha: 1, scale: 0.5 }; objs.push(o); return o; };
      const img = scene.add.image(-100, -100, "atlas", "f0");
      const cb = (name) => (tw, target, key, value) => log.push(name + " " + key + " " + value);
      TM.pauseAll();
      const tws = [
        TM.add({ targets: obj(0), x: 100, y: 40, duration: 300, ease: "Linear" }),
        TM.add({ targets: obj(1), x: 50, duration: 250, ease: "Sine.easeInOut", yoyo: true, repeat: 1, hold: 40, onUpdate: cb("u") }),
        TM.add({ targets: [obj(2), obj(3)], alpha: 0, duration: 200, ease: "Cubic.easeOut", delay: 30, repeatDelay: 20, repeat: 2 }),
        TM.add({ targets: obj(4), scale: 2, duration: 400, ease: "Quad.easeOut", timeScale: 1.5 }),
        TM.add({ targets: obj(5), x: 10, duration: 333, ease: "Back.easeInOut", yoyo: true }),
        TM.add({ targets: obj(6), x: 77, duration: 280, ease: "Power2" }),
        TM.add({ targets: obj(7), x: 30, duration: 210, ease: (v) => v * v }),
        TM.add({ targets: obj(8), x: [0, 100, 40], duration: 260, interpolation: "linear" }),
        TM.add({ targets: img, x: 50, y: 60, duration: 300, ease: "Sine.easeOut" }),
        TM.addCounter({ from: 0, to: 10, duration: 230, ease: "Cubic.easeIn", onUpdate: (tw) => log.push("n " + tw.getValue()) }),
        TM.add({ targets: obj(9), y: 5, duration: 500, ease: "Sine.easeIn", persist: true }),
      ];
      tws[5].on(Phaser.Tweens.Events.TWEEN_UPDATE, cb("l"));
      const chain = TM.chain({ targets: obj(10), tweens: [{ x: 20, duration: 120 }, { y: 30, duration: 150, ease: "Cubic.easeInOut" }] });
      const all = tws.concat([chain]);
      const snap = (i) => log.push(i + " " + JSON.stringify(objs) + " " + JSON.stringify([img.x, img.y]) + " " +
        JSON.stringify(all.map((t) => [t.state, t.elapsed, t.progress, t.totalProgress, t.data && t.data.map((d) => [d.state, d.elapsed, d.progress, d.current])])));
      for (let i = 0; i < 70; i++) {
        const dt = i === 20 ? 90 : i === 40 ? 0 : 16.6;
        for (const t of all) if (!t.isDestroyed()) t.update(dt);
        if (i === 10) img.destroy();
        if (i === 30) tws[4].seek(200);
        snap(i);
      }
      for (const t of all) t.destroy();
      TM.resumeAll();
      return log;
    };
    const nat = Phaser.Tweens.Tween.prototype.update;
    fp.set(false);
    const own = run(), plain = Phaser.Tweens.Tween.prototype.update;
    fp.set(true);
    const n0 = globalThis.__native.tweenStats(), fast = run(), inC = globalThis.__native.tweenStats() - n0;
    const diff = own.findIndex((l, i) => l !== fast[i]);
    report("phaser4: tweens step as Phaser steps them", groups.includes("tweens") && nat !== plain && own.length > 100 && own.length === fast.length && diff < 0 && inC >= 200,
      diff < 0 ? own.length + " lines, " + inC + " steps in C" : "line " + diff + ": " + own[diff] + " vs " + fast[diff]);
  }
  // Trimmed quads (js/fastpath4.js 11, src/fastpath4.c try_trim): mostly transparent images drawn
  // as the part of their quads with visible texels give the same screen as the whole quads (alone,
  // flipped, translucent, in a container), and were drawn trimmed.
  {
    const gl = game.renderer.gl, cam = scene.cameras.main;
    await addBase64(scene, "trim-test", TRIM_PNG);
    const shown = scene.children.list.filter((o) => o.visible);
    shown.forEach((o) => o.setVisible(false));
    const cont = scene.add.container(0, 0);
    const a = scene.make.image({ x: 200, y: 110, key: "trim-test" }, false).setScale(3);
    const b = scene.make.image({ x: 500, y: 300, key: "trim-test" }, false).setFlipX(true).setScale(2, 3);
    cont.add([a, b]);
    const top = scene.add.image(700, 100, "trim-test").setScale(2).setAlpha(0.8);
    const shot = () => new Promise((res) => game.events.once("postrender", () => {
      const px = new Uint8Array(gl.drawingBufferWidth * gl.drawingBufferHeight * 4);
      gl.readPixels(0, 0, gl.drawingBufferWidth, gl.drawingBufferHeight, gl.RGBA, gl.UNSIGNED_BYTE, px);
      res(px);
    }));
    fp.set(false);
    await nextFrames(game, 2);
    const off = await shot();
    fp.set(true);
    await nextFrames(game, 2);
    const t0 = globalThis.__native.p4RenderStats().trimmed;
    const on = await shot();
    const t1 = globalThis.__native.p4RenderStats().trimmed;
    let diff = 0, lit = 0;
    for (let i = 0; i < on.length; i += 4) { if (on[i] !== off[i] || on[i + 1] !== off[i + 1] || on[i + 2] !== off[i + 2]) diff++; if (off[i] > 60) lit++; }
    const box = a.frame._pkrTrim;
    // Vita3K doesn't fill pixels read back from GPU memory: there only the trim itself is checked
    // (as tests/phaser does).
    const vitagl = /SGX543/.test(String(gl.getParameter(gl.RENDERER)));
    report("phaser4: trimmed quads draw the same pixels", Array.isArray(box) && t1 - t0 >= 3 && (vitagl || (diff === 0 && lit > 1000)),
      JSON.stringify({ box, trimmed: t1 - t0, diff, lit }) + (vitagl ? " (pixels not read back on vitaGL)" : ""));
    cont.destroy(), top.destroy();
    shown.forEach((o) => o.setVisible(true));
    void cam;
  }
  // Covered objects (js/fastpath4.js 10): an opaque image covering the camera hides the top-level
  // children before its own: the screen is the same as with them drawn, the interactive ones still
  // go in the camera's render list in drawing order (the input plugin sorts by it), and nothing is
  // skipped under a translucent cover.
  {
    const cam = scene.cameras.main, gl = game.renderer.gl, sx = cam.scrollX, sy = cam.scrollY;
    await addBase64(scene, "cover-test", OPAQUE_PNG);
    cam.setScroll(0, 0); // (only an unscrolled camera is checked)
    const below = scene.add.container(0, 0), belowImg = scene.make.image({ x: 40, y: 40, key: "atlas", frame: "f0" }, false);
    below.add(belowImg);
    belowImg.setInteractive();
    const mid = scene.add.image(90, 60, "atlas", "f1").setInteractive();
    const ui = scene.add.container(0, 0);
    const cover = scene.make.image({ x: 0, y: 0, key: "cover-test" }, false).setOrigin(0).setDisplaySize(cam.worldView.width, cam.worldView.height);
    const onTop = scene.make.image({ x: 200, y: 150, key: "atlas", frame: "f2" }, false).setScale(3);
    ui.add([cover, onTop]);
    const frame = () => new Promise((res) => game.events.once("postrender", () => {
      const px = new Uint8Array(gl.drawingBufferWidth * gl.drawingBufferHeight * 4);
      gl.readPixels(0, 0, gl.drawingBufferWidth, gl.drawingBufferHeight, gl.RGBA, gl.UNSIGNED_BYTE, px);
      let h = 0x811c9dc5;
      for (let i = 0; i < px.length; i++) h = Math.imul(h ^ px[i], 16777619);
      res((h >>> 0).toString(16));
    }));
    fp.set(false);
    await nextFrames(game, 2);
    const own = await frame();
    fp.set(true);
    const s0 = rt.coverStats ? rt.coverStats().skipped : 0;
    await nextFrames(game, 35); // (looked for every 30 frames)
    const s1 = rt.coverStats ? rt.coverStats().skipped : 0;
    const fast = await frame();
    const rl = cam.renderList, at = (o) => rl.indexOf(o);
    const listed = at(belowImg) >= 0 && at(belowImg) < at(mid) && at(mid) < at(cover) && at(cover) < at(onTop);
    cover.setAlpha(0.99);
    await nextFrames(game, 3);
    const s2 = rt.coverStats ? rt.coverStats().skipped : 0;
    await nextFrames(game, 3);
    const s3 = rt.coverStats ? rt.coverStats().skipped : 0;
    const detail = !rt.coverStats ? "not installed" : !groups.includes("covers") ? "group off" : !(s1 > s0) ? "nothing skipped under the cover"
      : own !== fast ? "screen differs: " + own + " vs " + fast : !listed ? "skipped objects missing from the render list"
      : s3 !== s2 ? "skipped under a translucent cover" : "";
    if (detail) {
      const f = cover.frame, t = f.source && f.source.glTexture, b = cover.getBounds();
      console.log("[test] cover debug: " + JSON.stringify({ scroll: [cam.scrollX, cam.scrollY], alpha: cam.alpha, rot: cam.rotation, fc: cam.forceComposite,
        camFilters: cam.filters ? [cam.filters.internal.getActive().length, cam.filters.external.getActive().length] : null,
        tex: !!(t && t.webGLTexture), box: t && t.webGLTexture ? Array.from(globalThis.__native.alphaBox(t.webGLTexture, f.cutX, f.cutY, f.cutWidth, f.cutHeight) || []) : null,
        cut: [f.cutX, f.cutY, f.cutWidth, f.cutHeight], kind: cover._pkrCovOk, bounds: [b.x, b.y, b.width, b.height], view: [cam.worldView.x, cam.worldView.y, cam.worldView.width, cam.worldView.height],
        crn: Object.keys(cover.customRenderNodes || {}), tm: cover.tintMode, blend: cover.blendMode, found: !!rt.coverFind(scene.children.list, cam), n: scene.children.list.length }));
    }
    below.destroy(), mid.destroy(), ui.destroy();
    cam.setScroll(sx, sy);
    report("phaser4: an opaque screen-covering image hides what is under it", !detail, detail || "skipped " + (s1 - s0) + " in 35 frames, screen " + own);
  }
  // js/fastpath4.js 6b: rex's BBCodeText (the game's rich text, phaser4-rex-plugins), built the way
  // PokeRogue builds its option lists (constructor, setShadow, setLineSpacing, two setTexts, then its
  // width), gives the same sizes, lines and canvas pixels as rex's own code, with one draw per text;
  // destroyed ones' textures serve the same texts again.
  {
    const sc = game.scene.getScene("test");
    let detail = "";
    try {
      // (a UMD script: evaluated as a classic script it sets globalThis.rexbbcodetextplugin)
      (0, eval)(await (await fetch("./rexbbcodetextplugin4.js")).text());
      game.plugins.install("rexBBCodeTextPlugin", globalThis.rexbbcodetextplugin, true);
    } catch (e) { detail = "plugin: " + e + " " + String(e.stack).slice(0, 300); }
    if (!detail && !rt.rexTextPatched) detail = "not patched";
    if (!detail) {
      const words = ["Leftovers", "All (12)", "[color=#e05040]Big Root[/color]", "↑", "Choice Specs", "Lum Berry"];
      const build = (i) => {
        const s = words[i];
        const t = sc.add.rexBBCodeText(20, 20 + i * 30, s, { fontFamily: "sans-serif", fontSize: "48px", color: "#f8f8f8", padding: { bottom: 6 }, maxLines: 1 });
        t.setScale(1 / 3).setShadow(4, 5, "#606060");
        t.setLineSpacing(20);
        if (i % 2) t.setText(s + " [color=#f89890](" + i + ")[/color]");
        t.setText("[shadow]" + t.text + "[/shadow]");
        return t;
      };
      // half of them in a container (src/fastpath4.c draws its children)
      const box = sc.add.container(0, 0);
      const state = (t) => [t.width, t.height, t.displayWidth, t.displayOriginX, t.getWrappedText().join("|")].join(",");
      const pixels = (t) => Array.from(t.context.getImageData(0, 0, t.canvas.width, t.canvas.height).data).join();
      const round = async (lazy) => {
        fp.set(lazy);
        const s0 = rt.rexTextStats();
        const ts = words.map((_, i) => build(i));
        ts.forEach((t, i) => i % 2 && box.add(t));
        const st = ts.map(state);
        await nextFrames(game, 3);
        const s1 = rt.rexTextStats();
        return { ts, st, px: ts.map(pixels), draws: s1.draws - s0.draws, updates: s1.updates - s0.updates, reused: s1.reused - s0.reused };
      };
      const ref = await round(false);
      ref.ts.forEach((t) => t.destroy());
      const a = await round(true);
      const texs = a.ts.map((t) => t.frame.source.glTexture);
      a.ts.forEach((t) => t.destroy());
      const b = await round(true);
      const reusedTex = b.ts.filter((t, i) => t.frame.source.glTexture === texs[i]).length;
      const st2 = b.ts.map(state);
      b.ts.forEach((t) => t.destroy());
      box.destroy();
      const bad = a.st.findIndex((s, i) => s !== ref.st[i]), badPx = a.px.findIndex((p, i) => p !== ref.px[i]);
      detail = ref.updates ? "rex's own code was patched while off (" + ref.updates + ")"
        : bad >= 0 ? "size or lines of \"" + words[bad] + "\": " + a.st[bad] + " vs " + ref.st[bad]
        : badPx >= 0 ? "pixels of \"" + words[badPx] + "\" differ"
        : a.draws !== words.length ? a.draws + " draws for " + words.length + " texts (" + a.updates + " changes)"
        : a.updates < 3 * words.length ? "only " + a.updates + " changes went through the patch"
        : b.reused !== words.length || reusedTex !== words.length ? "textures reused: " + b.reused + " (" + reusedTex + " the same)"
        : st2.some((s, i) => s !== ref.st[i]) ? "sizes after reuse differ" : "";
    }
    fp.set(true);
    report("phaser4: rex BBCodeText drawn once, when rendered, the same as rex's own drawing", !detail, detail);
  }
  // js/fastpath4.js 8d: a canvas texture reads its canvas back only when its pixel copy is used. Its
  // pixel methods give what Phaser's own code gives on this runtime, for a canvas blank when the
  // texture is made and for one with a drawing, before and after drawing more and update().
  {
    const sc = game.scene.getScene("test");
    let detail = rt.canvasCopySwap ? "" : "not installed";
    if (!detail) {
      const CP = Phaser.Display.Canvas.CanvasPool, px = (p) => (p ? [p.r, p.g, p.b, p.a].join(",") : "none");
      const run = (lazy, drawnFirst) => {
        rt.lazyCanvasCopy = lazy;
        const c = CP.create2D(sc, 64, 48), cx = c.getContext("2d"), key = "copy-test-" + lazy + drawnFirst;
        const draw = () => { cx.fillStyle = "#ff8000", cx.fillRect(0, 0, 64, 48), cx.fillStyle = "#0040ff", cx.fillRect(10, 5, 4, 4); };
        if (drawnFirst) draw();
        const s0 = rt.fp4SetupStats();
        const tex = sc.textures.addCanvas(key, c);
        const s1 = rt.fp4SetupStats();
        const out = [px(tex.getPixel(11, 6)), px(tex.getPixel(40, 40))];
        if (!drawnFirst) draw();
        cx.fillStyle = "#00ff00", cx.fillRect(40, 40, 2, 2);
        tex.update();
        out.push(px(tex.getPixel(11, 6)), px(tex.getPixel(40, 40)));
        sc.textures.remove(key);
        rt.lazyCanvasCopy = true;
        return { out: out.join(" "), copiesWhenMade: s1.lazyCopies - s0.lazyCopies, lazy: s1.lazyTextures - s0.lazyTextures };
      };
      for (const drawnFirst of [false, true]) {
        const ref = run(false, drawnFirst), got = run(true, drawnFirst);
        if (!detail && got.out !== ref.out) detail = (drawnFirst ? "drawn" : "blank") + " canvas: " + got.out + " vs Phaser's " + ref.out;
        if (!detail && (got.copiesWhenMade || got.lazy !== 1)) detail = "read back when made (" + JSON.stringify(got) + ")";
        if (!detail && !/0,255,0,255$/.test(got.out)) detail = "update() didn't read the canvas: " + got.out;
      }
    }
    report("phaser4: a canvas texture copies its pixels only when they are used", !detail, detail);
  }
  // js/fastpath4.js 12: the C emit calls what eventemitter3's calls, in the same order.
  {
    let detail = groups.includes("emit") ? "" : "not installed";
    if (!detail) {
      const out = (0, eval)(await (await fetch("probe_verify_emit.js")).text());
      if (!/^identical: /.test(out)) detail = out.slice(0, 300);
    }
    report("phaser4: native emit calls what eventemitter3 calls", !detail, detail);
  }
  // js/fastpath4.js 13: the input plugin's object list kept with sets gives Phaser's list, order and
  // input states through objects made interactive, destroyed, disabled and enabled again, and new ones.
  {
    const sc = game.scene.getScene("test");
    let detail = groups.includes("inputList") ? "" : "not installed";
    if (!detail) {
      const run = async (on) => {
        fp.set(on);
        const mk = (n) => sc.add.image(10 + n, 10, "atlas", "f0").setName("i" + n).setInteractive();
        const objs = Array.from({ length: 30 }, (_, i) => mk(i));
        await nextFrames(game, 2);
        for (const i of [3, 7, 8, 20]) objs[i].destroy();
        objs[11].disableInteractive(), objs[12].removeInteractive();
        objs[12].setInteractive(); // removed, then made interactive again before the update
        const more = Array.from({ length: 5 }, (_, i) => mk(100 + i));
        more[2].destroy(); // queued and destroyed in the same frame
        await nextFrames(game, 2);
        objs[5].removeInteractive(), objs[5].setInteractive();
        await nextFrames(game, 2);
        const all = objs.concat(more);
        const out = sc.input._list.filter((o) => all.includes(o)).map((o) => o.name).join(",") + " | " +
          all.map((o) => (o.input ? (o.input.enabled ? "e" : "d") : "-")).join("");
        all.forEach((o) => o.scene && o.destroy());
        await nextFrames(game, 2);
        return out + " | left " + sc.input._list.filter((o) => all.includes(o)).length;
      };
      const ref = await run(false), got = await run(true), again = await run(false), got2 = await run(true);
      fp.set(true);
      detail = got !== ref ? got + " vs Phaser's " + ref : again !== ref || got2 !== ref ? "after switching: " + again + " / " + got2 : "";
    }
    report("phaser4: the input plugin's object list kept with sets is Phaser's", !detail, detail);
  }
  // js/fastpath4.js 14: a new DynamicTexture keeps one GPU texture (Phaser 4.2.1 also leaves its
  // TextureSource's first one behind for good), and it draws the same with the first one deleted.
  // Phaser 4.3 deletes it itself: then one GPU texture, and it draws.
  {
    const r = game.renderer, gl = r.gl, sc = game.scene.getScene("test");
    const own = /deleteTexture\(\w+\.source\.glTexture\)/.test(String(Phaser.Textures.DynamicTexture));
    let detail = groups.includes("dynTexture") || own ? "" : "not installed";
    if (!detail) {
      const shown = sc.children.list.filter((o) => o.visible);
      shown.forEach((o) => o.setVisible(false));
      const shot = () => new Promise((res) => game.events.once("postrender", () => {
        const px = new Uint8Array(gl.drawingBufferWidth * gl.drawingBufferHeight * 4);
        gl.readPixels(0, 0, gl.drawingBufferWidth, gl.drawingBufferHeight, gl.RGBA, gl.UNSIGNED_BYTE, px);
        res(px);
      }));
      const run = async (on) => {
        fp.set(on);
        const key = "pkr-dt-" + on, n0 = r.glTextureWrappers.length, s0 = own ? 0 : rt.dynTextureStats.deleted;
        const dt = sc.textures.addDynamicTexture(key, 128, 64);
        dt.fill(0x3366cc, 1, 0, 0, 128, 64).draw(sc.make.image({ key: "atlas", frame: "f2", x: 40, y: 30 }, false)).render();
        const kept = r.glTextureWrappers.length - n0, deleted = own ? 0 : rt.dynTextureStats.deleted - s0;
        const img = sc.add.image(300, 200, key).setScale(2);
        await nextFrames(game, 2);
        const px = await shot();
        img.destroy();
        sc.textures.remove(key);
        await nextFrames(game, 1);
        return { kept, deleted, gone: r.glTextureWrappers.length - n0, px };
      };
      const off = await run(false), on = await run(true);
      fp.set(true);
      shown.forEach((o) => o.setVisible(true));
      let diff = 0, lit = 0;
      for (let i = 0; i < on.px.length; i += 4) { if (on.px[i + 2] !== off.px[i + 2] || on.px[i] !== off.px[i]) diff++; if (off.px[i + 2] > 150) lit++; }
      const vitagl = /SGX543/.test(String(gl.getParameter(gl.RENDERER)));
      const counts = { off: [off.kept, off.deleted, off.gone], on: [on.kept, on.deleted, on.gone] };
      if (own) {
        if (off.kept !== 1 || on.kept !== 1 || off.gone !== 0 || on.gone !== 0) detail = "Phaser's own: textures kept/left " + JSON.stringify(counts);
        else if (!vitagl && (diff || lit < 5000)) detail = "pixels: " + diff + " differ, " + lit + " lit";
      } else if (off.kept !== 2 || on.kept !== 1 || on.deleted !== 1 || off.deleted !== 0 || on.gone !== 0) detail = "textures kept/deleted/left after removal " + JSON.stringify(counts);
      else if (!vitagl && (diff || lit < 5000)) detail = "pixels: " + diff + " differ, " + lit + " lit";
    }
    report("phaser4: a DynamicTexture keeps one GPU texture and draws the same", !detail, detail);
  }
  // js/core.js __pkrPartySlot (gamefix.c "party slots kept"): the party screen's slots given back at
  // the next opening look as the game's code makes them, whatever changed in between, and one whose
  // Pokemon changed, or that the screen left changed, is made again.
  {
    const text = await (await fetch("./partyslots-Pk7rTstJ.js")).text();
    const plain = new Function(text.replace(/export function/g, "function") + "\nreturn { makeParty };")();
    const GP = [Phaser.GameObjects.Container, Phaser.GameObjects.Sprite, Phaser.GameObjects.Image, Phaser.GameObjects.Text].map((c) => c.prototype);
    for (const p of GP) p.setPositionRelative = function (e, t, n) { return this.setPosition(e.x + e.width * (0.5 - 0.5 - e.originX + 0.5 - 0.5) + t, e.y - e.height * e.originY + n); };
    const X = { MODIFIER_TRANSFER: 4, DISCARD: 5, TM_MODIFIER: 6, EVOLUTION_ITEM_MODIFIER: 7, FORM_CHANGE_ITEM_MODIFIER: 8 };
    const mon = (i) => ({ name: "Mon" + i, nick: "Nickname" + i, hp: 50 + i, max: 100, level: 10 + i, gender: i % 3 - 1, shiny: i === 2, variant: 1, fusionVariant: 0, fused: i === 3, status: null,
      isFusion() { return this.fused; }, getNameToRender() { return this.nick; }, getGender() { return this.gender; }, isShiny() { return this.shiny; }, isDoubleShiny() { return this.shiny && this.fused; },
      getBaseVariant() { return this.variant; }, getVariant() { return this.variant; }, getHpRatio() { return Math.round(this.hp / this.max * 100) / 100; }, getMaxHp() { return this.max; },
      getIconAtlasKey: () => "atlas", getIconId: () => "f0", getFusionIconAtlasKey: () => "atlas", getFusionIconId: () => "f1", getMoveset: () => [], isTmCompatible: () => true,
      isEvolutionItemCompatible: () => false, isFormChangeItemCompatible: () => false });
    const make = (mod) => {
      const party = [0, 1, 2, 3, 4, 5].map(mon);
      const v = Object.assign(Object.create(scene), { currentBattle: { double: false, getBattlerCount() { return this.double ? 2 : 1; } }, getPlayerParty: () => party, getMaxExpLevel: () => 14, uiTheme: 0 });
      const addText = (x, y, t, style) => scene.add.text(x, y, t, { fontFamily: "monospace", fontSize: 48, color: style === 2 ? "#f00000" : "#f8f8f8", padding: { top: 2, bottom: 16 } }).setScale(1 / 6).setShadow(4, 5, "#404040");
      const tint = (n) => 0x100000 * (n + 1);
      const { PartyUiHandler, Icons } = mod.makeParty(Phaser, v, { PARTY: 1, PARTY_RED: 2, MESSAGE: 3 }, X, (k) => k, ["NONE", "POISON", "BURN"], { t: (k) => k }, addText,
        (g) => (g < 0 ? "" : g ? "F" : "M"), (g, s) => (g ? "#f89890" : "#40c8f8"), tint);
      // the scene class: its icon method (and the marker its rule adds)
      const ip = Icons.prototype;
      for (const k of Object.getOwnPropertyNames(ip)) if (k !== "constructor") v[k] = ip[k];
      const icons = { icons: new Map(), up: 0, getCurrentOffset(m) { return -m * this.up; },
        addOrUpdate(i, mode) { const e = this.icons.get(i); if (e && e.mode === mode) return; const restY = e ? e.restY : i.y; this.icons.set(i, { mode, restY }); i.y = restY + this.getCurrentOffset(mode); } };
      const box = scene.add.container(0, 0).setVisible(false), slots = scene.add.container(0, 0);
      box.add(slots);
      const h = Object.assign(new PartyUiHandler(), { partyContainer: box, partySlotsContainer: slots, partySlots: [], iconAnimHandler: icons, partyUiMode: 0, cursor: 0, lastCursor: 0, tmMoveId: 1, modifierItemId: 1, partyCancelButton: { select() {} } });
      return { h, v, party, icons, box };
    };
    const describe = (o) => [o.type, o.name, o.x, o.y, o.scaleX, o.scaleY, o.originX, o.originY, o.displayOriginX, o.displayOriginY, o.alpha, o.visible, o.tintTopLeft, !!o.selected, !!o.transfer, !!o.displayList,
      o.preUpdate ? scene.sys.updateList._active.includes(o) || scene.sys.updateList._pending.includes(o) : "", o.type === "Text" ? [o._text, o.width, o.height, JSON.stringify(o.style.toJSON())] : o.texture ? o.texture.key + "/" + o.frame.name : ""].join() +
      (o.list ? "[" + o.list.map(describe).join("\n") + "]" : "");
    const steps = [["same"], ["hp", (p) => { p[0].hp -= 9; }], ["fainted", (p) => { p[1].hp = 0; }], ["status", (p) => { p[2].status = { effect: 1 }; }], ["cured", (p) => { p[2].status = null; }], ["long name", (p) => { p[3].nick = "Averyveryverylongnickname."; }],
      ["level", (p) => { p[4].level = 15; }], ["order", (p) => { p.push(p.shift()); }], ["released", (p) => { p.splice(2, 1, mon(7)); }], ["variant", (p) => { for (const m of p) m.variant = 2; }],
      ["icons up", (p, o) => { o.icons.up = 1; }], ["double", (p, o) => { o.v.currentBattle.double = true; }], ["transfer", (p, o) => { o.h.partyUiMode = 4; }], ["TM", (p, o) => { o.h.partyUiMode = 6; }], ["evolution", (p, o) => { o.h.partyUiMode = 7; }], ["back", (p, o) => { o.h.partyUiMode = 0; }]];
    const a = make(partyChunk), b = make(plain), bad = [];
    const n0 = globalThis.__pkrPartyStats(), lists = scene.children.list.length;
    const each = (o, name) => { o.h.populatePartySlots(); const d = o.h.partySlots.map(describe).join("\n"); // then as a player leaves it: another slot picked, one marked for a swap, a text changed
      o.h.partySlots[o.h.cursor].deselect(); o.h.partySlots[1].select(); o.h.partySlots[2].setTransfer(true); if (name === "level") o.h.partySlots[5].slotDescriptionLabel.setText("able").setVisible(true); o.h.clearPartySlots(); return d; };
    for (const [name, change] of steps) for (const again of ["", " again"]) {
      for (const o of [a, b]) if (change && !again) change(o.party, o);
      const x = each(a, name), y = each(b, name);
      if (x !== y) { const p = x.split("\n"), q = y.split("\n"), i = p.findIndex((l, k) => l !== q[k]); bad.push(name + again + ": " + p[i] + " <> " + q[i]); }
    }
    const n1 = globalThis.__pkrPartyStats(), reused = n1.reused - n0.reused, made = n1.made - n0.made;
    const left = scene.children.list.length - lists;
    const parked = a.box.list.length === 2 ? a.box.list[1].list.slice() : [];
    const idle = parked.length === 6 && !parked.some((s) => s.list.some((o) => o.preUpdate && scene.sys.updateList._active.includes(o) && !scene.sys.updateList._destroy.includes(o)));
    a.box.destroy(); b.box.destroy();
    const gone = parked.every((s) => !s.scene); // destroyed with the screen
    report("phaser4: the party screen's kept slots look as new ones", !bad.length && reused > 80 && left === 0 && idle && gone,
      bad.slice(0, 3).join(" | ") || JSON.stringify({ reused, made, changed: n1.changed - n0.changed, left, idle, gone }));
  }
  // js/bootstrap.js: a game render node's shader program is made between frames once the game adds
  // the node, before its first draw (src/gl.c then builds its variant copies ahead of use), and that
  // draw uses it. Phaser's own nodes are left alone.
  {
    const rn = game.renderer.renderNodes, node = new TestBatchHandler(rn, { name: "TestAhead" });
    const count = () => Object.keys(node.programManager.programs).length;
    rn.addNode("TestAhead", node);
    const before = count();
    await nextFrames(game, 2);
    const made = count(), progs = JSON.stringify(Object.keys(node.programManager.programs));
    node.programManager.getCurrentProgramSuite(); // what its first draw gets
    const detail = before !== 0 || made !== 1 ? "programs " + before + " -> " + made :
      progs !== JSON.stringify(Object.keys(node.programManager.programs)) ? "first draw made another: " + progs : "";
    report("phaser4: a game render node's shader program is made before its first draw", !detail, detail);
  }
  // js/compat.js: with the Phaser these were written for, nothing is reported as not fitting.
  {
    const bad = globalThis.__rt.compat.list().map((i) => i.what + ": " + i.why);
    report("phaser4: every fast path fits this Phaser (js/compat.js)", !bad.length, bad.join(" | "));
  }
  await nextFrames(game, 3); // a still screen again for the probe
  await probe(game, "probe_verify_gl4.js", "__vf4", 8);
  done();
}
run().catch((e) => { report("phaser4: exception", false, String(e && e.stack || e)); done(); });
