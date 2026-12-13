// SPDX-License-Identifier: AGPL-3.0-only
// tests/shaders for Phaser 4 (the game since 2026-12): js/webgl.js's speed rewrites (rewriteShader)
// against the shaders as PokeRogue ships them for Phaser 4. Phaser 4.2.1 composes them here the way
// the game does: PokeRogue's field shader is Phaser's STANDARD_SINGLE with its FieldSpriteEffects
// addition, its sprite shader its own pair (third_party/test/pokerogue/v4, tests/fetch_test_deps.sh),
// and Phaser's own multi-texture shader with 4 units. The sources Phaser hands the GL are recorded,
// then each is compiled as shipped (with fixPhaser4's corrections, which are always on) and as
// rewritten, drawn with the uniform settings the game uses and compared byte for byte, with every
// tint mode. Logs "[test] PASS/FAIL" lines and "[test] DONE ...". On vitaGL (Vita3K in CI) pixels
// can't be read back: there both ways are compiled by the Vita's shader compiler and drawn without
// GL errors, but not compared.
import * as Phaser from "./phaser4.js";

const rt = globalThis.__rt;
const results = [];
function report(name, ok, detail) {
  results.push(ok);
  console.log("[test] " + (ok ? "PASS " : "FAIL ") + name + (detail ? ": " + detail : ""));
}
function done() {
  const failed = results.filter((r) => !r).length;
  console.log("[test] DONE passed=" + (results.length - failed) + " failed=" + failed);
}

// The sources as Phaser passes them, before js/webgl.js's changes.
let recording = null;
const shaderSource = WebGLRenderingContext.prototype.shaderSource;
WebGLRenderingContext.prototype.shaderSource = function (shader, src) {
  if (recording) recording.push(String(src));
  return shaderSource.call(this, shader, src);
};
const recorded = (fn) => {
  recording = [];
  fn();
  const got = recording;
  recording = null;
  const vs = got.find((s) => !/gl_FragColor/.test(s)), fs = got.find((s) => /gl_FragColor/.test(s));
  if (!vs || !fs) throw new Error("no shader pair recorded (" + got.length + " sources)");
  return [vs, fs];
};

const W = 96, H = 32, CELL = 16, UNITS = 4;
const canvas = document.createElement("canvas");
canvas.width = W, canvas.height = H;
const gl = canvas.getContext("webgl");
const vitagl = /SGX543/.test(String(gl.getParameter(gl.RENDERER)));
const vao = gl.getExtension("OES_vertex_array_object");

// 4 textures, 8x8, premultiplied as Phaser 4 uploads them: a fixed palette (the colours the variant
// tests swap) and pseudo-random texels, some transparent (a few with colour left in, which an
// upload without premultiplying would keep) or half transparent.
const PALETTE = [[200, 40, 40], [40, 200, 40], [40, 40, 200], [220, 220, 40]];
let seed = 12345;
const rnd = () => (seed = (seed * 1103515245 + 12345) >>> 0) / 4294967296;
const textures = [];
for (let t = 0; t < UNITS; t++) {
  const px = new Uint8Array(8 * 8 * 4);
  for (let i = 0; i < 64; i++) {
    const c = (i + t) % 3 === 0 ? PALETTE[(i + t) % 4] : [rnd() * 256 | 0, rnd() * 256 | 0, rnd() * 256 | 0];
    const a = i % 11 === 0 ? 0 : i % 7 === 0 ? 128 : 255, keep = i % 22 === 0;
    px.set([...c.map((v) => keep ? v : Math.round(v * a / 255)), a], i * 4);
  }
  const tex = gl.createTexture();
  gl.activeTexture(gl.TEXTURE0 + t);
  gl.bindTexture(gl.TEXTURE_2D, tex);
  gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 8, 8, 0, gl.RGBA, gl.UNSIGNED_BYTE, px);
  for (const [k, v] of [[gl.TEXTURE_MIN_FILTER, gl.NEAREST], [gl.TEXTURE_MAG_FILTER, gl.NEAREST],
    [gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE], [gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE]]) gl.texParameteri(gl.TEXTURE_2D, k, v);
  textures.push(tex);
}

const target = gl.createTexture();
gl.activeTexture(gl.TEXTURE0 + UNITS);
gl.bindTexture(gl.TEXTURE_2D, target);
gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, W, H, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
const fb = gl.createFramebuffer();
gl.bindFramebuffer(gl.FRAMEBUFFER, fb);
gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, target, 0);

// 12 quads of 16x16 in Phaser 4's layout: inPosition 2, inTexCoord 2, inTexDatum 1, inTintEffect 4
// (a secondary colour, and the tint mode / 255 in .a), inTint 4 (per corner). Texture datum i % units,
// tint modes 0 (multiply), 1 (fill), 2 (add), 4 (screen), 5 (overlay), 6 (hard light), 7 (gradient).
const STRIDE = 13, MODES = [0, 1, 2, 4, 5, 6, 7];
function quads(units) {
  const verts = [];
  for (let i = 0; i < 12; i++) {
    const x = (i % 6) * CELL, y = Math.floor(i / 6) * CELL, mode = MODES[i % MODES.length];
    const corner = (cx, cy, k) => [x + cx * CELL, y + cy * CELL, cx, cy, i % units, 0.3, 0.6, 0.9 - 0.1 * k, mode / 255,
      0.2 + 0.2 * k, 1 - 0.15 * k, 0.5 + 0.1 * (i % 5), k === 3 ? 0.5 : 1];
    const [a, b, c, d] = [corner(0, 0, 0), corner(1, 0, 1), corner(0, 1, 2), corner(1, 1, 3)];
    verts.push(...a, ...b, ...c, ...b, ...d, ...c);
  }
  const buf = gl.createBuffer();
  gl.bindBuffer(gl.ARRAY_BUFFER, buf);
  gl.bufferData(gl.ARRAY_BUFFER, new Float32Array(verts), gl.STATIC_DRAW);
  return { buf, count: verts.length / STRIDE };
}

function compile(vsrc, fsrc, fix) {
  rt.shaderFix = fix;
  const shader = (type, src) => {
    const s = gl.createShader(type);
    gl.shaderSource(s, src);
    gl.compileShader(s);
    if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) throw new Error("compile: " + gl.getShaderInfoLog(s));
    return s;
  };
  let fs;
  try {
    fs = shader(gl.FRAGMENT_SHADER, fsrc);
  } finally {
    rt.shaderFix = true;
  }
  const p = gl.createProgram();
  gl.attachShader(p, shader(gl.VERTEX_SHADER, vsrc));
  gl.attachShader(p, fs);
  gl.linkProgram(p);
  if (!gl.getProgramParameter(p, gl.LINK_STATUS)) throw new Error("link: " + gl.getProgramInfoLog(p));
  p.fragSource = gl.getShaderSource(fs); // what the GL got, after js/webgl.js's changes
  return p;
}

const DEFAULTS = {
  time: ["1f", 0.1], dayTint: ["3f", [0.6, 0.5, 0.4]], duskTint: ["3f", [0.9, 0.4, 0.3]],
  nightTint: ["3f", [0.3, 0.3, 0.6]], fieldScale: ["1f", 6], texFrameUv: ["2f", [0, 0]], size: ["2f", [16, 16]],
  texSize: ["2f", [8, 8]], relPosition: ["2f", [8, 8]], vCutoff: ["1f", 1], isOutside: ["1i", 1],
  tintModeFill: ["1f", 1], vSign: ["1f", 1],
};
function render(p, uniforms, q) {
  if (vao) vao.bindVertexArrayOES(null);
  gl.bindFramebuffer(gl.FRAMEBUFFER, fb);
  gl.viewport(0, 0, W, H);
  gl.disable(gl.BLEND);
  gl.clearColor(0, 0, 0, 0);
  gl.clear(gl.COLOR_BUFFER_BIT);
  gl.useProgram(p);
  for (let t = 0; t < UNITS; t++) {
    gl.activeTexture(gl.TEXTURE0 + t);
    gl.bindTexture(gl.TEXTURE_2D, textures[t]);
  }
  const set = (name, type, v) => {
    const loc = gl.getUniformLocation(p, name);
    if (!loc) return;
    if (type === "1f") gl.uniform1f(loc, v);
    else if (type === "1i") gl.uniform1i(loc, v);
    else if (type === "2f") gl.uniform2fv(loc, v);
    else if (type === "3f") gl.uniform3fv(loc, v);
    else if (type === "4f") gl.uniform4fv(loc, v);
    else if (type === "4fv") gl.uniform4fv(loc, new Float32Array(v));
    else if (type === "4iv") gl.uniform4iv(loc, new Int32Array(v));
  };
  const samplers = gl.getUniformLocation(p, "uMainSampler") || gl.getUniformLocation(p, "uMainSampler[0]");
  if (samplers) gl.uniform1iv(samplers, [0, 1, 2, 3]);
  gl.uniformMatrix4fv(gl.getUniformLocation(p, "uProjectionMatrix"), false,
    new Float32Array([2 / W, 0, 0, 0, 0, 2 / H, 0, 0, 0, 0, 0, 0, -1, -1, 0, 1]));
  set("uResolution", "2f", [W, H]);
  // Every uniform the shaders have, zeroed first (a program keeps its values between cases).
  for (const [n, t] of [["time", "1f"], ["ignoreTimeTint", "1i"], ["isOutside", "1i"], ["teraTime", "1f"],
    ["hasShadow", "1i"], ["yCenter", "1i"], ["fieldScale", "1f"], ["vCutoff", "1f"], ["yOffset", "1f"],
    ["yShadowOffset", "1f"], ["terrainColorRatio", "1f"]]) set(n, t, 0);
  for (const n of ["overrideTint", "dayTint", "duskTint", "nightTint", "teraColor", "terrainColor"]) set(n, "3f", [0, 0, 0]);
  for (const n of ["relPosition", "texFrameUv", "size", "texSize"]) set(n, "2f", [0, 0]);
  set("tone", "4f", [0, 0, 0, 0]);
  for (const n of ["baseVariantColors", "variantColors", "spriteColors"]) set(n, "4fv", new Array(128).fill(0));
  set("fusionSpriteColors", "4iv", new Array(128).fill(0));
  for (const [n, [t, v]] of Object.entries(uniforms)) set(n, t, v);

  gl.bindBuffer(gl.ARRAY_BUFFER, q.buf);
  const attrs = [["inPosition", 2, 0], ["inTexCoord", 2, 2], ["inTexDatum", 1, 4], ["inTintEffect", 4, 5], ["inTint", 4, 9]];
  for (const [name, size, off] of attrs) {
    const loc = gl.getAttribLocation(p, name);
    if (loc < 0) continue;
    gl.enableVertexAttribArray(loc);
    gl.vertexAttribPointer(loc, size, gl.FLOAT, false, STRIDE * 4, off * 4);
  }
  gl.drawArrays(gl.TRIANGLES, 0, q.count);
  const out = new Uint8Array(W * H * 4);
  gl.readPixels(0, 0, W, H, gl.RGBA, gl.UNSIGNED_BYTE, out);
  for (const [name] of attrs) {
    const loc = gl.getAttribLocation(p, name);
    if (loc >= 0) gl.disableVertexAttribArray(loc);
  }
  return out;
}
function diff(a, b) {
  let n = 0, max = 0;
  const cells = new Set();
  for (let i = 0; i < a.length; i++) {
    if (a[i] === b[i]) continue;
    n++, max = Math.max(max, Math.abs(a[i] - b[i]));
    const px = i >> 2, x = px % W, y = Math.floor(px / W);
    cells.add(Math.floor(y / CELL) * 6 + Math.floor(x / CELL));
  }
  return { n, max, quads: [...cells].sort((p, q) => p - q) };
}

const c = (rgb) => rgb.map((v) => v / 255);
const variants = {
  baseVariantColors: ["4fv", [...c(PALETTE[0]), 1, ...c(PALETTE[1]), 1, ...new Array(120).fill(0)]],
  variantColors: ["4fv", [0.1, 0.9, 0.9, 1, 0.9, 0.1, 0.5, 1, ...new Array(120).fill(0)]],
  spriteColors: ["4fv", [...c(PALETTE[2]), 1, ...c(PALETTE[3]), 1, ...new Array(120).fill(0)]],
  fusionSpriteColors: ["4iv", [255, 128, 0, 255, 10, 20, 30, 255, ...new Array(120).fill(0)]],
};
const CASES = {
  sprite: {
    plain: {},
    variants,
    tera: { teraColor: ["3f", [0.8, 0.3, 0.5]], teraTime: ["1f", 0.37] },
    "tera, variants": { ...variants, teraColor: ["3f", [1, 1, 1]], teraTime: ["1f", 0.6] },
    "dusk, inside": { time: ["1f", 0.3], isOutside: ["1i", 0] },
    "night, outside": { time: ["1f", 0.6] },
    "late, outside": { time: ["1f", 0.9] },
    "override tint": { overrideTint: ["3f", [0.2, 0.9, 0.4]] },
    "no time tint": { ignoreTimeTint: ["1i", 1] },
    tone: { tone: ["4f", [10, 20, 30, 0.5]] },
    shadow: { hasShadow: ["1i", 1], vCutoff: ["1f", 0.5], yCenter: ["1i", 1] },
    "shadow, bottom": { hasShadow: ["1i", 1], vCutoff: ["1f", 0.75], relPosition: ["2f", [8, 0]] },
    "shadow, v upward": { hasShadow: ["1i", 1], vCutoff: ["1f", 0.25], vSign: ["1f", -1], relPosition: ["2f", [8, 2]] },
  },
  field: {
    plain: {},
    "dusk, inside": { time: ["1f", 0.4], isOutside: ["1i", 0] },
    "night, outside": { time: ["1f", 0.8] },
    "override tint": { overrideTint: ["3f", [0.2, 0.9, 0.4]] },
    "no time tint": { ignoreTimeTint: ["1i", 1] },
    terrain: { terrainColorRatio: ["1f", 0.5], terrainColor: ["3f", [0.3, 0.7, 0.2]] },
    "terrain, no time tint": { terrainColorRatio: ["1f", 1], terrainColor: ["3f", [0.9, 0.2, 0.6]], ignoreTimeTint: ["1i", 1] },
  },
  standard: { plain: {} },
};

async function boot() {
  const text = async (f) => (await fetch("pokerogue/v4/" + f)).text();
  const files = {
    header: await text("field-sprite-header.glsl"), process: await text("field-sprite-process.glsl"),
    vert: await text("sprite-shader.vert"), frag: await text("sprite-frag-shader.frag"),
  };
  return new Promise((resolve, reject) => {
    new Phaser.Game({
      type: Phaser.WEBGL, width: 64, height: 64, banner: false, audio: { noAudio: true },
      scene: {
        create() {
          try {
            const renderer = this.sys.renderer, RN = Phaser.Renderer.WebGL.RenderNodes, nodes = renderer.renderNodes;
            // As PokeRogue's FieldSpriteBatchHandler and SpriteBatchHandler (src/render-nodes).
            const field = new RN.BatchHandlerQuadSingle(nodes, { name: "TestField", shaderName: "PKR_FIELD_SPRITE_SINGLE", instancesPerBatch: 1 });
            field.programManager.addAddition({ name: "FieldSpriteEffects", additions: { fragmentHeader: files.header, fragmentProcess: files.process } });
            const sprite = new RN.BatchHandlerQuadSingle(nodes, {
              name: "TestSprite", shaderName: "PKR_SPRITE_SINGLE", instancesPerBatch: 1,
              vertexSource: files.vert, fragmentSource: files.frag, shaderAdditions: [],
            });
            const standard = nodes.getNode("BatchHandlerQuad");
            const compose = (h, units) => recorded(() => {
              h.finalizeTextureCount(units);
              if (!h.programManager.getCurrentProgramSuite()) throw new Error(h.name + ": no program");
            });
            const out = { field: [...compose(field, 1), 1], sprite: [...compose(sprite, 2), 2], standard: [...compose(standard, UNITS), UNITS] };
            this.game.loop.sleep();
            resolve(out);
          } catch (e) {
            reject(e);
          }
        },
      },
    });
  });
}

async function run() {
  if (!rt || !rt.rewriteShader) throw new Error("js/webgl.js has no rewriteShader");
  if (vitagl) console.log("[test] note: vitaGL: pixel readback not available, pixels not compared");
  const shaders = await boot();
  const expected = {
    sprite: ["colour loops (2)", "tera", "day/night", "day/night colour", "shadow tests"],
    field: ["day/night", "day/night colour", "terrain", "transparent early"],
    standard: ["texture pick (4)"],
  };
  const marks = {
    "colour loops (2)": /(\[0\]\.a|\[0\]\[3\]) != 0\.0\) \{ if \(pkr_texture\.a > 0\.0\)/, tera: /if \(all\(lessThan\(vec3\(0\.0\), teraColor\)\)\) \{ if/,
    "day/night": /if \(!ignoreTimeTint\) \{ if/, terrain: /if \(terrainColorRatio > 0\.0 &&[^{]*\) \{ if \(outTexCoord\.y < terrainColorRatio/,
    "texture pick (4)": /vec4 pkr_t3 = texture2D[^;]*; float pkr_datum = /, "transparent early": /if \(fragColor\.a == 0\.0\) \{ gl_FragColor = vec4\(0\.0\); return; \}/,
    "day/night colour": /\/\*pkr\|(color|fragColor)\.rgb = \1\.rgb \* pkr_tintMul \+ pkr_tintAdd;\*\//, "shadow tests": /if \(spriteY >= 0\.9\) \{ if \(color\.a == 0\.0 \|\| yOverflow\)/,
  };
  for (const [name, [vsrc, fsrc, units]] of Object.entries(shaders)) {
    let orig, fixed;
    try {
      orig = compile(vsrc, fsrc, false);
      fixed = compile(vsrc, fsrc, true);
    } catch (e) {
      report(name + ": compiles", false, String(e && e.message || e));
      continue;
    }
    const want = expected[name], missing = want.filter((r) => !marks[r].test(fixed.fragSource) || marks[r].test(orig.fragSource));
    report(name + ": rewrites applied (" + want.join(", ") + ")", !missing.length, missing.length ? "missing: " + missing.join(", ") : "");
    const q = quads(units);
    if (vitagl) {
      while (gl.getError()) { /* earlier errors aren't this shader's */ }
      for (const uniforms of Object.values(CASES[name])) {
        render(orig, { ...DEFAULTS, ...uniforms }, q);
        render(fixed, { ...DEFAULTS, ...uniforms }, q);
      }
      const err = gl.getError();
      report(name + ": draws (both ways, every case) without GL errors", !err, err ? "GL error " + err : "");
      continue;
    }
    let reference = null;
    for (const [label, uniforms] of Object.entries(CASES[name])) {
      const u = { ...DEFAULTS, ...uniforms };
      const drawn = gl.pkrShaderVariants().draws;
      const a = render(orig, u, q), b = render(fixed, u, q), d = diff(a, b);
      // A copy without some effects (gl.c's shader variants) is compiled as a different shader: the
      // compiler may round the rest one step differently. Leaving out an effect that's on changes
      // far more than that.
      const copy = gl.pkrShaderVariants().draws > drawn, ok = d.n === 0 || (copy && d.max <= 1);
      const lit = a.some((v, i) => i % 4 === 3 && v !== 0);
      report(name + ", " + label + ": same pixels" + (copy ? " (variant)" : ""), ok && lit,
        d.n ? d.n + " bytes differ (max " + d.max + ", quads " + d.quads.join(",") + ")" +
          (ok ? ": within 1/255, the copy's rounding" : "") : lit ? "" : "nothing drawn");
      if (!reference) reference = a;
      else if (!diff(reference, a).n) report(name + ", " + label + ": the settings change the picture", false, "same as plain");
    }
  }
  const v = gl.pkrShaderVariants();
  report("shader variants built and drawn with (gl.c)", v.built > 0 && v.draws > 0, v.built + " built, " + v.draws + " draws");
  done();
}
run().catch((e) => { report("harness", false, e + "\n" + (e && e.stack)); done(); });
