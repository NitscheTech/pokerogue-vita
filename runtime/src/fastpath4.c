// SPDX-License-Identifier: AGPL-3.0-only
// Native fast paths for Phaser 4 (js/fastpath4.js installs them after checking Phaser's code).
// Each mirrors a Phaser 4.3.0 function step for step (4.2.1 before 1.2.6), so the GL calls and vertex data stay the same
// (tests/phaser4 compares them, call by call, with Phaser's own code).

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "host.h"
#include "quickjs.h"

enum {
    U_glUniforms, U_entries, U_value, U_length, U_location, U_type, U_size, U_isMatrix, U_set, U_setV,
    U_COUNT
};
static const char *const u_names[U_COUNT] = {
    "glUniforms", "entries", "value", "length", "location", "type", "size", "isMatrix", "set", "setV",
};
static JSAtom UA[U_COUNT];
static bool u_ready;

static void u_setup(JSContext *ctx) {
    if (u_ready) return;
    for (int i = 0; i < U_COUNT; i++) UA[i] = JS_NewAtom(ctx, u_names[i]);
    u_ready = true;
}

static inline bool is_num(JSValueConst v, double *d) {
    int tag = JS_VALUE_GET_TAG(v);
    if (tag == JS_TAG_INT) { *d = JS_VALUE_GET_INT(v); return true; }
    if (JS_TAG_IS_FLOAT64(tag)) { *d = JS_VALUE_GET_FLOAT64(v); return true; }
    return false;
}

// WebGLProgramWrapper.js isDifferent: a !== b, unless both are NaN or undefined.
static bool nan_or_undef(JSValueConst v) {
    double d;
    if (JS_IsUndefined(v)) return true;
    return is_num(v, &d) && isnan(d);
}
static bool is_different(JSContext *ctx, JSValueConst a, JSValueConst b) {
    if (JS_IsStrictEqual(ctx, a, b)) return false;
    return !(nan_or_undef(a) && nan_or_undef(b));
}
// A Float32Array's or Int32Array's elements (kind 1 / 2), else NULL (kind 0).
static void *typed(JSContext *ctx, JSValueConst v, int *kind, uint32_t *len) {
    *kind = 0;
    if (!JS_IsObject(v)) return NULL;
    int t = JS_GetTypedArrayType(v);
    if (t != JS_TYPED_ARRAY_FLOAT32 && t != JS_TYPED_ARRAY_INT32) return NULL;
    size_t off, blen, bpe, size;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, v, &off, &blen, &bpe);
    if (JS_IsException(ab)) { JS_FreeValue(ctx, JS_GetException(ctx)); return NULL; }
    uint8_t *p = JS_GetArrayBuffer(ctx, &size, ab);
    JS_FreeValue(ctx, ab); // the typed array keeps its buffer alive
    if (!p) return NULL;
    *kind = t == JS_TYPED_ARRAY_FLOAT32 ? 1 : 2;
    *len = (uint32_t)(blen / bpe);
    return p + off;
}

static int call_setter(JSContext *ctx, JSValueConst fn, JSValueConst gl, int argc, JSValueConst *argv) {
    JSValue r = JS_Call(ctx, fn, gl, argc, argv);
    if (JS_IsException(r)) return -1;
    JS_FreeValue(ctx, r);
    return 0;
}

// WebGLProgramWrapper._processUniformRequest(name, value) for this = pw; glu: pw.glUniforms.entries.
static int process_request(JSContext *ctx, JSValueConst pw, JSValueConst glu, JSAtom name, JSValueConst value,
                           JSValueConst gl, JSValueConst constants) {
    (void)pw;
    JSPropertyDescriptor desc;
    int own = JS_GetOwnProperty(ctx, &desc, glu, name); // glUniforms.get: entries.hasOwnProperty(key)
    if (own < 0) return -1;
    JSValue uniform = JS_UNDEFINED;
    if (own) {
        uniform = desc.value;
        JS_FreeValue(ctx, desc.getter);
        JS_FreeValue(ctx, desc.setter);
    }
    int rc = -1;
    JSValue uv = JS_UNDEFINED, len = JS_UNDEFINED, loc = JS_UNDEFINED, type = JS_UNDEFINED, size = JS_UNDEFINED;
    JSValue setter = JS_UNDEFINED, ismat = JS_UNDEFINED, fn = JS_UNDEFINED, comps[4] = {JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED};
    if (!JS_ToBool(ctx, uniform)) { rc = 0; goto done; }
    uv = JS_GetProperty(ctx, uniform, UA[U_value]);
    if (JS_IsException(uv)) goto done;
    len = JS_GetProperty(ctx, uv, UA[U_length]);
    if (JS_IsException(len)) goto done;
    bool array_case = JS_ToBool(ctx, len);
    if (array_case) {
        bool different = false;
        int kind;
        uint32_t n;
        void *p = typed(ctx, uv, &kind, &n);
        if (p) {
            int vkind;
            uint32_t vn;
            void *vp = typed(ctx, value, &vkind, &vn);
            for (uint32_t i = 0; i < n; i++) {
                double a = kind == 1 ? ((float *)p)[i] : ((int32_t *)p)[i];
                JSValue b;
                if (vp) b = i < vn ? JS_NewFloat64(ctx, vkind == 1 ? ((float *)vp)[i] : ((int32_t *)vp)[i]) : JS_UNDEFINED;
                else {
                    b = JS_GetPropertyUint32(ctx, value, i);
                    if (JS_IsException(b)) goto done;
                }
                // Phaser 4.3: store first, then compare the stored value with the previous one
                // (a float that loses precision when stored then counts as unchanged).
                double stored;
                if (kind == 1) {
                    double d;
                    if (JS_ToFloat64(ctx, &d, b)) { JS_FreeValue(ctx, b); goto done; }
                    ((float *)p)[i] = (float)d;
                    stored = ((float *)p)[i];
                } else {
                    int32_t k;
                    if (JS_ToInt32(ctx, &k, b)) { JS_FreeValue(ctx, b); goto done; }
                    ((int32_t *)p)[i] = k;
                    stored = k;
                }
                JS_FreeValue(ctx, b);
                if (a != stored && !(isnan(a) && isnan(stored))) different = true;
            }
        } else {
            int64_t n64;
            if (JS_GetLength(ctx, uv, &n64)) goto done;
            for (int64_t i = 0; i < n64; i++) {
                JSValue a = JS_GetPropertyInt64(ctx, uv, i), b = JS_GetPropertyInt64(ctx, value, i);
                if (JS_IsException(a) || JS_IsException(b)) { JS_FreeValue(ctx, a); JS_FreeValue(ctx, b); goto done; }
                if (JS_SetPropertyInt64(ctx, uv, i, JS_DupValue(ctx, b)) < 0) { JS_FreeValue(ctx, a); JS_FreeValue(ctx, b); goto done; }
                JS_FreeValue(ctx, b);
                b = JS_GetPropertyInt64(ctx, uv, i); // the stored value
                if (JS_IsException(b)) { JS_FreeValue(ctx, a); goto done; }
                if (is_different(ctx, a, b)) different = true;
                JS_FreeValue(ctx, a);
                JS_FreeValue(ctx, b);
            }
        }
        if (!different) { rc = 0; goto done; }
    } else {
        if (!is_different(ctx, uv, value)) { rc = 0; goto done; }
        JS_FreeValue(ctx, uv);
        uv = JS_DupValue(ctx, value);
        if (JS_SetProperty(ctx, uniform, UA[U_value], JS_DupValue(ctx, value)) < 0) goto done;
    }
    loc = JS_GetProperty(ctx, uniform, UA[U_location]);
    type = JS_GetProperty(ctx, uniform, UA[U_type]);
    size = JS_GetProperty(ctx, uniform, UA[U_size]);
    if (JS_IsException(loc) || JS_IsException(type) || JS_IsException(size)) goto done;
    JSAtom ta = JS_ValueToAtom(ctx, type);
    if (ta == JS_ATOM_NULL) goto done;
    setter = JS_GetProperty(ctx, constants, ta); // renderer.shaderSetters.constants[type]
    JS_FreeAtom(ctx, ta);
    if (JS_IsException(setter)) goto done;
    ismat = JS_GetProperty(ctx, setter, UA[U_isMatrix]);
    if (JS_IsException(ismat)) goto done;
    double sz;
    if (JS_ToBool(ctx, ismat)) {
        fn = JS_GetProperty(ctx, setter, UA[U_set]);
        JSValueConst args[3] = {loc, JS_FALSE, uv};
        rc = JS_IsException(fn) ? -1 : call_setter(ctx, fn, gl, 3, args);
    } else if (is_num(size, &sz) ? sz > 1 : 0) {
        fn = JS_GetProperty(ctx, setter, UA[U_setV]);
        JSValueConst args[2] = {loc, uv};
        rc = JS_IsException(fn) ? -1 : call_setter(ctx, fn, gl, 2, args);
    } else {
        JSValue ssz = JS_GetProperty(ctx, setter, UA[U_size]);
        if (JS_IsException(ssz)) goto done;
        double s = 0;
        int known = is_num(ssz, &s);
        JS_FreeValue(ctx, ssz);
        int k = known && (s == 1 || s == 2 || s == 3 || s == 4) ? (int)s : 0;
        if (!k) { rc = 0; goto done; } // the switch has no case for it
        fn = JS_GetProperty(ctx, setter, UA[U_set]);
        if (JS_IsException(fn)) goto done;
        JSValueConst args[5];
        args[0] = loc;
        if (k == 1) args[1] = value;
        else {
            for (int i = 0; i < k; i++) {
                comps[i] = JS_GetPropertyUint32(ctx, value, i);
                if (JS_IsException(comps[i])) goto done;
                args[1 + i] = comps[i];
            }
        }
        rc = call_setter(ctx, fn, gl, 1 + k, args);
    }
done:
    for (int i = 0; i < 4; i++) JS_FreeValue(ctx, comps[i]);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, ismat);
    JS_FreeValue(ctx, setter);
    JS_FreeValue(ctx, size);
    JS_FreeValue(ctx, type);
    JS_FreeValue(ctx, loc);
    JS_FreeValue(ctx, len);
    JS_FreeValue(ctx, uv);
    JS_FreeValue(ctx, uniform);
    return rc;
}

// p4BindUniforms(programWrapper, uniformRequests, gl, constants): the request part of Phaser 4.3's
// WebGLProgramWrapper.bind: when the Map holds requests, each of its entries in for-in order, then
// the Map starts again with an empty object.
static JSValue js_p4_bind_uniforms(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (argc < 4) return JS_ThrowTypeError(ctx, "p4BindUniforms: 4 arguments");
    u_setup(ctx);
    JSValueConst pw = argv[0], map = argv[1], gl = argv[2], constants = argv[3];
    JSValue sz = JS_GetProperty(ctx, map, UA[U_size]);
    if (JS_IsException(sz)) return JS_EXCEPTION;
    double size;
    int bad = JS_ToFloat64(ctx, &size, sz); // uniformRequests.size > 0
    JS_FreeValue(ctx, sz);
    if (bad) return JS_EXCEPTION;
    if (!(size > 0)) return JS_UNDEFINED;
    JSValue req = JS_GetProperty(ctx, map, UA[U_entries]);
    if (JS_IsException(req)) return JS_EXCEPTION;
    JSValue gu = JS_GetProperty(ctx, pw, UA[U_glUniforms]);
    if (JS_IsException(gu)) { JS_FreeValue(ctx, req); return JS_EXCEPTION; }
    JSValue glu = JS_GetProperty(ctx, gu, UA[U_entries]);
    JS_FreeValue(ctx, gu);
    if (JS_IsException(glu)) { JS_FreeValue(ctx, req); return JS_EXCEPTION; }
    JSPropertyEnum *tab;
    uint32_t n;
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, req, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)) {
        JS_FreeValue(ctx, glu);
        JS_FreeValue(ctx, req);
        return JS_EXCEPTION;
    }
    int rc = 0;
    for (uint32_t i = 0; i < n && !rc; i++) {
        JSValue v = JS_GetProperty(ctx, req, tab[i].atom);
        if (JS_IsException(v)) { rc = -1; break; }
        rc = process_request(ctx, pw, glu, tab[i].atom, v, gl, constants);
        JS_FreeValue(ctx, v);
    }
    JS_FreePropertyEnum(ctx, tab, n);
    JS_FreeValue(ctx, glu);
    JS_FreeValue(ctx, req);
    if (rc) return JS_EXCEPTION;
    if (JS_SetProperty(ctx, map, UA[U_entries], JS_NewObject(ctx)) < 0) return JS_EXCEPTION;
    if (JS_SetProperty(ctx, map, UA[U_size], JS_NewInt32(ctx, 0)) < 0) return JS_EXCEPTION;
    return JS_UNDEFINED;
}

// p4ApplyUniforms(uniforms, requestsMap): ProgramManager.applyUniforms(program) where
// program.setUniform is WebGLProgramWrapper's (uniformRequests.set(name, value), Phaser's Map.set).
// Returns the Map's new size.
static JSValue js_p4_apply_uniforms(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (argc < 3) return JS_ThrowTypeError(ctx, "p4ApplyUniforms: 3 arguments");
    JSValueConst uniforms = argv[0], entries = argv[1];
    double size;
    if (JS_ToFloat64(ctx, &size, argv[2])) return JS_EXCEPTION;
    JSPropertyEnum *tab;
    uint32_t n;
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, uniforms, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)) return JS_EXCEPTION;
    int rc = 0;
    for (uint32_t i = 0; i < n && !rc; i++) {
        JSValue v = JS_GetProperty(ctx, uniforms, tab[i].atom);
        if (JS_IsException(v)) { rc = -1; break; }
        int has = JS_GetOwnProperty(ctx, NULL, entries, tab[i].atom);
        if (has < 0) { JS_FreeValue(ctx, v); rc = -1; break; }
        if (!has) size++;
        if (JS_SetProperty(ctx, entries, tab[i].atom, v) < 0) rc = -1;
    }
    JS_FreePropertyEnum(ctx, tab, n);
    return rc ? JS_EXCEPTION : JS_NewFloat64(ctx, size);
}

// ---- Sprites, images and texts: SubmitterQuad.run with TexturerImage, TransformerImage and
// BatchHandlerQuad.batch, and the container renderer that calls it ----
//
// Phaser 4.3.0's code, step for step: matrices are Float32Arrays (each store rounds to float32, each
// expression is computed in doubles), Math.round is js_round, tints are Utils.getTintAppendFloatAlpha.
// Anything not the default (a tinter node, a cropped frame, another texturer or transformer, lighting,
// a batch handler of the game's own) is either handed to Phaser's own function or, for the game's
// batch handlers, called with the same arguments Phaser would pass.

#define RA(X) \
    X(frame) X(cutWidth) X(cutHeight) X(source) X(resolution) X(uvSource) X(frameWidth) X(frameHeight) \
    X(x) X(y) X(u0) X(v0) X(u1) X(v1) X(displayOriginX) X(displayOriginY) X(customPivot) X(realWidth) \
    X(realHeight) X(flipX) X(flipY) X(camera) X(useCanvas) X(forceComposite) X(filters) X(external) \
    X(internal) X(length) X(matrix) X(matrixCombined) X(scrollX) X(scrollY) X(scrollFactorX) \
    X(scrollFactorY) X(rotation) X(scaleX) X(scaleY) X(quad) X(_calcMatrix) X(_spriteMatrix) \
    X(vertexRoundMode) X(roundPixels) X(tintMode) X(tintTopLeft) X(tintTopRight) X(tintBottomLeft) \
    X(tintBottomRight) X(_alphaTL) X(_alphaTR) X(_alphaBL) X(_alphaBR) X(tint2TopLeft) X(tint2TopRight) \
    X(tint2BottomLeft) X(tint2BottomRight) X(isCropped) X(run) X(onRunBegin) X(onRunEnd) \
    X(setRenderOptions) X(_renderOptions) X(customRenderNodes) X(defaultRenderNodes) X(batchHandler) \
    X(batch) X(glTexture) X(displayTexture) X(texture) X(lighting) X(smoothPixelArt) X(scene) X(sys) \
    X(game) X(config) X(alphaStrategy) X(instanceCount) X(manager) X(setCurrentBatchNode) \
    X(updateRenderOptions) X(nextRenderOptions) X(renderOptions) X(multiTexturing) X(selfShadow) \
    X(selfShadowPenumbra) X(selfShadowThreshold) X(texRes) X(_renderOptionsChanged) X(updateShaderConfig) \
    X(batchTextures) X(batchUnit) X(currentBatchEntry) X(maxTexturesPerBatch) X(pushCurrentBatchEntry) \
    X(unit) X(floatsPerInstance) X(vertexBufferLayout) X(buffer) X(viewF32) X(count) X(instancesPerBatch) \
    X(addToRenderList) X(renderList) X(Submitter) X(Texturer) X(Transformer) X(list) X(localTransform) \
    X(blendMode) X(getClone) X(setBlendMode) X(use) X(release) X(alpha) X(willRender) X(displayList) \
    X(active) X(renderFlags) X(cameraFilter) X(id) X(alphaTopLeft) X(alphaTopRight) X(alphaBottomLeft) \
    X(alphaBottomRight) X(setScrollFactor) X(setAlpha) X(renderWebGLStep) X(_renderSteps) X(width) \
    X(height) X(getViewMatrix) X(willRoundVertices) X(safe) X(safeAuto) X(full) X(fullAuto) X(push) X(_alpha) X(vertices) X(vx) X(vy) X(u) X(v) X(tint) \
    X(BatchHandler) X(_text) X(getTextBounds) X(characters) X(glyph) X(code) X(i) X(w) X(h) X(dropShadowX) \
    X(dropShadowY) X(dropShadowColor) X(dropShadowAlpha) X(charColors) X(tintEffect) X(tintTL) X(tintTR) \
    X(tintBL) X(tintBR) X(_pkrTextDirty) X(_pkrTrim)

enum {
#define X(n) A_##n,
    RA(X)
#undef X
    A_COUNT
};
static const char *const a_names[A_COUNT] = {
#define X(n) #n,
    RA(X)
#undef X
};
static JSAtom AT[A_COUNT];

// Phaser's functions the fast paths stand in for, or check for (js/fastpath4.js renderSetup).
enum {
    F_runJS, F_setRenderOptions, F_batch, F_updateRenderOptions, F_batchTextures, F_texRun, F_trRun,
    F_runBegin, F_runEnd, F_willRender, F_willRound, F_getViewMatrix, F_addToRenderList, F_spriteRender,
    F_imageRender, F_textRender, F_containerJS, F_renderStep, F_protoOk, F_nineJS, F_btJS, F_textLazy, F_textDraw,
    F_COUNT
};
static const char *const f_names[F_COUNT] = {
    "runJS", "setRenderOptions", "batch", "updateRenderOptions", "batchTextures", "texRun", "trRun",
    "runBegin", "runEnd", "willRender", "willRound", "getViewMatrix", "addToRenderList", "spriteRender",
    "imageRender", "textRender", "containerJS", "renderStep", "protoOk", "nineJS", "btJS", "textLazy", "textDraw",
};
static JSValue FN[F_COUNT];
static JSValue run_fn; // the native SubmitterQuad.run
static JSValue container_fn; // the native ContainerWebGLRenderer
static JSValue nine_fn;      // the native NineSliceWebGLRenderer
static JSValue bt_fn;        // the native BitmapTextWebGLRenderer
static JSValue batch_fn;     // the native BatchHandlerQuad.batch
static JSValue nine_ro;      // its render options ({ multiTexturing: true }, as Phaser's)
static JSValue trim_fn;      // js/fastpath4.js trimInfo(batchHandler, frame), or undefined: no trimming
static int render_mask = 15, skip_check = -1;
static bool r_ready, r_on;
// What ran (p4RenderStats, for tests and the log): objects submitted in C (with Phaser's batch
// handler / with the game's), container children passed the multipliers, children rendered with
// Phaser's round trip, runs left to Phaser's SubmitterQuad.run.
static double st_trim; // quads drawn trimmed
static double st_native, st_custom, st_child_fast, st_child_ct, st_child_slow, st_run_js, st_nine, st_bt, st_bt_chars, st_child_set, st_child_set_fast, st_batch;

// Prototypes of children whose alpha / scroll factor accessors and methods are Phaser's (asked of
// js/fastpath4.js protoOk once per prototype): 1, an object with Phaser's Alpha (the container
// passes it the multipliers instead of setting and restoring them); 2, a container with Phaser's
// AlphaSingle and Container.setScrollFactor (child_container); 3, an object with AlphaSingle and
// ScrollFactor (a nine-slice: child_nine); 0, none of them.
#define PROTO_CACHE 64
static JSValue proto_seen[PROTO_CACHE];
static int8_t proto_ok[PROTO_CACHE];
static int proto_n;

static inline bool same_fn(JSValueConst a, JSValueConst b) {
    return JS_VALUE_GET_TAG(a) == JS_TAG_OBJECT && JS_VALUE_GET_TAG(b) == JS_TAG_OBJECT &&
           JS_VALUE_GET_PTR(a) == JS_VALUE_GET_PTR(b);
}
static inline bool same_obj(JSValueConst a, JSValueConst b) { return same_fn(a, b); }

static double to_num(JSContext *ctx, JSValueConst v) {
    double d;
    if (is_num(v, &d)) return d;
    if (JS_ToFloat64(ctx, &d, v)) { JS_FreeValue(ctx, JS_GetException(ctx)); return NAN; }
    return d;
}
// o[atom] as a number (ToNumber). -1 on an exception.
static int gnum(JSContext *ctx, JSValueConst o, int a, double *out) {
    JSValue v = JS_GetProperty(ctx, o, AT[a]);
    if (JS_IsException(v)) return -1;
    double d;
    if (is_num(v, &d)) { *out = d; return 0; }
    int r = JS_ToFloat64(ctx, out, v);
    JS_FreeValue(ctx, v);
    return r ? -1 : 0;
}
static int gbool(JSContext *ctx, JSValueConst o, int a, bool *out) {
    JSValue v = JS_GetProperty(ctx, o, AT[a]);
    if (JS_IsException(v)) return -1;
    int r = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    if (r < 0) return -1;
    *out = r;
    return 0;
}
static int sset(JSContext *ctx, JSValueConst o, int a, JSValue v) { return JS_SetProperty(ctx, o, AT[a], v) < 0 ? -1 : 0; }
static int snum(JSContext *ctx, JSValueConst o, int a, double d) { return sset(ctx, o, a, JS_NewFloat64(ctx, d)); }
static JSValue call_m(JSContext *ctx, JSValueConst o, int a, int argc, JSValueConst *argv) {
    JSValue f = JS_GetProperty(ctx, o, AT[a]);
    if (JS_IsException(f)) return f;
    JSValue r = JS_Call(ctx, f, o, argc, argv);
    JS_FreeValue(ctx, f);
    return r;
}
static int call_v(JSContext *ctx, JSValueConst o, int a, int argc, JSValueConst *argv) {
    JSValue r = call_m(ctx, o, a, argc, argv);
    if (JS_IsException(r)) return -1;
    JS_FreeValue(ctx, r);
    return 0;
}
// A Float32Array's elements (n of them at least), or NULL.
static float *f32n(JSContext *ctx, JSValueConst arr, uint32_t n) {
    int kind;
    uint32_t len;
    float *p = typed(ctx, arr, &kind, &len);
    return p && kind == 1 && len >= n ? p : NULL;
}
static float *mat_of(JSContext *ctx, JSValueConst tm) {
    JSValue m = JS_GetProperty(ctx, tm, AT[A_matrix]);
    if (JS_IsException(m)) { JS_FreeValue(ctx, JS_GetException(ctx)); return NULL; }
    float *p = f32n(ctx, m, 6);
    JS_FreeValue(ctx, m); // the TransformMatrix keeps its array
    return p;
}

// Math.sin / Math.cos are QuickJS's calls of sin() and cos(); called through these, the compiler
// can't merge a sin and a cos of the same angle into one sincos(), whose results can differ in the
// last bit (it did on x86-64: a sprite in a rotated container one float step off).
static double (*volatile m_sin)(double) = sin;
static double (*volatile m_cos)(double) = cos;

// JS's Math.round, bit for bit (QuickJS's js_math_round; the same as src/fastpath.c's).
static double js_round(double a) {
    union { double d; uint64_t u; } v = {a};
    unsigned e = (v.u >> 52) & 0x7ff;
    if (e < 1023) {
        if (e == 1023 - 1 && v.u != 0xbfe0000000000000ull) v.u = (v.u & (1ull << 63)) | (1023ull << 52);
        else v.u &= 1ull << 63;
    } else if (e < 1023 + 52) {
        uint64_t one = 1ull << (52 - (e - 1023));
        v.u += (one >> 1) - (v.u >> 63);
        v.u &= ~(one - 1);
    }
    return v.d;
}
// ToInt32 (x | 0).
static int32_t to_i32(double d) {
    if (!isfinite(d)) return 0;
    d = trunc(d);
    if (d >= -2147483648.0 && d <= 2147483647.0) return (int32_t)d;
    d = fmod(d, 4294967296.0);
    if (d < 0) d += 4294967296.0;
    return (int32_t)(uint32_t)d;
}
// Utils.getTintAppendFloatAlpha(rgb, a): ((((a * 255) | 0) & 0xff) << 24 | rgb) >>> 0
static uint32_t tint_alpha(double rgb, double a) {
    uint32_t ua = (uint32_t)to_i32(a * 255) & 0xff;
    return (ua << 24) | (uint32_t)to_i32(rgb);
}
// Clamp(v, 0, 1): Math.max(0, Math.min(1, v)), NaN and -0 as JS has them.
static double clamp01(double v) {
    if (isnan(v)) return v;
    double m = (v < 1 || (v == 1)) ? v : 1;          // Math.min(1, v)
    if (m == 0) return 0;                            // Math.max(0, ±0) is +0
    return m > 0 ? m : 0;
}

// Camera.getViewMatrix(forceComposite) (Phaser's own if a camera has another).
static JSValue view_matrix(JSContext *ctx, JSValueConst camera, bool force) {
    JSValue f = JS_GetProperty(ctx, camera, AT[A_getViewMatrix]);
    if (JS_IsException(f)) return f;
    if (!same_fn(f, FN[F_getViewMatrix])) {
        JSValue arg = JS_NewBool(ctx, force);
        JSValue r = JS_Call(ctx, f, camera, 1, &arg);
        JS_FreeValue(ctx, f);
        return r;
    }
    JS_FreeValue(ctx, f);
    bool comp = force;
    if (!comp && gbool(ctx, camera, A_forceComposite, &comp)) return JS_EXCEPTION;
    if (!comp) {
        JSValue fl = JS_GetProperty(ctx, camera, AT[A_filters]);
        if (JS_IsException(fl)) return fl;
        for (int k = 0; k < 2 && !comp; k++) {
            JSValue l = JS_GetProperty(ctx, fl, AT[k ? A_internal : A_external]);
            if (JS_IsException(l)) { JS_FreeValue(ctx, fl); return l; }
            double n;
            int r = gnum(ctx, l, A_length, &n);
            JS_FreeValue(ctx, l);
            if (r) { JS_FreeValue(ctx, fl); return JS_EXCEPTION; }
            comp = n > 0;
        }
        JS_FreeValue(ctx, fl);
    }
    return JS_GetProperty(ctx, camera, AT[comp ? A_matrix : A_matrixCombined]);
}

// GameObject.willRoundVertices(camera, onlyTranslated); Phaser's own if overridden. 0/1, -1.
static int will_round(JSContext *ctx, JSValueConst go, JSValueConst camera, bool only_translated) {
    JSValue f = JS_GetProperty(ctx, go, AT[A_willRoundVertices]);
    if (JS_IsException(f)) return -1;
    if (!same_fn(f, FN[F_willRound])) {
        JSValueConst args[2] = {camera, JS_NewBool(ctx, only_translated)};
        JSValue r = JS_Call(ctx, f, go, 2, args);
        JS_FreeValue(ctx, f);
        if (JS_IsException(r)) return -1;
        int b = JS_ToBool(ctx, r);
        JS_FreeValue(ctx, r);
        return b;
    }
    JS_FreeValue(ctx, f);
    JSValue m = JS_GetProperty(ctx, go, AT[A_vertexRoundMode]);
    if (JS_IsException(m)) return -1;
    int res = 0;
    if (JS_IsString(m)) {
        JSAtom a = JS_ValueToAtom(ctx, m);
        bool rp = false;
        if (a == AT[A_safe]) res = only_translated;
        else if (a == AT[A_safeAuto]) { if (only_translated && gbool(ctx, camera, A_roundPixels, &rp)) res = -1; else res = only_translated && rp; }
        else if (a == AT[A_full]) res = 1;
        else if (a == AT[A_fullAuto]) { if (gbool(ctx, camera, A_roundPixels, &rp)) res = -1; else res = rp; }
        JS_FreeAtom(ctx, a);
    }
    JS_FreeValue(ctx, m);
    return res;
}

typedef struct {
    double alpha, sfx, sfy; // the container's multipliers
    bool on;                // inside a container that passes them
} mul_t;

// The node in go.customRenderNodes[role] || go.defaultRenderNodes[role].
static JSValue role_node(JSContext *ctx, JSValueConst go, JSAtom role) {
    for (int k = 0; k < 2; k++) {
        JSValue nodes = JS_GetProperty(ctx, go, AT[k ? A_defaultRenderNodes : A_customRenderNodes]);
        if (JS_IsException(nodes)) return nodes;
        JSValue n = JS_GetProperty(ctx, nodes, role);
        JS_FreeValue(ctx, nodes);
        if (JS_IsException(n) || JS_ToBool(ctx, n) || k) return n;
        JS_FreeValue(ctx, n);
    }
    return JS_UNDEFINED;
}

static bool default_hooks(JSContext *ctx, JSValueConst node) {
    JSValue b = JS_GetProperty(ctx, node, AT[A_onRunBegin]), e = JS_GetProperty(ctx, node, AT[A_onRunEnd]);
    bool ok = same_fn(b, FN[F_runBegin]) && same_fn(e, FN[F_runEnd]);
    JS_FreeValue(ctx, b);
    JS_FreeValue(ctx, e);
    return ok;
}

// SubmitterQuad.setRenderOptions(go) without lighting, in C. 1: has lighting (Phaser's runs).
static int render_options(JSContext *ctx, JSValueConst sub, JSValueConst go, JSValueConst ro) {
    bool lit;
    if (gbool(ctx, go, A_lighting, &lit)) return -1;
    if (lit) return 1;
    JSValue base = JS_GetProperty(ctx, go, AT[A_displayTexture]);
    if (JS_IsException(base)) return -1;
    if (!JS_ToBool(ctx, base)) {
        JS_FreeValue(ctx, base);
        base = JS_GetProperty(ctx, go, AT[A_texture]);
        if (JS_IsException(base)) return -1;
        if (!JS_ToBool(ctx, base)) { JS_FreeValue(ctx, base); return 1; } // a tileset: Phaser's
    }
    (void)sub;
    int rc = -1;
    JSValue spa = JS_GetProperty(ctx, base, AT[A_smoothPixelArt]);
    if (JS_IsException(spa)) goto out;
    if (JS_IsNull(spa)) {
        JSValue scene = JS_GetProperty(ctx, go, AT[A_scene]), sys = JS_UNDEFINED, game = JS_UNDEFINED, cfg = JS_UNDEFINED;
        if (!JS_IsException(scene)) sys = JS_GetProperty(ctx, scene, AT[A_sys]);
        if (!JS_IsException(sys)) game = JS_GetProperty(ctx, sys, AT[A_game]);
        if (!JS_IsException(game)) cfg = JS_GetProperty(ctx, game, AT[A_config]);
        if (!JS_IsException(cfg)) spa = JS_GetProperty(ctx, cfg, AT[A_smoothPixelArt]);
        else spa = JS_EXCEPTION;
        JS_FreeValue(ctx, scene); JS_FreeValue(ctx, sys); JS_FreeValue(ctx, game); JS_FreeValue(ctx, cfg);
        if (JS_IsException(spa)) goto out;
    }
    if (sset(ctx, ro, A_lighting, JS_NULL) || sset(ctx, ro, A_smoothPixelArt, spa)) goto out;
    rc = 0;
out:
    JS_FreeValue(ctx, base);
    return rc;
}

// BatchHandlerQuad.updateRenderOptions(ro) for ro.lighting null. 1: lighting (Phaser's runs).
static int update_render_options(JSContext *ctx, JSValueConst bh, JSValueConst ro) {
    bool lit;
    if (gbool(ctx, ro, A_lighting, &lit)) return -1;
    if (lit) return 1;
    JSValue nw = JS_GetProperty(ctx, bh, AT[A_nextRenderOptions]), old = JS_GetProperty(ctx, bh, AT[A_renderOptions]);
    int rc = -1;
    bool changed = false;
    if (JS_IsException(nw) || JS_IsException(old)) goto out;
    JSValue as = JS_GetProperty(ctx, ro, AT[A_alphaStrategy]), oas = JS_GetProperty(ctx, old, AT[A_alphaStrategy]);
    bool diff = !JS_IsStrictEqual(ctx, as, oas);
    JS_FreeValue(ctx, oas);
    if (diff) { changed = true; if (sset(ctx, nw, A_alphaStrategy, as)) goto out; } else JS_FreeValue(ctx, as);
    bool mt;
    if (gbool(ctx, ro, A_multiTexturing, &mt)) goto out; // !!ro.multiTexturing && !ro.lighting
    struct { int a; JSValue v; } cmp[4] = {
        {A_multiTexturing, JS_NewBool(ctx, mt)}, {A_lighting, JS_FALSE}, {A_selfShadow, JS_FALSE},
        {A_selfShadowPenumbra, JS_NewInt32(ctx, 0)},
    };
    for (int k = 0; k < 4; k++) {
        JSValue o = JS_GetProperty(ctx, old, AT[cmp[k].a]);
        if (JS_IsException(o)) goto out;
        bool d = !JS_IsStrictEqual(ctx, cmp[k].v, o);
        JS_FreeValue(ctx, o);
        if (d) { changed = true; if (sset(ctx, nw, cmp[k].a, cmp[k].v)) goto out; }
    }
    JSValue o = JS_GetProperty(ctx, old, AT[A_selfShadowThreshold]);
    if (JS_IsException(o)) goto out;
    bool d = !JS_IsStrictEqual(ctx, JS_NewInt32(ctx, 0), o);
    JS_FreeValue(ctx, o);
    if (d) { changed = true; if (sset(ctx, nw, A_selfShadowThreshold, JS_NewInt32(ctx, 0))) goto out; }
    bool sp;
    if (gbool(ctx, ro, A_smoothPixelArt, &sp)) goto out;
    o = JS_GetProperty(ctx, old, AT[A_smoothPixelArt]);
    if (JS_IsException(o)) goto out;
    d = !JS_IsStrictEqual(ctx, JS_NewBool(ctx, sp), o);
    JS_FreeValue(ctx, o);
    if (d) {
        changed = true;
        if (sset(ctx, nw, A_smoothPixelArt, JS_NewBool(ctx, sp)) || sset(ctx, nw, A_texRes, JS_NewBool(ctx, sp))) goto out;
    }
    rc = sset(ctx, bh, A__renderOptionsChanged, JS_NewBool(ctx, changed));
out:
    JS_FreeValue(ctx, nw);
    JS_FreeValue(ctx, old);
    return rc;
}

// BatchHandlerQuad.batchTextures(glTexture, ro) with multiTexturing; Phaser's otherwise.
static int batch_textures(JSContext *ctx, JSValueConst bh, JSValueConst tex, JSValueConst ro, double *datum) {
    JSValue cur = JS_GetProperty(ctx, bh, AT[A_renderOptions]);
    if (JS_IsException(cur)) return -1;
    bool mt;
    int r = gbool(ctx, cur, A_multiTexturing, &mt);
    JS_FreeValue(ctx, cur);
    if (r) return -1;
    if (!mt) {
        JSValueConst args[2] = {tex, ro};
        JSValue v = call_m(ctx, bh, A_batchTextures, 2, args);
        if (JS_IsException(v)) return -1;
        *datum = to_num(ctx, v);
        JS_FreeValue(ctx, v);
        return 0;
    }
    if (gnum(ctx, tex, A_batchUnit, datum)) return -1;
    if (*datum != -1) return 0;
    JSValue entry = JS_GetProperty(ctx, bh, AT[A_currentBatchEntry]);
    if (JS_IsException(entry)) return -1;
    int rc = -1;
    JSValue texs = JS_GetProperty(ctx, entry, AT[A_texture]);
    double n, max;
    if (JS_IsException(texs) || gnum(ctx, texs, A_length, &n) || gnum(ctx, bh, A_maxTexturesPerBatch, &max)) goto out;
    if (n == max) {
        if (call_v(ctx, bh, A_pushCurrentBatchEntry, 0, NULL)) goto out;
        JS_FreeValue(ctx, entry);
        JS_FreeValue(ctx, texs);
        texs = JS_UNDEFINED;
        entry = JS_GetProperty(ctx, bh, AT[A_currentBatchEntry]);
        if (JS_IsException(entry)) goto out;
        texs = JS_GetProperty(ctx, entry, AT[A_texture]);
        if (JS_IsException(texs)) goto out;
    }
    double unit;
    if (gnum(ctx, entry, A_unit, &unit)) goto out;
    *datum = unit;
    if (snum(ctx, tex, A_batchUnit, unit)) goto out;
    {   // currentBatchEntry.texture[textureDatum] = glTexture
        JSValue key = JS_NewFloat64(ctx, unit);
        JSAtom ka = JS_ValueToAtom(ctx, key);
        JS_FreeValue(ctx, key);
        if (ka == JS_ATOM_NULL) goto out;
        int sr = JS_SetProperty(ctx, texs, ka, JS_DupValue(ctx, tex));
        JS_FreeAtom(ctx, ka);
        if (sr < 0) goto out;
    }
    if (snum(ctx, entry, A_unit, unit + 1)) goto out;
    rc = 0;
out:
    JS_FreeValue(ctx, texs);
    JS_FreeValue(ctx, entry);
    return rc;
}

// What SubmitterQuad.run computes before calling the batch handler.
typedef struct {
    float quad[8];
    double u0, v0, u1, v1;
    bool tex_rect;           // tx, ty, tw, th given (batch's own arguments) instead of u0..v1
    double tx, ty, tw, th;
    double tint_mode;
    uint32_t tint[4];  // TL, BL, TR, BR
    JSValue tint2[4];  // TL, BL, TR, BR (the game object's values)
} sub_out;

// BatchHandlerQuad.batch in C. args: the values SubmitterQuad.run passes.
static int quad_batch(JSContext *ctx, JSValueConst bh, JSValueConst dctx, JSValueConst tex, JSValueConst ro, const sub_out *s) {
    double ic;
    if (gnum(ctx, bh, A_instanceCount, &ic)) return -1;
    if (ic == 0) {
        JSValue mgr = JS_GetProperty(ctx, bh, AT[A_manager]);
        if (JS_IsException(mgr)) return -1;
        JSValueConst args[2] = {bh, dctx};
        int r = call_v(ctx, mgr, A_setCurrentBatchNode, 2, args);
        JS_FreeValue(ctx, mgr);
        if (r) return -1;
    }
    JSValue as = JS_GetProperty(ctx, dctx, AT[A_alphaStrategy]);
    if (JS_IsException(as) || sset(ctx, ro, A_alphaStrategy, as)) return -1;
    int u = update_render_options(ctx, bh, ro);
    if (u < 0) return -1;
    if (u == 1 && call_v(ctx, bh, A_updateRenderOptions, 1, &ro)) return -1;
    bool changed;
    if (gbool(ctx, bh, A__renderOptionsChanged, &changed)) return -1;
    if (changed) {
        if (call_v(ctx, bh, A_run, 1, &dctx) || call_v(ctx, bh, A_updateShaderConfig, 0, NULL)) return -1;
    }
    double datum;
    if (batch_textures(ctx, bh, tex, ro, &datum)) return -1;
    uint32_t t2[4];
    for (int k = 0; k < 4; k++) {
        if (JS_IsUndefined(s->tint2[0])) t2[k] = (uint32_t)to_i32(s->tint_mode) << 24; // tintMode << 24
        else t2[k] = tint_alpha(to_num(ctx, s->tint2[k]), s->tint_mode / 255);
    }
    double fpi;
    if (gnum(ctx, bh, A_instanceCount, &ic) || gnum(ctx, bh, A_floatsPerInstance, &fpi)) return -1;
    JSValue layout = JS_GetProperty(ctx, bh, AT[A_vertexBufferLayout]);
    if (JS_IsException(layout)) return -1;
    JSValue buf = JS_GetProperty(ctx, layout, AT[A_buffer]);
    JS_FreeValue(ctx, layout);
    if (JS_IsException(buf)) return -1;
    JSValue vf = JS_GetProperty(ctx, buf, AT[A_viewF32]);
    JS_FreeValue(ctx, buf);
    if (JS_IsException(vf)) return -1;
    int kind;
    uint32_t len;
    float *v = typed(ctx, vf, &kind, &len);
    JS_FreeValue(ctx, vf);
    double off = ic * fpi;
    if (!v || kind != 1 || !(off >= 0) || off + 28 > len) return JS_ThrowRangeError(ctx, "fastpath4: vertex buffer"), -1;
    v += (uint32_t)off;
    uint32_t *w = (uint32_t *)v;
    const float *q = s->quad;
    // batch(ctx, tex, x0=q0, y0=q1, x1=q2, y1=q3, x2=q6, y2=q7, x3=q4, y3=q5, ...)
    double tx = s->u0, ty = s->v0, tw = s->u1 - s->u0, th = s->v1 - s->v0;
    if (s->tex_rect) tx = s->tx, ty = s->ty, tw = s->tw, th = s->th;
    float d = (float)datum;
    v[0] = q[2]; v[1] = q[3]; v[2] = (float)tx; v[3] = (float)(ty + th); v[4] = d; w[5] = t2[1]; w[6] = s->tint[1];
    v[7] = q[0]; v[8] = q[1]; v[9] = (float)tx; v[10] = (float)ty; v[11] = d; w[12] = t2[0]; w[13] = s->tint[0];
    v[14] = q[4]; v[15] = q[5]; v[16] = (float)(tx + tw); v[17] = (float)(ty + th); v[18] = d; w[19] = t2[3]; w[20] = s->tint[3];
    v[21] = q[6]; v[22] = q[7]; v[23] = (float)(tx + tw); v[24] = (float)ty; v[25] = d; w[26] = t2[2]; w[27] = s->tint[2];
    if (snum(ctx, bh, A_instanceCount, ic + 1)) return -1;
    JSValue entry = JS_GetProperty(ctx, bh, AT[A_currentBatchEntry]);
    if (JS_IsException(entry)) return -1;
    double cnt;
    int r = gnum(ctx, entry, A_count, &cnt);
    if (!r) r = snum(ctx, entry, A_count, cnt + 1);
    JS_FreeValue(ctx, entry);
    if (r) return -1;
    double per;
    if (gnum(ctx, bh, A_instancesPerBatch, &per)) return -1;
    if (ic + 1 == per && call_v(ctx, bh, A_run, 1, &dctx)) return -1;
    return 0;
}

// Trimmed quads (Phaser 3.90's, js/fastpath.js and src/fastpath.c): PokeRogue's arena ground layers
// are 1920x792 on screen with 5-13% of their texels visible, and the GPU runs the field shader for
// every transparent pixel. Such a quad is drawn as the part of it that can have visible texels
// (src/gl.c's map of the texture, with a margin for filtering), its texture coordinates cut the
// same way: on the full quad after Phaser's rounding, Q(s, t) = P0 + s (P3 - P0) + t (P1 - P0), and
// the same for u, v, so every pixel it covers gets the texel it had; the pixels left out were
// transparent. Only for a parallelogram with one tint and one tint2 on its corners, tint mode
// MULTIPLY, normal blending, no lighting, and a batch handler whose shader draws a transparent
// texel as nothing (trimInfo decides, and gives the frame's box: handler._pkrTrim, frame._pkrTrim =
// [s0, t0, s1, t1]). 0, or -1 with an exception.
static int try_trim(JSContext *ctx, JSValueConst bh, JSValueConst dctx, JSValueConst go, JSValueConst frame, double cw,
                    double ch, sub_out *s) {
    if (!JS_IsFunction(ctx, trim_fn) || !(cw >= 32) || !(ch >= 32) || s->tint_mode != 0) return 0;
    if (s->tint[0] != s->tint[1] || s->tint[0] != s->tint[2] || s->tint[0] != s->tint[3]) return 0;
    for (int k = 1; k < 4; k++) if (!JS_IsStrictEqual(ctx, s->tint2[0], s->tint2[k])) return 0;
    const float *q = s->quad;
    if ((double)q[0] + q[4] != (double)q[2] + q[6] || (double)q[1] + q[5] != (double)q[3] + q[7]) return 0;
    double bm;
    bool lit;
    if (gnum(ctx, dctx, A_blendMode, &bm) || gbool(ctx, go, A_lighting, &lit)) return -1;
    if (bm != 0 || lit) return 0;
    JSValue hv = JS_GetProperty(ctx, bh, AT[A__pkrTrim]), fv = JS_GetProperty(ctx, frame, AT[A__pkrTrim]);
    if (JS_IsUndefined(hv) || JS_IsUndefined(fv)) {
        JS_FreeValue(ctx, hv), JS_FreeValue(ctx, fv);
        JSValueConst args[2] = {bh, frame};
        JSValue r = JS_Call(ctx, trim_fn, JS_UNDEFINED, 2, args);
        if (JS_IsException(r)) return -1;
        JS_FreeValue(ctx, r);
        hv = JS_GetProperty(ctx, bh, AT[A__pkrTrim]), fv = JS_GetProperty(ctx, frame, AT[A__pkrTrim]);
    }
    int rc = 0;
    if (JS_IsException(hv) || JS_IsException(fv)) rc = -1;
    else if (JS_ToBool(ctx, hv) > 0 && JS_IsObject(fv)) {
        double v[4];
        for (int i = 0; i < 4 && !rc; i++) {
            JSValue e = JS_GetPropertyUint32(ctx, fv, i);
            if (JS_IsException(e) || JS_ToFloat64(ctx, &v[i], e)) rc = -1;
            JS_FreeValue(ctx, e);
        }
        if (!rc) {
            double S0 = v[0], T0 = v[1], S1 = v[2], T1 = v[3];
            double ax = q[0], ay = q[1], exx = (double)q[6] - ax, exy = (double)q[7] - ay, eyx = (double)q[2] - ax, eyy = (double)q[3] - ay;
            float n[8];
            n[0] = (float)(ax + S0 * exx + T0 * eyx), n[1] = (float)(ay + S0 * exy + T0 * eyy); // top left
            n[2] = (float)(ax + S0 * exx + T1 * eyx), n[3] = (float)(ay + S0 * exy + T1 * eyy); // bottom left
            n[4] = (float)(ax + S1 * exx + T1 * eyx), n[5] = (float)(ay + S1 * exy + T1 * eyy); // bottom right
            n[6] = (float)(ax + S1 * exx + T0 * eyx), n[7] = (float)(ay + S1 * exy + T0 * eyy); // top right
            memcpy(s->quad, n, sizeof n);
            double du = s->u1 - s->u0, dv = s->v1 - s->v0, u0 = s->u0, v0 = s->v0;
            s->u0 = u0 + S0 * du, s->u1 = u0 + S1 * du, s->v0 = v0 + T0 * dv, s->v1 = v0 + T1 * dv;
            st_trim++;
        }
    }
    JS_FreeValue(ctx, hv), JS_FreeValue(ctx, fv);
    return rc;
}

// Whether submit() can draw it: Phaser's texturer and transformer, the default run hooks, not
// cropped, its matrices Float32Arrays. 0/1, -1.
static int submit_ok(JSContext *ctx, JSValueConst sub, JSValueConst go, JSValueConst texturer, JSValueConst transformer) {
    if (!default_hooks(ctx, sub) || !default_hooks(ctx, texturer) || !default_hooks(ctx, transformer)) return 0;
    JSValue f = JS_GetProperty(ctx, texturer, AT[A_run]);
    bool ok = same_fn(f, FN[F_texRun]);
    JS_FreeValue(ctx, f);
    f = JS_GetProperty(ctx, transformer, AT[A_run]);
    ok = ok && same_fn(f, FN[F_trRun]);
    JS_FreeValue(ctx, f);
    if (!ok) return 0;
    bool cropped;
    if (gbool(ctx, go, A_isCropped, &cropped)) return -1;
    if (cropped) return 0;
    JSValue q = JS_GetProperty(ctx, transformer, AT[A_quad]), c = JS_GetProperty(ctx, transformer, AT[A__calcMatrix]),
            sp = JS_GetProperty(ctx, transformer, AT[A__spriteMatrix]);
    ok = f32n(ctx, q, 8) && mat_of(ctx, c) && mat_of(ctx, sp);
    JS_FreeValue(ctx, q);
    JS_FreeValue(ctx, c);
    JS_FreeValue(ctx, sp);
    return ok;
}

// SubmitterQuad.run(dctx, go, parentMatrix, 0, texturer, transformer) for an image, sprite or text
// that submit_ok accepts (no tinter node). m: a container's alpha and scroll factor multipliers
// (Phaser sets them on the object around its run and back).
static int submit(JSContext *ctx, JSValueConst sub, JSValueConst dctx, JSValueConst go, JSValueConst parent,
                  JSValueConst texturer, JSValueConst transformer, JSValueConst normal_map, JSValueConst nm_rot,
                  const mul_t *m) {
    int rc = -1;
    JSValue frame = JS_UNDEFINED, tr_quad = JS_UNDEFINED, calc = JS_UNDEFINED, spr = JS_UNDEFINED, camera = JS_UNDEFINED;
    JSValue view = JS_UNDEFINED, source = JS_UNDEFINED, gltex = JS_UNDEFINED, ro = JS_UNDEFINED, bh = JS_UNDEFINED, bhn = JS_UNDEFINED;
    JSValue f = JS_UNDEFINED;
    sub_out s = {.tint2 = {JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED}};
    tr_quad = JS_GetProperty(ctx, transformer, AT[A_quad]);
    calc = JS_GetProperty(ctx, transformer, AT[A__calcMatrix]);
    spr = JS_GetProperty(ctx, transformer, AT[A__spriteMatrix]);
    float *qd = f32n(ctx, tr_quad, 8), *cm = mat_of(ctx, calc), *sm = mat_of(ctx, spr);
    if (!qd || !cm || !sm) { JS_ThrowTypeError(ctx, "fastpath4: transformer"); goto out; }
    frame = JS_GetProperty(ctx, go, AT[A_frame]);
    if (JS_IsException(frame)) goto out;
    // TexturerImage.run
    double cw, ch, res;
    source = JS_GetProperty(ctx, frame, AT[A_source]);
    if (JS_IsException(source) || gnum(ctx, frame, A_cutWidth, &cw) || gnum(ctx, frame, A_cutHeight, &ch) ||
        gnum(ctx, source, A_resolution, &res)) goto out;
    double fw = cw / res, fh = ch / res;
    if (sset(ctx, texturer, A_frame, JS_DupValue(ctx, frame)) || sset(ctx, texturer, A_uvSource, JS_DupValue(ctx, frame)) ||
        snum(ctx, texturer, A_frameWidth, fw) || snum(ctx, texturer, A_frameHeight, fh)) goto out;
    // TransformerImage.run
    double fx, fy, dox, doy;
    if (gnum(ctx, frame, A_x, &fx) || gnum(ctx, frame, A_y, &fy) || gnum(ctx, go, A_displayOriginX, &dox) ||
        gnum(ctx, go, A_displayOriginY, &doy)) goto out;
    double x = -dox + fx, y = -doy + fy;
    bool pivot, flx, fly;
    if (gbool(ctx, frame, A_customPivot, &pivot) || gbool(ctx, go, A_flipX, &flx) || gbool(ctx, go, A_flipY, &fly)) goto out;
    double flipx = 1, flipy = 1;
    if (flx) {
        if (!pivot) { double rw; if (gnum(ctx, frame, A_realWidth, &rw)) goto out; x += (-rw + (dox * 2)); }
        flipx = -1;
    }
    if (fly) {
        if (!pivot) { double rh; if (gnum(ctx, frame, A_realHeight, &rh)) goto out; y += (-rh + (doy * 2)); }
        flipy = -1;
    }
    camera = JS_GetProperty(ctx, dctx, AT[A_camera]);
    if (JS_IsException(camera)) goto out;
    bool use_canvas;
    if (gbool(ctx, dctx, A_useCanvas, &use_canvas)) goto out;
    view = view_matrix(ctx, camera, !use_canvas);
    if (JS_IsException(view)) goto out;
    float *vm = mat_of(ctx, view);
    double csx, csy, sfx, sfy;
    if (!vm) { JS_ThrowTypeError(ctx, "fastpath4: view matrix"); goto out; }
    if (gnum(ctx, camera, A_scrollX, &csx) || gnum(ctx, camera, A_scrollY, &csy) ||
        gnum(ctx, go, A_scrollFactorX, &sfx) || gnum(ctx, go, A_scrollFactorY, &sfy)) goto out;
    if (m->on) sfx = sfx * m->sfx, sfy = sfy * m->sfy;
    // copyWithScrollFactorFrom
    cm[0] = vm[0]; cm[1] = vm[1]; cm[2] = vm[2]; cm[3] = vm[3];
    {
        double sx = csx * (1.0 - sfx), sy = csy * (1.0 - sfy);
        cm[4] = (float)((double)vm[0] * sx + (double)vm[2] * sy + (double)vm[4]);
        cm[5] = (float)((double)vm[1] * sx + (double)vm[3] * sy + (double)vm[5]);
    }
    bool has_parent = JS_ToBool(ctx, parent);
    if (has_parent) {
        float *pm = mat_of(ctx, parent);
        if (!pm) { JS_ThrowTypeError(ctx, "fastpath4: parent matrix"); goto out; }
        double a = cm[0], b = cm[1], c = cm[2], d = cm[3], e = cm[4], f2 = cm[5];
        double sa = pm[0], sb = pm[1], sc = pm[2], sd = pm[3], se = pm[4], sf = pm[5];
        cm[0] = (float)((sa * a) + (sb * c));
        cm[1] = (float)((sa * b) + (sb * d));
        cm[2] = (float)((sc * a) + (sd * c));
        cm[3] = (float)((sc * b) + (sd * d));
        cm[4] = (float)((se * a) + (sf * c) + e);
        cm[5] = (float)((se * b) + (sf * d) + f2);
    }
    double gx, gy, rot, scx, scy;
    if (gnum(ctx, go, A_x, &gx) || gnum(ctx, go, A_y, &gy) || gnum(ctx, go, A_rotation, &rot) ||
        gnum(ctx, go, A_scaleX, &scx) || gnum(ctx, go, A_scaleY, &scy)) goto out;
    {   // applyITRS
        double sn = m_sin(rot), cs = m_cos(rot), isx = scx * flipx, isy = scy * flipy;
        sm[4] = (float)gx;
        sm[5] = (float)gy;
        sm[0] = (float)(cs * isx);
        sm[1] = (float)(sn * isx);
        sm[2] = (float)(-sn * isy);
        sm[3] = (float)(cs * isy);
    }
    {   // calcMatrix.multiply(spriteMatrix)
        double a = cm[0], b = cm[1], c = cm[2], d = cm[3], e = cm[4], f2 = cm[5];
        double sa = sm[0], sb = sm[1], sc = sm[2], sd = sm[3], se = sm[4], sf = sm[5];
        cm[0] = (float)((sa * a) + (sb * c));
        cm[1] = (float)((sa * b) + (sb * d));
        cm[2] = (float)((sc * a) + (sd * c));
        cm[3] = (float)((sc * b) + (sd * d));
        cm[4] = (float)((se * a) + (sf * c) + e);
        cm[5] = (float)((se * b) + (sf * d) + f2);
    }
    {   // setQuad(x, y, x + frameWidth, y + frameHeight, quad)
        double a = cm[0], b = cm[1], c = cm[2], d = cm[3], e = cm[4], f2 = cm[5];
        double xw = x + fw, yh = y + fh;
        qd[0] = (float)(x * a + y * c + e);
        qd[1] = (float)(x * b + y * d + f2);
        qd[2] = (float)(x * a + yh * c + e);
        qd[3] = (float)(x * b + yh * d + f2);
        qd[4] = (float)(xw * a + yh * c + e);
        qd[5] = (float)(xw * b + yh * d + f2);
        qd[6] = (float)(xw * a + y * c + e);
        qd[7] = (float)(xw * b + y * d + f2);
    }
    bool only_translate = cm[0] == 1 && cm[1] == 0 && cm[2] == 0 && cm[3] == 1;
    int wr = will_round(ctx, go, camera, only_translate);
    if (wr < 0) goto out;
    if (wr) for (int k = 0; k < 8; k++) qd[k] = (float)js_round(qd[k]);
    memcpy(s.quad, qd, sizeof s.quad);
    // Tints (no tinter node).
    static const int tints[4] = {A_tintTopLeft, A_tintBottomLeft, A_tintTopRight, A_tintBottomRight};
    static const int alphas[4] = {A__alphaTL, A__alphaBL, A__alphaTR, A__alphaBR};
    static const int tints2[4] = {A_tint2TopLeft, A_tint2BottomLeft, A_tint2TopRight, A_tint2BottomRight};
    if (gnum(ctx, go, A_tintMode, &s.tint_mode)) goto out;
    for (int k = 0; k < 4; k++) {
        double t, al;
        if (gnum(ctx, go, tints[k], &t) || gnum(ctx, go, alphas[k], &al)) goto out;
        if (m->on) al = clamp01(al * m->alpha);
        s.tint[k] = tint_alpha(t, al);
        s.tint2[k] = JS_GetProperty(ctx, go, AT[tints2[k]]);
        if (JS_IsException(s.tint2[k])) goto out;
    }
    if (gnum(ctx, frame, A_u0, &s.u0) || gnum(ctx, frame, A_v0, &s.v0) || gnum(ctx, frame, A_u1, &s.u1) ||
        gnum(ctx, frame, A_v1, &s.v1)) goto out;
    // this.setRenderOptions(gameObject, normalMap, normalMapRotation)
    ro = JS_GetProperty(ctx, sub, AT[A__renderOptions]);
    f = JS_GetProperty(ctx, sub, AT[A_setRenderOptions]);
    if (JS_IsException(ro) || JS_IsException(f)) goto out;
    int r = same_fn(f, FN[F_setRenderOptions]) ? render_options(ctx, sub, go, ro) : 1;
    if (r < 0) goto out;
    if (r == 1) {
        JSValueConst args[3] = {go, normal_map, nm_rot};
        JSValue v = JS_Call(ctx, f, sub, 3, args);
        if (JS_IsException(v)) goto out;
        JS_FreeValue(ctx, v);
        JS_FreeValue(ctx, ro); // it may have replaced it
        ro = JS_GetProperty(ctx, sub, AT[A__renderOptions]);
        if (JS_IsException(ro)) goto out;
    }
    // (go.customRenderNodes[this.batchHandler] || go.defaultRenderNodes[this.batchHandler]).batch(...)
    bhn = JS_GetProperty(ctx, sub, AT[A_batchHandler]);
    if (JS_IsException(bhn)) goto out;
    JSAtom bha = JS_ValueToAtom(ctx, bhn);
    if (bha == JS_ATOM_NULL) goto out;
    bh = role_node(ctx, go, bha);
    JS_FreeAtom(ctx, bha);
    if (JS_IsException(bh)) goto out;
    gltex = JS_GetProperty(ctx, source, AT[A_glTexture]); // texturerNode.frame.source.glTexture
    if (JS_IsException(gltex)) goto out;
    JS_FreeValue(ctx, f);
    f = JS_GetProperty(ctx, bh, AT[A_batch]);
    if (JS_IsException(f)) goto out;
    if (try_trim(ctx, bh, dctx, go, frame, cw, ch, &s)) goto out;
    bool native_batch = same_fn(f, FN[F_batch]) || same_fn(f, batch_fn);
    if (native_batch) {
        JSValue ur = JS_GetProperty(ctx, bh, AT[A_updateRenderOptions]), bt = JS_GetProperty(ctx, bh, AT[A_batchTextures]);
        native_batch = same_fn(ur, FN[F_updateRenderOptions]) && same_fn(bt, FN[F_batchTextures]);
        JS_FreeValue(ctx, ur);
        JS_FreeValue(ctx, bt);
    }
    if (native_batch) {
        if (quad_batch(ctx, bh, dctx, gltex, ro, &s)) goto out;
        st_native++;
    } else {
        st_custom++;
        JSValue args[24];
        args[0] = dctx;
        args[1] = gltex;
        static const int qi[8] = {0, 1, 2, 3, 6, 7, 4, 5};
        for (int k = 0; k < 8; k++) args[2 + k] = JS_NewFloat64(ctx, s.quad[qi[k]]);
        args[10] = JS_NewFloat64(ctx, s.u0);
        args[11] = JS_NewFloat64(ctx, s.v0);
        args[12] = JS_NewFloat64(ctx, s.u1 - s.u0);
        args[13] = JS_NewFloat64(ctx, s.v1 - s.v0);
        args[14] = JS_NewFloat64(ctx, s.tint_mode);
        for (int k = 0; k < 4; k++) args[15 + k] = JS_NewFloat64(ctx, s.tint[k]);
        args[19] = ro;
        for (int k = 0; k < 4; k++) args[20 + k] = s.tint2[k];
        JSValue v = JS_Call(ctx, f, bh, 24, (JSValueConst *)args);
        if (JS_IsException(v)) goto out;
        JS_FreeValue(ctx, v);
    }
    rc = 0;
out:
    for (int k = 0; k < 4; k++) JS_FreeValue(ctx, s.tint2[k]);
    JS_FreeValue(ctx, f);
    JS_FreeValue(ctx, bhn);
    JS_FreeValue(ctx, bh);
    JS_FreeValue(ctx, ro);
    JS_FreeValue(ctx, gltex);
    JS_FreeValue(ctx, source);
    JS_FreeValue(ctx, view);
    JS_FreeValue(ctx, camera);
    JS_FreeValue(ctx, frame);
    JS_FreeValue(ctx, spr);
    JS_FreeValue(ctx, calc);
    JS_FreeValue(ctx, tr_quad);
    return rc;
}

// BatchHandlerQuad.prototype.batch(currentContext, glTexture, x0, y0, x1, y1, x2, y2, x3, y3, texX,
// texY, texWidth, texHeight, tintMode, tintTL, tintBL, tintTR, tintBR, renderOptions, tint2TL,
// tint2BL, tint2TR, tint2BR) as quad_batch, for the game's batch handlers that call it as their
// super.batch (1.1.20), when the handler's updateRenderOptions and batchTextures are Phaser's.
static JSValue js_p4_batch(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (r_on && argc >= 20) {
        JSValue ur = JS_GetProperty(ctx, this_val, AT[A_updateRenderOptions]), bt = JS_GetProperty(ctx, this_val, AT[A_batchTextures]);
        bool mine = same_fn(ur, FN[F_updateRenderOptions]) && same_fn(bt, FN[F_batchTextures]);
        JS_FreeValue(ctx, ur);
        JS_FreeValue(ctx, bt);
        if (JS_IsException(ur) || JS_IsException(bt)) return JS_EXCEPTION;
        if (mine) {
            sub_out s = {.tex_rect = true};
            double a[18];
            for (int k = 0; k < 18; k++) if (JS_ToFloat64(ctx, &a[k], argv[2 + k])) return JS_EXCEPTION;
            // quad in the transformer's order: x0 y0, x1 y1, x3 y3, x2 y2 (batch gets x2/y2 = quad 6/7)
            static const int qi[8] = {0, 1, 2, 3, 6, 7, 4, 5};
            for (int k = 0; k < 8; k++) s.quad[qi[k]] = (float)a[k];
            s.tx = a[8], s.ty = a[9], s.tw = a[10], s.th = a[11];
            s.tint_mode = a[12];
            for (int k = 0; k < 4; k++) s.tint[k] = (uint32_t)to_i32(a[13 + k]);
            for (int k = 0; k < 4; k++) s.tint2[k] = 20 + k < argc ? argv[20 + k] : JS_UNDEFINED;
            if (quad_batch(ctx, this_val, argv[0], argv[1], argv[19], &s)) return JS_EXCEPTION;
            st_batch++;
            return JS_UNDEFINED;
        }
    }
    return JS_Call(ctx, FN[F_batch], this_val, argc, argv);
}

// SubmitterQuad.prototype.run.
static JSValue js_p4_run(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (r_on && argc >= 6 && (argc < 7 || !JS_ToBool(ctx, argv[6]))) {
        mul_t m = {1, 1, 1, false};
        int ok = submit_ok(ctx, this_val, argv[1], argv[4], argv[5]);
        if (ok < 0) return JS_EXCEPTION;
        if (ok) {
            if (submit(ctx, this_val, argv[0], argv[1], argv[2], argv[4], argv[5],
                       argc > 7 ? argv[7] : JS_UNDEFINED, argc > 8 ? argv[8] : JS_UNDEFINED, &m)) return JS_EXCEPTION;
            return JS_UNDEFINED;
        }
    }
    st_run_js++;
    return JS_Call(ctx, FN[F_runJS], this_val, argc, argv);
}

// camera.addToRenderList(obj)
static int add_to_render_list(JSContext *ctx, JSValueConst camera, JSValueConst obj) {
    JSValue f = JS_GetProperty(ctx, camera, AT[A_addToRenderList]);
    if (JS_IsException(f)) return -1;
    JSValue r;
    if (same_fn(f, FN[F_addToRenderList])) {
        JSValue list = JS_GetProperty(ctx, camera, AT[A_renderList]);
        if (JS_IsException(list)) { JS_FreeValue(ctx, f); return -1; }
        r = call_m(ctx, list, A_push, 1, &obj);
        JS_FreeValue(ctx, list);
    } else r = JS_Call(ctx, f, camera, 1, &obj);
    JS_FreeValue(ctx, f);
    if (JS_IsException(r)) return -1;
    JS_FreeValue(ctx, r);
    return 0;
}

// child.willRender(camera). 0/1, -1.
static int will_render(JSContext *ctx, JSValueConst go, JSValueConst camera) {
    JSValue f = JS_GetProperty(ctx, go, AT[A_willRender]);
    if (JS_IsException(f)) return -1;
    if (!same_fn(f, FN[F_willRender])) {
        JSValue r = JS_Call(ctx, f, go, 1, &camera);
        JS_FreeValue(ctx, f);
        if (JS_IsException(r)) return -1;
        int b = JS_ToBool(ctx, r);
        JS_FreeValue(ctx, r);
        return b;
    }
    JS_FreeValue(ctx, f);
    JSValue dl = JS_GetProperty(ctx, go, AT[A_displayList]);
    if (JS_IsException(dl)) return -1;
    int list_ok = 1;
    if (JS_ToBool(ctx, dl)) {
        bool act;
        if (gbool(ctx, dl, A_active, &act)) { JS_FreeValue(ctx, dl); return -1; }
        if (act) {
            list_ok = will_render(ctx, dl, camera);
            if (list_ok < 0) { JS_FreeValue(ctx, dl); return -1; }
        }
    }
    JS_FreeValue(ctx, dl);
    if (!list_ok) return 0;
    double flags, filter;
    if (gnum(ctx, go, A_renderFlags, &flags)) return -1;
    if (flags != render_mask) return 0;
    if (gnum(ctx, go, A_cameraFilter, &filter)) return -1;
    if (filter != 0) {
        double id;
        if (gnum(ctx, camera, A_id, &id)) return -1;
        if (to_i32(filter) & to_i32(id)) return 0;
    }
    return 1;
}

// Whether a child's alpha corners, scroll factor, setAlpha / setScrollFactor and render step are
// Phaser's (js/fastpath4.js protoOk), by its prototype. 0/1, -1.
static int proto_fast(JSContext *ctx, JSValueConst child) {
    JSValue p = JS_GetPrototype(ctx, child);
    if (JS_IsException(p)) return -1;
    for (int i = 0; i < proto_n; i++)
        if (same_obj(proto_seen[i], p)) { JS_FreeValue(ctx, p); return proto_ok[i]; }
    JSValue r = JS_Call(ctx, FN[F_protoOk], JS_UNDEFINED, 1, (JSValueConst *)&p);
    if (JS_IsException(r)) { JS_FreeValue(ctx, p); return -1; }
    int32_t ok = 0;
    if (JS_ToInt32(ctx, &ok, r)) { JS_FreeValue(ctx, r); JS_FreeValue(ctx, p); return -1; }
    JS_FreeValue(ctx, r);
    if (proto_n < PROTO_CACHE) proto_seen[proto_n] = p, proto_ok[proto_n++] = ok;
    else JS_FreeValue(ctx, p);
    return ok;
}

// GetCalcMatrix(src, camera, parentMatrix, !drawingContext.useCanvas).calc into cm. Its matrices are
// its module's own, overwritten at each use: kept here in locals. m: a container's multipliers.
static int calc_matrix(JSContext *ctx, JSValueConst src, JSValueConst dctx, JSValueConst camera, JSValueConst parent,
                       const mul_t *m, float cm[6]) {
    int rc = -1;
    JSValue cmat = JS_UNDEFINED;
    bool use_canvas;
    if (gbool(ctx, dctx, A_useCanvas, &use_canvas)) goto out;
    cmat = JS_GetProperty(ctx, camera, AT[use_canvas ? A_matrixCombined : A_matrix]);
    if (JS_IsException(cmat)) goto out;
    float *vm = mat_of(ctx, cmat);
    if (!vm) { JS_ThrowTypeError(ctx, "fastpath4: camera matrix"); goto out; }
    double csx, csy, sfx, sfy;
    if (gnum(ctx, camera, A_scrollX, &csx) || gnum(ctx, camera, A_scrollY, &csy) ||
        gnum(ctx, src, A_scrollFactorX, &sfx) || gnum(ctx, src, A_scrollFactorY, &sfy)) goto out;
    if (m->on) sfx = sfx * m->sfx, sfy = sfy * m->sfy;
    float sm[6];
    cm[0] = vm[0]; cm[1] = vm[1]; cm[2] = vm[2]; cm[3] = vm[3]; // camMatrix.copyWithScrollFactorFrom
    {
        double sx = csx * (1.0 - sfx), sy = csy * (1.0 - sfy);
        cm[4] = (float)((double)vm[0] * sx + (double)vm[2] * sy + (double)vm[4]);
        cm[5] = (float)((double)vm[1] * sx + (double)vm[3] * sy + (double)vm[5]);
    }
    if (JS_ToBool(ctx, parent)) { // calcMatrix.multiply(parentMatrix)
        float *pm = mat_of(ctx, parent);
        if (!pm) { JS_ThrowTypeError(ctx, "fastpath4: parent matrix"); goto out; }
        double a = cm[0], b2 = cm[1], c = cm[2], d = cm[3], e = cm[4], f2 = cm[5];
        double sa = pm[0], sb = pm[1], sc = pm[2], sd = pm[3], se = pm[4], sf = pm[5];
        cm[0] = (float)((sa * a) + (sb * c));
        cm[1] = (float)((sa * b2) + (sb * d));
        cm[2] = (float)((sc * a) + (sd * c));
        cm[3] = (float)((sc * b2) + (sd * d));
        cm[4] = (float)((se * a) + (sf * c) + e);
        cm[5] = (float)((se * b2) + (sf * d) + f2);
    }
    double gx, gy, rot, scx, scy;
    if (gnum(ctx, src, A_x, &gx) || gnum(ctx, src, A_y, &gy) || gnum(ctx, src, A_rotation, &rot) ||
        gnum(ctx, src, A_scaleX, &scx) || gnum(ctx, src, A_scaleY, &scy)) goto out;
    {   // spriteMatrix.applyITRS
        double sn = m_sin(rot), cs = m_cos(rot);
        sm[4] = (float)gx;
        sm[5] = (float)gy;
        sm[0] = (float)(cs * scx);
        sm[1] = (float)(sn * scx);
        sm[2] = (float)(-sn * scy);
        sm[3] = (float)(cs * scy);
    }
    {   // calcMatrix.multiply(spriteMatrix)
        double a = cm[0], b2 = cm[1], c = cm[2], d = cm[3], e = cm[4], f2 = cm[5];
        double sa = sm[0], sb = sm[1], sc = sm[2], sd = sm[3], se = sm[4], sf = sm[5];
        cm[0] = (float)((sa * a) + (sb * c));
        cm[1] = (float)((sa * b2) + (sb * d));
        cm[2] = (float)((sc * a) + (sd * c));
        cm[3] = (float)((sc * b2) + (sd * d));
        cm[4] = (float)((se * a) + (sf * c) + e);
        cm[5] = (float)((se * b2) + (sf * d) + f2);
    }
    rc = 0;
out:
    JS_FreeValue(ctx, cmat);
    return rc;
}

// Phaser's NineSliceWebGLRenderer(renderer, src, drawingContext, parentMatrix) when its batch
// handler is Phaser's (BatchHandlerQuad.batch as quad_batch). m: a container's multipliers.
// 1: drawn; 0: another batch handler (the caller runs Phaser's); -1.
static int nine_slice(JSContext *ctx, JSValueConst src, JSValueConst dctx, JSValueConst parent, const mul_t *m) {
    JSValue bh = role_node(ctx, src, AT[A_BatchHandler]);
    if (JS_IsException(bh)) return -1;
    JSValue b = JS_GetProperty(ctx, bh, AT[A_batch]), ur = JS_GetProperty(ctx, bh, AT[A_updateRenderOptions]),
            bt = JS_GetProperty(ctx, bh, AT[A_batchTextures]);
    bool mine = (same_fn(b, FN[F_batch]) || same_fn(b, batch_fn)) && same_fn(ur, FN[F_updateRenderOptions]) && same_fn(bt, FN[F_batchTextures]);
    JS_FreeValue(ctx, b);
    JS_FreeValue(ctx, ur);
    JS_FreeValue(ctx, bt);
    if (!mine) { JS_FreeValue(ctx, bh); return 0; }
    int rc = -1;
    JSValue verts = JS_GetProperty(ctx, src, AT[A_vertices]), camera = JS_UNDEFINED;
    JSValue frame = JS_UNDEFINED, source = JS_UNDEFINED, gltex = JS_UNDEFINED;
    double n;
    if (JS_IsException(verts) || gnum(ctx, verts, A_length, &n)) goto out;
    if (n == 0) { rc = 1; goto out; }
    camera = JS_GetProperty(ctx, dctx, AT[A_camera]);
    if (JS_IsException(camera) || add_to_render_list(ctx, camera, src)) goto out;
    double alpha;
    if (gnum(ctx, src, A_alpha, &alpha)) goto out;
    if (m->on) alpha = clamp01(alpha * m->alpha);
    float cm[6];
    if (calc_matrix(ctx, src, dctx, camera, parent, m, cm)) goto out;
    double tint;
    sub_out s = {.tint2 = {JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED}};
    if (gnum(ctx, src, A_tint, &tint)) goto out;
    uint32_t color = tint_alpha(tint, alpha);
    for (int k = 0; k < 4; k++) s.tint[k] = color;
    frame = JS_GetProperty(ctx, src, AT[A_frame]);
    if (JS_IsException(frame)) goto out;
    source = JS_GetProperty(ctx, frame, AT[A_source]);
    if (JS_IsException(source)) goto out;
    gltex = JS_GetProperty(ctx, source, AT[A_glTexture]);
    if (JS_IsException(gltex) || gnum(ctx, src, A_tintMode, &s.tint_mode)) goto out;
    for (int64_t i = 0; i < (int64_t)n; i += 6) {
        double x, y, xw, yh;
        JSValue vtl = JS_GetPropertyInt64(ctx, verts, i + 1);
        if (JS_IsException(vtl)) goto out;
        JSValue vbr = JS_GetPropertyInt64(ctx, verts, i + 2);
        if (JS_IsException(vbr)) { JS_FreeValue(ctx, vtl); goto out; }
        int r = gnum(ctx, vtl, A_vx, &x) || gnum(ctx, vtl, A_vy, &y) || gnum(ctx, vbr, A_vx, &xw) || gnum(ctx, vbr, A_vy, &yh) ||
                gnum(ctx, vtl, A_u, &s.u0) || gnum(ctx, vtl, A_v, &s.v0) || gnum(ctx, vbr, A_u, &s.u1) || gnum(ctx, vbr, A_v, &s.v1);
        JS_FreeValue(ctx, vtl);
        JS_FreeValue(ctx, vbr);
        if (r) goto out;
        double a = cm[0], b2 = cm[1], c = cm[2], d = cm[3], e = cm[4], f2 = cm[5]; // calcMatrix.setQuad
        s.quad[0] = (float)(x * a + y * c + e);
        s.quad[1] = (float)(x * b2 + y * d + f2);
        s.quad[2] = (float)(x * a + yh * c + e);
        s.quad[3] = (float)(x * b2 + yh * d + f2);
        s.quad[4] = (float)(xw * a + yh * c + e);
        s.quad[5] = (float)(xw * b2 + yh * d + f2);
        s.quad[6] = (float)(xw * a + y * c + e);
        s.quad[7] = (float)(xw * b2 + y * d + f2);
        if (quad_batch(ctx, bh, dctx, gltex, nine_ro, &s)) goto out;
    }
    st_nine++;
    rc = 1;
out:
    JS_FreeValue(ctx, gltex);
    JS_FreeValue(ctx, source);
    JS_FreeValue(ctx, frame);
    JS_FreeValue(ctx, camera);
    JS_FreeValue(ctx, verts);
    JS_FreeValue(ctx, bh);
    return rc;
}

// NineSlice.prototype.renderWebGL.
static JSValue js_p4_nine(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (r_on && argc >= 4) {
        mul_t m = {1, 1, 1, false};
        int r = nine_slice(ctx, argv[1], argv[2], argv[3], &m);
        if (r < 0) return JS_EXCEPTION;
        if (r) return JS_UNDEFINED;
    }
    return JS_Call(ctx, FN[F_nineJS], this_val, argc, argv);
}

// One character of a bitmap text: BatchChar(drawingContext, submitter, src, char, glyph, ox, oy,
// calcMatrix, tint, roundVertices) with SubmitterQuad.run as submit() has it (the tints from the plain
// object Phaser passes; since 4.3 it has the text's secondary tint too). ro: the submitter's render
// options, set at the first character.
typedef struct {
    JSValueConst sub, src, dctx, bh, gltex;
    JSValue ro;     // owned; JS_UNDEFINED until the first character
    float cm[6];
    double dox, doy;
    bool round;     // Phaser 4.3: willRoundVertices(camera, onlyTranslate)
} bt_state;

static int bt_char(JSContext *ctx, bt_state *b, JSValueConst ch, JSValueConst glyph, double ox, double oy, sub_out *s) {
    double cx, cy, cw, chh;
    if (gnum(ctx, ch, A_x, &cx) || gnum(ctx, ch, A_y, &cy) || gnum(ctx, ch, A_w, &cw) || gnum(ctx, ch, A_h, &chh) ||
        gnum(ctx, glyph, A_u0, &s->u0) || gnum(ctx, glyph, A_v0, &s->v0) || gnum(ctx, glyph, A_u1, &s->u1) ||
        gnum(ctx, glyph, A_v1, &s->v1)) return -1;
    double x = (cx - b->dox) + ox, y = (cy - b->doy) + oy, xw = x + cw, yh = y + chh;
    double a = b->cm[0], b2 = b->cm[1], c = b->cm[2], d = b->cm[3], e = b->cm[4], f = b->cm[5];
    double q[8] = {x * a + y * c + e, x * b2 + y * d + f, x * a + yh * c + e, x * b2 + yh * d + f,
                   xw * a + yh * c + e, xw * b2 + yh * d + f, xw * a + y * c + e, xw * b2 + y * d + f};
    for (int k = 0; k < 8; k++) s->quad[k] = (float)(b->round ? js_round(q[k]) : q[k]);
    if (JS_IsUndefined(b->ro)) { // this.setRenderOptions(gameObject)
        b->ro = JS_GetProperty(ctx, b->sub, AT[A__renderOptions]);
        if (JS_IsException(b->ro)) { b->ro = JS_UNDEFINED; return -1; }
        int r = render_options(ctx, b->sub, b->src, b->ro);
        if (r < 0) return -1;
        if (r == 1) {
            if (call_v(ctx, b->sub, A_setRenderOptions, 1, &b->src)) return -1;
            JS_FreeValue(ctx, b->ro); // it may have replaced it
            b->ro = JS_GetProperty(ctx, b->sub, AT[A__renderOptions]);
            if (JS_IsException(b->ro)) { b->ro = JS_UNDEFINED; return -1; }
        }
    }
    if (quad_batch(ctx, b->bh, b->dctx, b->gltex, b->ro, s)) return -1;
    st_bt_chars++;
    return 0;
}

// The four tints of a tint data object: getTint(color, src._alphaXX), in sub_out's order.
static void bt_tints(const double rgb[4], const double al[4], double mul, sub_out *s) {
    for (int k = 0; k < 4; k++) s->tint[k] = tint_alpha(rgb[k], mul * al[k]);
}

// Phaser's BitmapTextWebGLRenderer(renderer, src, drawingContext, parentMatrix) when its submitter
// is Phaser's SubmitterQuad (the native run, Phaser's setRenderOptions and run hooks) and the batch
// handler Phaser's. Its character layout is Phaser's getTextBounds. m: a container's multipliers.
// 1: drawn; 0: not those nodes, or lighting (the caller runs Phaser's); -1.
static int bitmap_text(JSContext *ctx, JSValueConst src, JSValueConst dctx, JSValueConst parent, const mul_t *m) {
    int rc = -1;
    JSValue sub = JS_UNDEFINED, bhn = JS_UNDEFINED, bh = JS_UNDEFINED, text = JS_UNDEFINED, camera = JS_UNDEFINED;
    JSValue frame = JS_UNDEFINED, source = JS_UNDEFINED, gltex = JS_UNDEFINED, bounds = JS_UNDEFINED;
    JSValue chars = JS_UNDEFINED, colors = JS_UNDEFINED;
    bt_state b = {.ro = JS_UNDEFINED};
    sub_out s1 = {.tint2 = {JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED}}, s2 = s1;
    sub = role_node(ctx, src, AT[A_Submitter]);
    if (JS_IsException(sub)) goto out;
    {
        JSValue run = JS_GetProperty(ctx, sub, AT[A_run]), sro = JS_GetProperty(ctx, sub, AT[A_setRenderOptions]);
        bool mine = same_fn(run, run_fn) && same_fn(sro, FN[F_setRenderOptions]) && default_hooks(ctx, sub);
        JS_FreeValue(ctx, run);
        JS_FreeValue(ctx, sro);
        bool lit;
        if (mine && gbool(ctx, src, A_lighting, &lit)) goto out;
        if (!mine || lit) { rc = 0; goto out; }
    }
    bhn = JS_GetProperty(ctx, sub, AT[A_batchHandler]);
    if (JS_IsException(bhn)) goto out;
    {
        JSAtom bha = JS_ValueToAtom(ctx, bhn);
        if (bha == JS_ATOM_NULL) goto out;
        bh = role_node(ctx, src, bha);
        JS_FreeAtom(ctx, bha);
        if (JS_IsException(bh)) goto out;
        JSValue f = JS_GetProperty(ctx, bh, AT[A_batch]), ur = JS_GetProperty(ctx, bh, AT[A_updateRenderOptions]),
                bt = JS_GetProperty(ctx, bh, AT[A_batchTextures]);
        bool mine = (same_fn(f, FN[F_batch]) || same_fn(f, batch_fn)) && same_fn(ur, FN[F_updateRenderOptions]) && same_fn(bt, FN[F_batchTextures]);
        JS_FreeValue(ctx, f);
        JS_FreeValue(ctx, ur);
        JS_FreeValue(ctx, bt);
        if (!mine) { rc = 0; goto out; }
    }
    double len;
    text = JS_GetProperty(ctx, src, AT[A__text]);
    if (JS_IsException(text) || gnum(ctx, text, A_length, &len)) goto out;
    if (len == 0) { rc = 1; goto out; }
    camera = JS_GetProperty(ctx, dctx, AT[A_camera]);
    if (JS_IsException(camera) || add_to_render_list(ctx, camera, src)) goto out;
    if (calc_matrix(ctx, src, dctx, camera, parent, m, b.cm)) goto out;
    colors = JS_GetProperty(ctx, src, AT[A_charColors]);
    if (JS_IsException(colors)) goto out;
    static const int tints[4] = {A_tintTopLeft, A_tintBottomLeft, A_tintTopRight, A_tintBottomRight};
    static const int alphas[4] = {A__alphaTL, A__alphaBL, A__alphaTR, A__alphaBR};
    double rgb[4], al[4];
    if (gnum(ctx, src, A_tintMode, &s1.tint_mode)) goto out;
    for (int k = 0; k < 4; k++) {
        if (gnum(ctx, src, tints[k], &rgb[k]) || gnum(ctx, src, alphas[k], &al[k])) goto out;
        if (m->on) al[k] = clamp01(al[k] * m->alpha);
    }
    bt_tints(rgb, al, 1, &s1);
    static const int tints2[4] = {A_tint2TopLeft, A_tint2BottomLeft, A_tint2TopRight, A_tint2BottomRight};
    for (int k = 0; k < 4; k++) { // the secondary tint (Phaser 4.3), for the shadow and coloured characters too
        s1.tint2[k] = JS_GetProperty(ctx, src, AT[tints2[k]]);
        if (JS_IsException(s1.tint2[k])) { s1.tint2[k] = JS_UNDEFINED; goto out; }
        s2.tint2[k] = JS_DupValue(ctx, s1.tint2[k]);
    }
    {
        bool only = b.cm[0] == 1 && b.cm[1] == 0 && b.cm[2] == 0 && b.cm[3] == 1;
        int wr = will_round(ctx, src, camera, only);
        if (wr < 0) goto out;
        b.round = wr;
    }
    bounds = call_m(ctx, src, A_getTextBounds, 1, (JSValueConst[]){JS_FALSE});
    if (JS_IsException(bounds)) goto out;
    chars = JS_GetProperty(ctx, bounds, AT[A_characters]);
    double n;
    if (JS_IsException(chars) || gnum(ctx, chars, A_length, &n)) goto out;
    double sx, sy;
    if (gnum(ctx, src, A_dropShadowX, &sx) || gnum(ctx, src, A_dropShadowY, &sy)) goto out;
    frame = JS_GetProperty(ctx, src, AT[A_frame]);
    if (JS_IsException(frame)) goto out;
    source = JS_GetProperty(ctx, frame, AT[A_source]);
    if (JS_IsException(source)) goto out;
    gltex = JS_GetProperty(ctx, source, AT[A_glTexture]);
    if (JS_IsException(gltex) || gnum(ctx, src, A_displayOriginX, &b.dox) || gnum(ctx, src, A_displayOriginY, &b.doy)) goto out;
    b.sub = sub, b.src = src, b.dctx = dctx, b.bh = bh, b.gltex = gltex;
    bool shadow = sx != 0 || sy != 0;
    if (shadow) {
        double col, sa, srgb[4];
        if (gnum(ctx, src, A_dropShadowColor, &col) || gnum(ctx, src, A_dropShadowAlpha, &sa)) goto out;
        for (int k = 0; k < 4; k++) srgb[k] = col;
        s2.tint_mode = 1;
        bt_tints(srgb, al, sa, &s2);
    }
    for (int pass = shadow ? 0 : 1; pass < 2; pass++) {
        for (int64_t i = 0; i < (int64_t)n; i++) {
            JSValue ch = JS_GetPropertyInt64(ctx, chars, i);
            if (JS_IsException(ch)) goto out;
            JSValue glyph = JS_GetProperty(ctx, ch, AT[A_glyph]);
            double code, gw, gh;
            int r = -1;
            if (JS_IsException(glyph) || gnum(ctx, ch, A_code, &code) || gnum(ctx, glyph, A_width, &gw) ||
                gnum(ctx, glyph, A_height, &gh)) goto ch_out;
            r = 0;
            if (code == 32 || gw == 0 || gh == 0) goto ch_out;
            if (pass == 0) { r = bt_char(ctx, &b, ch, glyph, sx, sy, &s2); goto ch_out; }
            JSValue ci = JS_GetProperty(ctx, ch, AT[A_i]);
            if (JS_IsException(ci)) { r = -1; goto ch_out; }
            JSValue color = JS_GetPropertyValue(ctx, colors, ci); // frees ci
            if (JS_IsException(color)) { r = -1; goto ch_out; }
            if (JS_ToBool(ctx, color)) {
                static const int ctints[4] = {A_tintTL, A_tintBL, A_tintTR, A_tintBR};
                double crgb[4];
                r = gnum(ctx, color, A_tintEffect, &s2.tint_mode);
                for (int k = 0; k < 4 && !r; k++) r = gnum(ctx, color, ctints[k], &crgb[k]);
                if (!r) {
                    bt_tints(crgb, al, 1, &s2);
                    r = bt_char(ctx, &b, ch, glyph, 0, 0, &s2);
                }
            } else r = bt_char(ctx, &b, ch, glyph, 0, 0, &s1);
            JS_FreeValue(ctx, color);
        ch_out:
            JS_FreeValue(ctx, glyph);
            JS_FreeValue(ctx, ch);
            if (r) goto out;
        }
    }
    st_bt++;
    rc = 1;
out:
    for (int k = 0; k < 4; k++) JS_FreeValue(ctx, s1.tint2[k]), JS_FreeValue(ctx, s2.tint2[k]);
    JS_FreeValue(ctx, b.ro);
    JS_FreeValue(ctx, colors);
    JS_FreeValue(ctx, chars);
    JS_FreeValue(ctx, bounds);
    JS_FreeValue(ctx, gltex);
    JS_FreeValue(ctx, source);
    JS_FreeValue(ctx, frame);
    JS_FreeValue(ctx, camera);
    JS_FreeValue(ctx, text);
    JS_FreeValue(ctx, bh);
    JS_FreeValue(ctx, bhn);
    JS_FreeValue(ctx, sub);
    return rc;
}

// BitmapText.prototype.renderWebGL.
static JSValue js_p4_bitmap_text(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (r_on && argc >= 4) {
        mul_t m = {1, 1, 1, false};
        int r = bitmap_text(ctx, argv[1], argv[2], argv[3], &m);
        if (r < 0) return JS_EXCEPTION;
        if (r) return JS_UNDEFINED;
    }
    return JS_Call(ctx, FN[F_btJS], this_val, argc, argv);
}

// A bitmap text in a container (Phaser's Alpha and ScrollFactor, its render step Phaser's or the
// native one) drawn with the multipliers. 1: drawn; 0: not one; -1.
static int child_bitmap(JSContext *ctx, JSValueConst child, JSValueConst dctx, JSValueConst tm, const mul_t *m) {
    int ok = proto_fast(ctx, child);
    if (ok != 1) return ok < 0 ? -1 : 0;
    JSValue steps = JS_GetProperty(ctx, child, AT[A__renderSteps]);
    if (JS_IsException(steps)) return -1;
    JSValue step = JS_GetPropertyUint32(ctx, steps, 0);
    JS_FreeValue(ctx, steps);
    if (JS_IsException(step)) return -1;
    bool mine = same_fn(step, bt_fn) || same_fn(step, FN[F_btJS]);
    JS_FreeValue(ctx, step);
    return mine ? bitmap_text(ctx, child, dctx, tm, m) : 0;
}

// A nine-slice in a container (AlphaSingle and ScrollFactor, its render step Phaser's or the
// native one) drawn with the multipliers. 1: drawn; 0: not one; -1.
static int child_nine(JSContext *ctx, JSValueConst child, JSValueConst dctx, JSValueConst tm, const mul_t *m) {
    int ok = proto_fast(ctx, child);
    if (ok != 3) return ok < 0 ? -1 : 0;
    JSValue steps = JS_GetProperty(ctx, child, AT[A__renderSteps]);
    if (JS_IsException(steps)) return -1;
    JSValue step = JS_GetPropertyUint32(ctx, steps, 0);
    JS_FreeValue(ctx, steps);
    if (JS_IsException(step)) return -1;
    bool mine = same_fn(step, nine_fn) || same_fn(step, FN[F_nineJS]);
    JS_FreeValue(ctx, step);
    return mine ? nine_slice(ctx, child, dctx, tm, m) : 0;
}

// A container child drawn with the multipliers: an image, sprite or text whose render step is
// Phaser's, submitted by the native SubmitterQuad.run with Phaser's setRenderOptions (the game's
// own read the object, and might read its alpha), or with any setRenderOptions when fields_set
// (the container's multipliers already set on the child, m off). 1: drawn; 0: not one (the
// caller does what Phaser does); -1.
static int child_fast(JSContext *ctx, JSValueConst child, JSValueConst dctx, JSValueConst camera, JSValueConst tm, const mul_t *m,
                      bool fields_set) {
    int ok = proto_fast(ctx, child);
    if (ok != 1) return ok < 0 ? -1 : 0;
    JSValue steps = JS_GetProperty(ctx, child, AT[A__renderSteps]);
    if (JS_IsException(steps)) return -1;
    JSValue step = JS_GetPropertyUint32(ctx, steps, 0);
    JS_FreeValue(ctx, steps);
    if (JS_IsException(step)) return -1;
    bool lazy = same_fn(step, FN[F_textLazy]);
    bool text = lazy || same_fn(step, FN[F_textRender]);
    bool fast = text || same_fn(step, FN[F_spriteRender]) || same_fn(step, FN[F_imageRender]);
    JS_FreeValue(ctx, step);
    if (!fast) return 0;
    if (lazy) { // js/fastpath4.js's texts: a change is drawn and uploaded when the text is rendered
        JSValue d = JS_GetProperty(ctx, child, AT[A__pkrTextDirty]);
        if (JS_IsException(d)) return -1;
        bool dirty = JS_ToBool(ctx, d);
        JS_FreeValue(ctx, d);
        if (dirty) {
            JSValue r = JS_Call(ctx, FN[F_textDraw], JS_UNDEFINED, 1, &child);
            if (JS_IsException(r)) return -1;
            JS_FreeValue(ctx, r);
        }
    }
    JSValue sub = role_node(ctx, child, AT[A_Submitter]);
    if (JS_IsException(sub)) return -1;
    JSValue run = JS_GetProperty(ctx, sub, AT[A_run]), sro = JS_GetProperty(ctx, sub, AT[A_setRenderOptions]);
    bool mine = same_fn(run, run_fn) && (fields_set || same_fn(sro, FN[F_setRenderOptions]));
    JS_FreeValue(ctx, run);
    JS_FreeValue(ctx, sro);
    int r = 0;
    JSValue tx = JS_UNDEFINED, tf = JS_UNDEFINED;
    if (!mine) goto out;
    r = -1;
    tx = role_node(ctx, child, AT[A_Texturer]);
    tf = role_node(ctx, child, AT[A_Transformer]);
    if (JS_IsException(tx) || JS_IsException(tf)) goto out;
    bool lit;
    if (gbool(ctx, child, A_lighting, &lit)) goto out;
    r = lit ? 0 : submit_ok(ctx, sub, child, tx, tf);
    if (r <= 0) goto out;
    r = -1;
    if (text) { // TextWebGLRenderer: nothing for an empty text
        double w, h;
        if (gnum(ctx, child, A_width, &w) || gnum(ctx, child, A_height, &h)) goto out;
        if (w == 0 || h == 0) { r = 1; goto out; }
    }
    if (add_to_render_list(ctx, camera, child)) goto out;
    if (submit(ctx, sub, dctx, child, tm, tx, tf, JS_UNDEFINED, JS_UNDEFINED, m)) goto out;
    r = 1;
out:
    JS_FreeValue(ctx, tx);
    JS_FreeValue(ctx, tf);
    JS_FreeValue(ctx, sub);
    return r;
}

static int set_alpha_single(JSContext *ctx, JSValueConst ct, double v) { // AlphaSingle's alpha setter
    double rf;
    v = clamp01(v);
    if (snum(ctx, ct, A__alpha, v) || gnum(ctx, ct, A_renderFlags, &rf)) return -1;
    return sset(ctx, ct, A_renderFlags, JS_NewInt32(ctx, v == 0 ? to_i32(rf) & ~2 : to_i32(rf) | 2));
}

// A container in a container, its render step the native one: Phaser's setScrollFactor and
// setAlpha around it (the parent's multipliers) done here as those functions do them, without
// calling them and renderWebGLStep. 1: drawn; 0: not one; -1.
static int child_container(JSContext *ctx, JSValueConst renderer, JSValueConst child, JSValueConst dctx,
                           JSValueConst tm, JSValueConst children, int64_t i, const mul_t *m) {
    int ok = proto_fast(ctx, child);
    if (ok != 2) return ok < 0 ? -1 : 0;
    JSValue steps = JS_GetProperty(ctx, child, AT[A__renderSteps]);
    if (JS_IsException(steps)) return -1;
    JSValue step = JS_GetPropertyUint32(ctx, steps, 0);
    JS_FreeValue(ctx, steps);
    if (JS_IsException(step)) return -1;
    bool mine = same_fn(step, container_fn);
    JS_FreeValue(ctx, step);
    if (!mine) return 0;
    double a;
    if (gnum(ctx, child, A__alpha, &a)) return -1;
    int r = -1;
    JSValue csx = JS_GetProperty(ctx, child, AT[A_scrollFactorX]), csy = JS_GetProperty(ctx, child, AT[A_scrollFactorY]);
    if (JS_IsException(csx) || JS_IsException(csy)) goto out;
    if (snum(ctx, child, A_scrollFactorX, to_num(ctx, csx) * m->sfx) || snum(ctx, child, A_scrollFactorY, to_num(ctx, csy) * m->sfy) ||
        set_alpha_single(ctx, child, a * m->alpha)) goto out;
    JSValueConst args[7] = {renderer, child, dctx, tm, JS_NewInt32(ctx, 0), children, JS_NewInt64(ctx, i)};
    JSValue ret = JS_Call(ctx, container_fn, JS_UNDEFINED, 7, args);
    if (JS_IsException(ret)) goto out;
    JS_FreeValue(ctx, ret);
    if (set_alpha_single(ctx, child, a) || sset(ctx, child, A_scrollFactorX, JS_DupValue(ctx, csx)) ||
        sset(ctx, child, A_scrollFactorY, JS_DupValue(ctx, csy))) goto out;
    r = 1;
out:
    JS_FreeValue(ctx, csx);
    JS_FreeValue(ctx, csy);
    return r;
}

// localTransform for a container: TransformMatrix loadIdentity / multiply / translate / rotate /
// scale, or applyITRS without a parent.
static int container_matrix(JSContext *ctx, JSValueConst ct, JSValueConst parent, JSValueConst tm) {
    float *t = mat_of(ctx, tm);
    if (!t) { JS_ThrowTypeError(ctx, "fastpath4: container matrix"); return -1; }
    double x, y, rot, sx, sy;
    if (gnum(ctx, ct, A_x, &x) || gnum(ctx, ct, A_y, &y) || gnum(ctx, ct, A_rotation, &rot) ||
        gnum(ctx, ct, A_scaleX, &sx) || gnum(ctx, ct, A_scaleY, &sy)) return -1;
    if (JS_ToBool(ctx, parent)) {
        float *p = mat_of(ctx, parent);
        if (!p) { JS_ThrowTypeError(ctx, "fastpath4: parent matrix"); return -1; }
        t[0] = 1; t[1] = 0; t[2] = 0; t[3] = 1; t[4] = 0; t[5] = 0;
        {   // multiply(parent)
            double a = t[0], b = t[1], c = t[2], d = t[3], e = t[4], f = t[5];
            double sa = p[0], sb = p[1], sc = p[2], sd = p[3], se = p[4], sf = p[5];
            t[0] = (float)((sa * a) + (sb * c));
            t[1] = (float)((sa * b) + (sb * d));
            t[2] = (float)((sc * a) + (sd * c));
            t[3] = (float)((sc * b) + (sd * d));
            t[4] = (float)((se * a) + (sf * c) + e);
            t[5] = (float)((se * b) + (sf * d) + f);
        }
        t[4] = (float)((double)t[0] * x + (double)t[2] * y + (double)t[4]); // translate
        t[5] = (float)((double)t[1] * x + (double)t[3] * y + (double)t[5]);
        {   // rotate
            double sn = m_sin(rot), cs = m_cos(rot), a = t[0], b = t[1], c = t[2], d = t[3];
            t[0] = (float)(a * cs + c * sn);
            t[1] = (float)(b * cs + d * sn);
            t[2] = (float)(a * -sn + c * cs);
            t[3] = (float)(b * -sn + d * cs);
        }
        t[0] = (float)(t[0] * sx); t[1] = (float)(t[1] * sx); // scale
        t[2] = (float)(t[2] * sy); t[3] = (float)(t[3] * sy);
    } else {
        double sn = m_sin(rot), cs = m_cos(rot);
        t[4] = (float)x;
        t[5] = (float)y;
        t[0] = (float)(cs * sx);
        t[1] = (float)(sn * sx);
        t[2] = (float)(-sn * sy);
        t[3] = (float)(cs * sy);
    }
    return 0;
}

// Phaser's ContainerWebGLRenderer(renderer, container, drawingContext, parentMatrix, ...), with its
// images, sprites and texts drawn by child_fast.
static JSValue js_p4_container(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (!r_on || argc < 4) return JS_Call(ctx, FN[F_containerJS], this_val, argc, argv);
    JSValueConst renderer = argv[0], ct = argv[1], dctx = argv[2], parent = argv[3];
    JSValue camera = JS_GetProperty(ctx, dctx, AT[A_camera]);
    if (JS_IsException(camera)) return JS_EXCEPTION;
    JSValue children = JS_UNDEFINED, tm = JS_UNDEFINED, base = JS_DupValue(ctx, dctx), cur = JS_UNDEFINED;
    JSValue ret = JS_EXCEPTION;
    if (add_to_render_list(ctx, camera, ct)) goto out;
    children = JS_GetProperty(ctx, ct, AT[A_list]);
    double n;
    if (JS_IsException(children) || gnum(ctx, children, A_length, &n)) goto out;
    if (n == 0) { ret = JS_UNDEFINED; goto out; }
    tm = JS_GetProperty(ctx, ct, AT[A_localTransform]);
    if (JS_IsException(tm) || container_matrix(ctx, ct, parent, tm)) goto out;
    JSValue cbm = JS_GetProperty(ctx, ct, AT[A_blendMode]), bbm = JS_GetProperty(ctx, base, AT[A_blendMode]);
    bool ct_blend = !JS_IsStrictEqual(ctx, cbm, JS_NewInt32(ctx, -1)), base0 = JS_IsStrictEqual(ctx, bbm, JS_NewInt32(ctx, 0));
    JS_FreeValue(ctx, cbm);
    JS_FreeValue(ctx, bbm);
    if (!ct_blend && !base0) {
        JSValue c = call_m(ctx, base, A_getClone, 0, NULL);
        if (JS_IsException(c)) goto out;
        JS_FreeValue(ctx, base);
        base = c;
        JSValue zero = JS_NewInt32(ctx, 0);
        if (call_v(ctx, base, A_setBlendMode, 1, &zero) || call_v(ctx, base, A_use, 0, NULL)) goto out;
    }
    cur = JS_DupValue(ctx, base);
    mul_t m = {0, 0, 0, true};
    if (gnum(ctx, ct, A_alpha, &m.alpha) || gnum(ctx, ct, A_scrollFactorX, &m.sfx) || gnum(ctx, ct, A_scrollFactorY, &m.sfy)) goto out;
    for (int64_t i = 0; i < (int64_t)n; i++) {
        JSValue child = JS_GetPropertyInt64(ctx, children, i);
        if (JS_IsException(child)) goto out;
        int rc = -1;
        int wr = will_render(ctx, child, camera);
        if (wr <= 0) { JS_FreeValue(ctx, child); if (wr < 0) goto out; continue; }
        JSValue a[4] = {JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED}, csx = JS_UNDEFINED, csy = JS_UNDEFINED;
        JSValue fsf = JS_UNDEFINED, fal = JS_UNDEFINED;
        if (!ct_blend) { // a child with another blend mode gets a context of its own
            JSValue chbm = JS_GetProperty(ctx, child, AT[A_blendMode]);
            if (JS_IsStrictEqual(ctx, chbm, JS_NewInt32(ctx, skip_check))) {
                // Phaser 4.3: one without a blend mode of its own (a nested container) goes back
                // to the base context rather than keep a previous sibling's
                JS_FreeValue(ctx, chbm);
                if (!JS_IsStrictEqual(ctx, cur, base)) {
                    JS_FreeValue(ctx, cur);
                    cur = JS_DupValue(ctx, base);
                    if (call_v(ctx, cur, A_use, 0, NULL)) goto child_out;
                }
                goto blend_done;
            }
            JSValue curbm = JS_GetProperty(ctx, cur, AT[A_blendMode]);
            bool other = !JS_IsStrictEqual(ctx, chbm, curbm);
            JS_FreeValue(ctx, curbm);
            if (other) {
                JSValue c = call_m(ctx, base, A_getClone, 0, NULL);
                if (JS_IsException(c)) { JS_FreeValue(ctx, chbm); goto child_out; }
                JS_FreeValue(ctx, cur);
                cur = c;
                if (call_v(ctx, cur, A_setBlendMode, 1, &chbm) || call_v(ctx, cur, A_use, 0, NULL)) { JS_FreeValue(ctx, chbm); goto child_out; }
            }
            JS_FreeValue(ctx, chbm);
        }
    blend_done:
        {
            int f = child_fast(ctx, child, cur, camera, tm, &m, false);
            if (f < 0) goto child_out;
            if (f) { rc = 0; st_child_fast++; goto child_out; }
            f = child_container(ctx, renderer, child, cur, tm, children, i, &m);
            if (f < 0) goto child_out;
            if (f) { rc = 0; st_child_ct++; goto child_out; }
            f = child_nine(ctx, child, cur, tm, &m);
            if (f < 0) goto child_out;
            if (f) { rc = 0; goto child_out; }
            f = child_bitmap(ctx, child, cur, tm, &m);
            if (f < 0) goto child_out;
            if (f) { rc = 0; goto child_out; }
        }
        st_child_slow++;
        {   // Phaser's Alpha and ScrollFactor (proto_fast 1): their fields set as setScrollFactor(x, y)
            // and setAlpha(tl, tr, bl, br) set them, without the ~20 calls (1.1.20).
            int pf = proto_fast(ctx, child);
            if (pf < 0) goto child_out;
            if (pf == 1) {
                static const int corner[4] = {A__alphaTL, A__alphaTR, A__alphaBL, A__alphaBR};
                for (int k = 0; k < 4; k++) {
                    a[k] = JS_GetProperty(ctx, child, AT[corner[k]]);
                    if (JS_IsException(a[k])) goto child_out;
                }
                csx = JS_GetProperty(ctx, child, AT[A_scrollFactorX]);
                csy = JS_GetProperty(ctx, child, AT[A_scrollFactorY]);
                if (JS_IsException(csx) || JS_IsException(csy)) goto child_out;
                if (snum(ctx, child, A_scrollFactorX, to_num(ctx, csx) * m.sfx) ||
                    snum(ctx, child, A_scrollFactorY, to_num(ctx, csy) * m.sfy)) goto child_out;
                for (int k = 0; k < 4; k++)
                    if (snum(ctx, child, corner[k], clamp01(to_num(ctx, a[k]) * m.alpha))) goto child_out;
                // Then, for a sprite, image or text with the native SubmitterQuad.run and a setRenderOptions
                // of the game's (which reads the fields just set), its renderer as child_fast has it.
                mul_t m0 = {1, 1, 1, false};
                int f = child_fast(ctx, child, cur, camera, tm, &m0, true);
                if (f < 0) goto child_out;
                if (f) st_child_set_fast++;
                else {
                    JSValue idx = JS_NewInt64(ctx, i);
                    JSValueConst args[7] = {renderer, child, cur, tm, JS_UNDEFINED, children, idx};
                    if (call_v(ctx, child, A_renderWebGLStep, 7, args)) goto child_out;
                }
                for (int k = 0; k < 4; k++)
                    if (snum(ctx, child, corner[k], clamp01(to_num(ctx, a[k])))) goto child_out;
                if (sset(ctx, child, A_scrollFactorX, JS_DupValue(ctx, csx)) ||
                    sset(ctx, child, A_scrollFactorY, JS_DupValue(ctx, csy))) goto child_out;
                st_child_set++;
                rc = 0;
                goto child_out;
            }
        }
        // Phaser's way: the multipliers set on the child around its render step.
        a[0] = JS_GetProperty(ctx, child, AT[A_alphaTopLeft]);
        if (JS_IsException(a[0])) goto child_out;
        if (!JS_IsUndefined(a[0])) {
            a[1] = JS_GetProperty(ctx, child, AT[A_alphaTopRight]);
            a[2] = JS_GetProperty(ctx, child, AT[A_alphaBottomLeft]);
            a[3] = JS_GetProperty(ctx, child, AT[A_alphaBottomRight]);
            if (JS_IsException(a[1]) || JS_IsException(a[2]) || JS_IsException(a[3])) goto child_out;
        } else {
            JS_FreeValue(ctx, a[0]);
            a[0] = JS_GetProperty(ctx, child, AT[A_alpha]);
            if (JS_IsException(a[0])) goto child_out;
            for (int k = 1; k < 4; k++) a[k] = JS_DupValue(ctx, a[0]);
        }
        csx = JS_GetProperty(ctx, child, AT[A_scrollFactorX]);
        csy = JS_GetProperty(ctx, child, AT[A_scrollFactorY]);
        if (JS_IsException(csx) || JS_IsException(csy)) goto child_out;
        fsf = JS_GetProperty(ctx, child, AT[A_setScrollFactor]);
        if (JS_IsException(fsf)) goto child_out;
        bool has_sf = JS_ToBool(ctx, fsf);
        if (has_sf) {
            JSValue v[2] = {JS_NewFloat64(ctx, to_num(ctx, csx) * m.sfx), JS_NewFloat64(ctx, to_num(ctx, csy) * m.sfy)};
            JSValue r = JS_Call(ctx, fsf, child, 2, v);
            if (JS_IsException(r)) goto child_out;
            JS_FreeValue(ctx, r);
        }
        fal = JS_GetProperty(ctx, child, AT[A_setAlpha]);
        if (JS_IsException(fal)) goto child_out;
        bool has_al = JS_ToBool(ctx, fal);
        if (has_al) {
            JSValue v[4];
            for (int k = 0; k < 4; k++) v[k] = JS_NewFloat64(ctx, to_num(ctx, a[k]) * m.alpha);
            JSValue r = JS_Call(ctx, fal, child, 4, v);
            if (JS_IsException(r)) goto child_out;
            JS_FreeValue(ctx, r);
        }
        {
            JSValue idx = JS_NewInt64(ctx, i);
            JSValueConst args[7] = {renderer, child, cur, tm, JS_UNDEFINED, children, idx};
            if (call_v(ctx, child, A_renderWebGLStep, 7, args)) goto child_out;
        }
        if (has_al) { // (Phaser reads setAlpha / setScrollFactor again; the same functions)
            JSValue r = JS_Call(ctx, fal, child, 4, a);
            if (JS_IsException(r)) goto child_out;
            JS_FreeValue(ctx, r);
        }
        if (has_sf) {
            JSValue v[2] = {csx, csy};
            JSValue r = JS_Call(ctx, fsf, child, 2, v);
            if (JS_IsException(r)) goto child_out;
            JS_FreeValue(ctx, r);
        }
        rc = 0;
    child_out:
        for (int k = 0; k < 4; k++) JS_FreeValue(ctx, a[k]);
        JS_FreeValue(ctx, csx);
        JS_FreeValue(ctx, csy);
        JS_FreeValue(ctx, fsf);
        JS_FreeValue(ctx, fal);
        JS_FreeValue(ctx, child);
        if (rc) goto out;
    }
    if (!same_obj(cur, dctx) && call_v(ctx, cur, A_release, 0, NULL)) goto out;
    ret = JS_UNDEFINED;
out:
    JS_FreeValue(ctx, cur);
    JS_FreeValue(ctx, base);
    JS_FreeValue(ctx, tm);
    JS_FreeValue(ctx, children);
    JS_FreeValue(ctx, camera);
    return ret;
}

// ---------------------------------------------------------------- draws
// WebGLRenderer.drawElements(drawingContext, textures, program, vao, count, offset, topology):
// DrawingContext.beginDraw (WebGLTextureUnitsWrapper.unbindTexture, then WebGLGlobalWrapper.update
// of the context's state), WebGLProgramWrapper.bind, WebGLVAOWrapper.bind,
// WebGLTextureUnitsWrapper.bindUnits and gl.drawElements. Phaser's versions compare ~40 fields of
// nested state objects through ~30 small functions for each of the 20-30 draws of a battle frame
// (~26 us of JS per draw on the desktop). These do the same comparisons, copies and GL calls in
// the same order. GL calls go through the gl object's methods (the runtime's tracking stays the same).

enum {
    D_state, D_bindings, D_activeTexture, D_arrayBuffer, D_elementArrayBuffer, D_framebuffer, D_program,
    D_renderbuffer, D_blend, D_enabled, D_color, D_equation, D_func, D_colorClearValue, D_colorWritemask,
    D_cullFace, D_depthTest, D_scissor, D_enable, D_box, D_stencil, D_clear, D_ref, D_mask, D_op, D_fail,
    D_zfail, D_zpass, D_writeMask, D_texturing, D_flipY, D_premultiplyAlpha, D_vao, D_viewport, D_renderer,
    D_gl, D_bufferType, D_webGLBuffer, D_webGLFramebuffer, D_webGLProgram, D_vertexArrayObject, D_texture,
    D_glWrapper, D_glTextureUnits, D_units, D_maxTextures, D_webGLTexture, D_needsMipmapRegeneration,
    D_generateMipmap, D_glState, D_uniformRequests, D_each, D__processUniformRequest, D_shaderSetters,
    D_constants, D_size, D_entries, D_beginDraw, D_update, D_bind, D_bindUnits, D_unbindTexture, D_length,
    // gl methods (activeTexture, enable... above double as names)
    D_bindBuffer, D_bindFramebuffer, D_useProgram, D_bindRenderbuffer, D_blendColor, D_disable,
    D_blendEquationSeparate, D_blendFuncSeparate, D_clearColor, D_colorMask, D_clearStencil, D_stencilFunc,
    D_stencilOp, D_stencilMask, D_pixelStorei, D_bindVertexArray, D_bindTexture, D_drawElements,
    D_COUNT
};
static const char *const d_names[D_COUNT] = {
    "state", "bindings", "activeTexture", "arrayBuffer", "elementArrayBuffer", "framebuffer", "program",
    "renderbuffer", "blend", "enabled", "color", "equation", "func", "colorClearValue", "colorWritemask",
    "cullFace", "depthTest", "scissor", "enable", "box", "stencil", "clear", "ref", "mask", "op", "fail",
    "zfail", "zpass", "writeMask", "texturing", "flipY", "premultiplyAlpha", "vao", "viewport", "renderer",
    "gl", "bufferType", "webGLBuffer", "webGLFramebuffer", "webGLProgram", "vertexArrayObject", "texture",
    "glWrapper", "glTextureUnits", "units", "maxTextures", "webGLTexture", "needsMipmapRegeneration",
    "generateMipmap", "glState", "uniformRequests", "each", "_processUniformRequest", "shaderSetters",
    "constants", "size", "entries", "beginDraw", "update", "bind", "bindUnits", "unbindTexture", "length",
    "bindBuffer", "bindFramebuffer", "useProgram", "bindRenderbuffer", "blendColor", "disable",
    "blendEquationSeparate", "blendFuncSeparate", "clearColor", "colorMask", "clearStencil", "stencilFunc",
    "stencilOp", "stencilMask", "pixelStorei", "bindVertexArray", "bindTexture", "drawElements",
};
static JSAtom DA[D_COUNT];
enum { DF_beginDraw, DF_update, DF_unbindTexture, DF_bindUnits, DF_tuBind, DF_vaoBind, DF_programBind,
       DF_processRequest, DF_mapEach, DF_COUNT };
static const char *const df_names[DF_COUNT] = {
    "beginDraw", "update", "unbindTexture", "bindUnits", "tuBind", "vaoBind", "programBind", "processRequest", "mapEach",
};
static JSValue DFN[DF_COUNT];
static bool d_ready;
static double st_draws_native, st_draws_js;

// The GL constants Phaser reads from the context (WebGL's values).
#define K_TEXTURE0 0x84C0
#define K_ARRAY_BUFFER 0x8892
#define K_ELEMENT_ARRAY_BUFFER 0x8893
#define K_FRAMEBUFFER 0x8D40
#define K_RENDERBUFFER 0x8D41
#define K_BLEND 0x0BE2
#define K_CULL_FACE 0x0B44
#define K_DEPTH_TEST 0x0B71
#define K_SCISSOR_TEST 0x0C11
#define K_STENCIL_TEST 0x0B90
#define K_UNPACK_FLIP_Y_WEBGL 0x9240
#define K_UNPACK_PREMULTIPLY_ALPHA_WEBGL 0x9241
#define K_TEXTURE_2D 0x0DE1
#define K_TRIANGLE_STRIP 0x0005
#define K_UNSIGNED_SHORT 0x1403

static JSValue dget(JSContext *ctx, JSValueConst o, int a) { return JS_GetProperty(ctx, o, DA[a]); }
// o[name]() for its effects.
static int dcall(JSContext *ctx, JSValueConst o, int a) {
    JSValue f = dget(ctx, o, a);
    if (JS_IsException(f)) return -1;
    JSValue r = JS_Call(ctx, f, o, 0, NULL);
    JS_FreeValue(ctx, f);
    if (JS_IsException(r)) return -1;
    JS_FreeValue(ctx, r);
    return 0;
}

// gl[name](...args)
static int glc(JSContext *ctx, JSValueConst gl, int a, int argc, JSValueConst *argv) {
    JSValue f = JS_GetProperty(ctx, gl, DA[a]);
    if (JS_IsException(f)) return -1;
    JSValue r = JS_Call(ctx, f, gl, argc, argv);
    JS_FreeValue(ctx, f);
    if (JS_IsException(r)) return -1;
    JS_FreeValue(ctx, r);
    return 0;
}
static int glc_i(JSContext *ctx, JSValueConst gl, int a, double x) {
    JSValue v = JS_NewFloat64(ctx, x);
    return glc(ctx, gl, a, 1, &v);
}
static int gl_toggle(JSContext *ctx, JSValueConst gl, double cap, bool on) {
    JSValue v = JS_NewFloat64(ctx, cap);
    return glc(ctx, gl, on ? D_enable : D_disable, 1, &v);
}

// cur[a] !== v: on a difference cur[a] = v. 1 if different, 0 if not, -1 on an exception.
static int diff_set(JSContext *ctx, JSValueConst cur, int a, JSValueConst v) {
    JSValue c = dget(ctx, cur, a);
    if (JS_IsException(c)) return -1;
    bool d = !JS_IsStrictEqual(ctx, v, c);
    JS_FreeValue(ctx, c);
    if (d && JS_SetProperty(ctx, cur, DA[a], JS_DupValue(ctx, v)) < 0) return -1;
    return d;
}

// The n parts of v (array indices, or the fields f) against cur[a]'s, as Phaser's `x[0] !== ...
// || ...`; on a difference cur[a] = a new array (object) of v's parts. The parts go to out (freed by
// the caller, set even on an exception).
static int diff_parts(JSContext *ctx, JSValueConst cur, int a, JSValueConst v, int n, const int *f, JSValue *out) {
    for (int k = 0; k < n; k++) out[k] = JS_UNDEFINED;
    for (int k = 0; k < n; k++) {
        out[k] = f ? dget(ctx, v, f[k]) : JS_GetPropertyUint32(ctx, v, (uint32_t)k);
        if (JS_IsException(out[k])) return -1;
    }
    JSValue c = dget(ctx, cur, a);
    if (JS_IsException(c)) return -1;
    bool d = false;
    for (int k = 0; k < n && !d; k++) {
        JSValue ck = f ? dget(ctx, c, f[k]) : JS_GetPropertyUint32(ctx, c, (uint32_t)k);
        if (JS_IsException(ck)) { JS_FreeValue(ctx, c); return -1; }
        d = !JS_IsStrictEqual(ctx, out[k], ck);
        JS_FreeValue(ctx, ck);
    }
    JS_FreeValue(ctx, c);
    if (!d) return 0;
    JSValue nv = f ? JS_NewObject(ctx) : JS_NewArray(ctx);
    if (JS_IsException(nv)) return -1;
    for (int k = 0; k < n; k++) {
        int r = f ? JS_SetProperty(ctx, nv, DA[f[k]], JS_DupValue(ctx, out[k]))
                  : JS_SetPropertyUint32(ctx, nv, (uint32_t)k, JS_DupValue(ctx, out[k]));
        if (r < 0) { JS_FreeValue(ctx, nv); return -1; }
    }
    return JS_SetProperty(ctx, cur, DA[a], nv) < 0 ? -1 : 1;
}

// One step of an update: s[a] (skipped when undefined, if `opt`), compared with cur[a] and set.
// Returns 1 to make the GL call, 0 not to, -1 on an exception; *v gets s[a] (freed by the caller).
static int step_scalar(JSContext *ctx, JSValueConst s, JSValueConst cur, int a, bool force, JSValue *v) {
    *v = dget(ctx, s, a);
    if (JS_IsException(*v)) return -1;
    int d = diff_set(ctx, cur, a, *v);
    return d < 0 ? -1 : d || force;
}

static void free_n(JSContext *ctx, JSValue *v, int n) { for (int k = 0; k < n; k++) JS_FreeValue(ctx, v[k]); }

// A step whose value is an array (n) or an object (fields f) and whose GL call takes its parts.
static int step_parts(JSContext *ctx, JSValueConst s, JSValueConst cur, int a, bool force, int n, const int *f,
                      JSValueConst gl, int fn) {
    JSValue v = dget(ctx, s, a);
    if (JS_IsException(v)) return -1;
    JSValue parts[4];
    int d = diff_parts(ctx, cur, a, v, n, f, parts);
    JS_FreeValue(ctx, v);
    int rc = d < 0 ? -1 : 0;
    if (d > 0 || (d == 0 && force)) rc = glc(ctx, gl, fn, n, parts);
    free_n(ctx, parts, n);
    return rc;
}

// A boolean capability (enable/disable) from s[a], as is (blend.enabled, scissor.enable, stencil.enabled).
static int step_cap(JSContext *ctx, JSValueConst s, JSValueConst cur, int a, bool force, JSValueConst gl, double cap) {
    JSValue v;
    int d = step_scalar(ctx, s, cur, a, force, &v);
    int rc = d < 0 ? -1 : 0;
    if (d > 0) rc = gl_toggle(ctx, gl, cap, JS_ToBool(ctx, v));
    JS_FreeValue(ctx, v);
    return rc;
}

// s[a] !== undefined (Phaser's tests before each sub-update). 1, 0, -1.
static int has(JSContext *ctx, JSValueConst s, int a) {
    JSValue v = dget(ctx, s, a);
    if (JS_IsException(v)) return -1;
    bool u = JS_IsUndefined(v);
    JS_FreeValue(ctx, v);
    return !u;
}

// updateVAO(state, force): state.vao against cur.vao.
static int upd_vao(JSContext *ctx, JSValueConst s, JSValueConst cur, bool force, JSValueConst gl) {
    JSValue v;
    int d = step_scalar(ctx, s, cur, D_vao, force, &v);
    int rc = d < 0 ? -1 : 0;
    if (d > 0) {
        JSValue arg = JS_ToBool(ctx, v) ? dget(ctx, v, D_vertexArrayObject) : JS_NULL;
        rc = JS_IsException(arg) ? -1 : glc(ctx, gl, D_bindVertexArray, 1, &arg);
        JS_FreeValue(ctx, arg);
    }
    JS_FreeValue(ctx, v);
    return rc;
}

// updateBindingsActiveTexture with the unit as a number (bindings: s's, cur: the wrapper's).
static int upd_active(JSContext *ctx, JSValueConst sb, JSValueConst cb, bool force, JSValueConst gl) {
    JSValue v;
    int d = step_scalar(ctx, sb, cb, D_activeTexture, force, &v);
    int rc = d < 0 ? -1 : 0;
    if (d > 0) {
        double u;
        rc = JS_ToFloat64(ctx, &u, v) ? -1 : glc_i(ctx, gl, D_activeTexture, K_TEXTURE0 + u);
    }
    JS_FreeValue(ctx, v);
    return rc;
}

// updateBindingsArrayBuffer / ElementArrayBuffer.
static int upd_buffer(JSContext *ctx, JSValueConst sb, JSValueConst cb, int a, double target, const char *what,
                      bool force, JSValueConst gl) {
    JSValue v = dget(ctx, sb, a);
    if (JS_IsException(v)) return -1;
    int rc = 0;
    if (!JS_IsNull(v)) {
        JSValue t = dget(ctx, v, D_bufferType);
        if (JS_IsException(t)) rc = -1;
        else {
            double tv;
            bool num = is_num(t, &tv);
            if (!num || tv != target) rc = -1, JS_ThrowPlainError(ctx, "Invalid buffer type for %s", what);
        }
        JS_FreeValue(ctx, t);
    }
    if (!rc) {
        int d = diff_set(ctx, cb, a, v);
        if (d < 0) rc = -1;
        else if (d || force) {
            JSValue args[2] = {JS_NewFloat64(ctx, target), JS_ToBool(ctx, v) ? dget(ctx, v, D_webGLBuffer) : JS_NULL};
            rc = JS_IsException(args[1]) ? -1 : glc(ctx, gl, D_bindBuffer, 2, args);
            JS_FreeValue(ctx, args[1]);
        }
    }
    JS_FreeValue(ctx, v);
    return rc;
}

// updateBindingsFramebuffer / Program / Renderbuffer: an object whose field (or itself) is bound.
static int upd_bind_obj(JSContext *ctx, JSValueConst sb, JSValueConst cb, int a, int field, double target,
                        int fn, bool force, JSValueConst gl) {
    JSValue v;
    int d = step_scalar(ctx, sb, cb, a, force, &v);
    int rc = d < 0 ? -1 : 0;
    if (d > 0) {
        JSValue o = !JS_ToBool(ctx, v) ? JS_NULL : field >= 0 ? dget(ctx, v, field) : JS_DupValue(ctx, v);
        if (JS_IsException(o)) rc = -1;
        else if (target >= 0) {
            JSValue args[2] = {JS_NewFloat64(ctx, target), o};
            rc = glc(ctx, gl, fn, 2, args);
        } else rc = glc(ctx, gl, fn, 1, &o);
        JS_FreeValue(ctx, o);
    }
    JS_FreeValue(ctx, v);
    return rc;
}

#define TRY(x) do { if ((x) < 0) goto fail; } while (0)

// WebGLGlobalWrapper.update(state, force, vaoLast) of wrapper gw.
static int gw_update(JSContext *ctx, JSValueConst gw, JSValueConst state_in, bool force, bool vao_last) {
    int rc = -1;
    JSValue cur = JS_UNDEFINED, renderer = JS_UNDEFINED, gl = JS_UNDEFINED, s = JS_UNDEFINED;
    JSValue sub = JS_UNDEFINED, csub = JS_UNDEFINED;
    cur = dget(ctx, gw, D_state);
    if (JS_IsException(cur)) goto fail;
    if (JS_IsUndefined(state_in)) {
        if (!force) { rc = 0; goto fail; }
        s = JS_DupValue(ctx, cur);
    } else s = JS_DupValue(ctx, state_in);
    renderer = dget(ctx, gw, D_renderer);
    if (JS_IsException(renderer)) goto fail;
    gl = dget(ctx, renderer, D_gl);
    if (JS_IsException(gl)) goto fail;
    int h;
    if (!vao_last) {
        TRY(h = has(ctx, s, D_vao));
        if (h) TRY(upd_vao(ctx, s, cur, force, gl));
    }
    TRY(h = has(ctx, s, D_bindings));
    if (h) {
        sub = dget(ctx, s, D_bindings);
        csub = JS_IsException(sub) ? JS_EXCEPTION : dget(ctx, cur, D_bindings);
        if (JS_IsException(sub) || JS_IsException(csub)) goto fail;
        TRY(h = has(ctx, sub, D_activeTexture));
        if (h) TRY(upd_active(ctx, sub, csub, force, gl));
        TRY(h = has(ctx, sub, D_arrayBuffer));
        if (h) TRY(upd_buffer(ctx, sub, csub, D_arrayBuffer, K_ARRAY_BUFFER, "ARRAY_BUFFER", force, gl));
        TRY(h = has(ctx, sub, D_elementArrayBuffer));
        if (h) TRY(upd_buffer(ctx, sub, csub, D_elementArrayBuffer, K_ELEMENT_ARRAY_BUFFER, "ELEMENT_ARRAY_BUFFER", force, gl));
        TRY(h = has(ctx, sub, D_framebuffer));
        if (h) TRY(upd_bind_obj(ctx, sub, csub, D_framebuffer, D_webGLFramebuffer, K_FRAMEBUFFER, D_bindFramebuffer, force, gl));
        TRY(h = has(ctx, sub, D_program));
        if (h) TRY(upd_bind_obj(ctx, sub, csub, D_program, D_webGLProgram, -1, D_useProgram, force, gl));
        TRY(h = has(ctx, sub, D_renderbuffer));
        if (h) TRY(upd_bind_obj(ctx, sub, csub, D_renderbuffer, -1, K_RENDERBUFFER, D_bindRenderbuffer, force, gl));
        JS_FreeValue(ctx, sub), JS_FreeValue(ctx, csub);
        sub = csub = JS_UNDEFINED;
    }
    TRY(h = has(ctx, s, D_blend));
    if (h) {
        sub = dget(ctx, s, D_blend);
        csub = JS_IsException(sub) ? JS_EXCEPTION : dget(ctx, cur, D_blend);
        if (JS_IsException(sub) || JS_IsException(csub)) goto fail;
        TRY(h = has(ctx, sub, D_enabled));
        if (h) TRY(step_cap(ctx, sub, csub, D_enabled, force, gl, K_BLEND));
        TRY(h = has(ctx, sub, D_color));
        if (h) TRY(step_parts(ctx, sub, csub, D_color, force, 4, NULL, gl, D_blendColor));
        TRY(h = has(ctx, sub, D_equation));
        if (h) TRY(step_parts(ctx, sub, csub, D_equation, force, 2, NULL, gl, D_blendEquationSeparate));
        TRY(h = has(ctx, sub, D_func));
        if (h) TRY(step_parts(ctx, sub, csub, D_func, force, 4, NULL, gl, D_blendFuncSeparate));
        JS_FreeValue(ctx, sub), JS_FreeValue(ctx, csub);
        sub = csub = JS_UNDEFINED;
    }
    TRY(h = has(ctx, s, D_colorClearValue));
    if (h) TRY(step_parts(ctx, s, cur, D_colorClearValue, force, 4, NULL, gl, D_clearColor));
    TRY(h = has(ctx, s, D_colorWritemask));
    if (h) TRY(step_parts(ctx, s, cur, D_colorWritemask, force, 4, NULL, gl, D_colorMask));
    static const int caps[2][2] = {{D_cullFace, K_CULL_FACE}, {D_depthTest, K_DEPTH_TEST}};
    for (int k = 0; k < 2; k++) { // !!state.x
        TRY(h = has(ctx, s, caps[k][0]));
        if (!h) continue;
        JSValue v = dget(ctx, s, caps[k][0]);
        if (JS_IsException(v)) goto fail;
        bool on = JS_ToBool(ctx, v);
        JS_FreeValue(ctx, v);
        int d = diff_set(ctx, cur, caps[k][0], JS_NewBool(ctx, on));
        TRY(d);
        if (d || force) TRY(gl_toggle(ctx, gl, caps[k][1], on));
    }
    TRY(h = has(ctx, s, D_scissor));
    if (h) {
        sub = dget(ctx, s, D_scissor);
        csub = JS_IsException(sub) ? JS_EXCEPTION : dget(ctx, cur, D_scissor);
        if (JS_IsException(sub) || JS_IsException(csub)) goto fail;
        TRY(h = has(ctx, sub, D_enable));
        if (h) TRY(step_cap(ctx, sub, csub, D_enable, force, gl, K_SCISSOR_TEST));
        TRY(h = has(ctx, sub, D_box));
        if (h) TRY(step_parts(ctx, sub, csub, D_box, force, 4, NULL, gl, D_scissor));
        JS_FreeValue(ctx, sub), JS_FreeValue(ctx, csub);
        sub = csub = JS_UNDEFINED;
    }
    TRY(h = has(ctx, s, D_stencil));
    if (h) {
        static const int func_f[3] = {D_func, D_ref, D_mask}, op_f[3] = {D_fail, D_zfail, D_zpass};
        sub = dget(ctx, s, D_stencil);
        csub = JS_IsException(sub) ? JS_EXCEPTION : dget(ctx, cur, D_stencil);
        if (JS_IsException(sub) || JS_IsException(csub)) goto fail;
        JSValue v;
        TRY(h = has(ctx, sub, D_clear));
        if (h) {
            int d = step_scalar(ctx, sub, csub, D_clear, force, &v);
            int r = d > 0 ? glc(ctx, gl, D_clearStencil, 1, &v) : d;
            JS_FreeValue(ctx, v);
            TRY(r);
        }
        TRY(h = has(ctx, sub, D_enabled));
        if (h) TRY(step_cap(ctx, sub, csub, D_enabled, force, gl, K_STENCIL_TEST));
        TRY(h = has(ctx, sub, D_func));
        if (h) TRY(step_parts(ctx, sub, csub, D_func, force, 3, func_f, gl, D_stencilFunc));
        TRY(h = has(ctx, sub, D_op));
        if (h) TRY(step_parts(ctx, sub, csub, D_op, force, 3, op_f, gl, D_stencilOp));
        TRY(h = has(ctx, sub, D_writeMask));
        if (h) {
            int d = step_scalar(ctx, sub, csub, D_writeMask, force, &v);
            int r = d > 0 ? glc(ctx, gl, D_stencilMask, 1, &v) : d;
            JS_FreeValue(ctx, v);
            TRY(r);
        }
        JS_FreeValue(ctx, sub), JS_FreeValue(ctx, csub);
        sub = csub = JS_UNDEFINED;
    }
    TRY(h = has(ctx, s, D_texturing));
    if (h) {
        sub = dget(ctx, s, D_texturing);
        csub = JS_IsException(sub) ? JS_EXCEPTION : dget(ctx, cur, D_texturing);
        if (JS_IsException(sub) || JS_IsException(csub)) goto fail;
        static const int tex_f[2][2] = {{D_flipY, K_UNPACK_FLIP_Y_WEBGL}, {D_premultiplyAlpha, K_UNPACK_PREMULTIPLY_ALPHA_WEBGL}};
        for (int k = 0; k < 2; k++) {
            TRY(h = has(ctx, sub, tex_f[k][0]));
            if (!h) continue;
            JSValue v;
            int d = step_scalar(ctx, sub, csub, tex_f[k][0], force, &v);
            int r = d;
            if (d > 0) {
                JSValue args[2] = {JS_NewFloat64(ctx, tex_f[k][1]), v};
                r = glc(ctx, gl, D_pixelStorei, 2, args);
            }
            JS_FreeValue(ctx, v);
            TRY(r);
        }
        JS_FreeValue(ctx, sub), JS_FreeValue(ctx, csub);
        sub = csub = JS_UNDEFINED;
    }
    TRY(h = has(ctx, s, D_viewport));
    if (h) TRY(step_parts(ctx, s, cur, D_viewport, force, 4, NULL, gl, D_viewport));
    if (vao_last) {
        TRY(h = has(ctx, s, D_vao));
        if (h) TRY(upd_vao(ctx, s, cur, force, gl));
    }
    rc = 0;
fail:
    JS_FreeValue(ctx, sub);
    JS_FreeValue(ctx, csub);
    JS_FreeValue(ctx, s);
    JS_FreeValue(ctx, gl);
    JS_FreeValue(ctx, renderer);
    JS_FreeValue(ctx, cur);
    return rc;
}

// WebGLTextureUnitsWrapper.bind(texture, unit, force, false) of wrapper tu (gw: the renderer's
// glWrapper, gl: its context, units: tu.units).
static int tu_bind(JSContext *ctx, JSValueConst gw, JSValueConst gl, JSValueConst units, JSValueConst texture,
                   uint32_t unit, bool force) {
    JSValue u = JS_GetPropertyUint32(ctx, units, unit);
    if (JS_IsException(u)) return -1;
    bool needs = !JS_IsStrictEqual(ctx, u, texture);
    JS_FreeValue(ctx, u);
    if (force || needs) { // updateBindingsActiveTexture({ bindings: { activeTexture: unit } }, force)
        JSValue cur = dget(ctx, gw, D_state);
        JSValue cb = JS_IsException(cur) ? JS_EXCEPTION : dget(ctx, cur, D_bindings);
        JS_FreeValue(ctx, cur);
        if (JS_IsException(cb)) return -1;
        int d = diff_set(ctx, cb, D_activeTexture, JS_NewInt32(ctx, (int32_t)unit));
        JS_FreeValue(ctx, cb);
        if (d < 0 || ((d || force) && glc_i(ctx, gl, D_activeTexture, K_TEXTURE0 + (double)unit))) return -1;
    }
    if (!needs && !force) return 0;
    if (JS_SetPropertyUint32(ctx, units, unit, JS_DupValue(ctx, texture)) < 0) return -1;
    bool t = JS_ToBool(ctx, texture);
    JSValue args[2] = {JS_NewFloat64(ctx, K_TEXTURE_2D), t ? dget(ctx, texture, D_webGLTexture) : JS_NULL};
    int rc = JS_IsException(args[1]) ? -1 : glc(ctx, gl, D_bindTexture, 2, args);
    JS_FreeValue(ctx, args[1]);
    if (rc || !t) return rc;
    JSValue regen = dget(ctx, texture, D_needsMipmapRegeneration);
    if (JS_IsException(regen)) return -1;
    bool r = JS_ToBool(ctx, regen);
    JS_FreeValue(ctx, regen);
    return r ? dcall(ctx, texture, D_generateMipmap) : 0;
}

// unbindTexture(texture): every unit holding it, from the last.
static int tu_unbind(JSContext *ctx, JSValueConst gw, JSValueConst gl, JSValueConst units, JSValueConst texture) {
    JSValue lv = dget(ctx, units, D_length);
    double len;
    if (JS_IsException(lv) || JS_ToFloat64(ctx, &len, lv)) { JS_FreeValue(ctx, lv); return -1; }
    JS_FreeValue(ctx, lv);
    for (int64_t i = (int64_t)len - 1; i >= 0; i--) {
        JSValue u = JS_GetPropertyUint32(ctx, units, (uint32_t)i);
        if (JS_IsException(u)) return -1;
        bool same = JS_IsStrictEqual(ctx, u, texture);
        JS_FreeValue(ctx, u);
        if (same && tu_bind(ctx, gw, gl, units, JS_NULL, (uint32_t)i, true)) return -1;
    }
    return 0;
}

static bool is_fn(JSContext *ctx, JSValueConst o, int a, int f) {
    JSValue v = dget(ctx, o, a);
    bool same = same_fn(v, DFN[f]);
    JS_FreeValue(ctx, v);
    return same;
}

// p4Draw(renderer, drawingContext, textures, program, vao, count, offset, topology) -> true, or
// false without doing anything when one of the functions it mirrors isn't Phaser's (the caller then
// runs Phaser's drawElements).
static JSValue js_p4_draw(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (argc < 8 || !d_ready) return JS_FALSE;
    JSValueConst renderer = argv[0], dctx = argv[1], textures = argv[2], program = argv[3], vao = argv[4];
    JSValue gw = dget(ctx, renderer, D_glWrapper), tu = dget(ctx, renderer, D_glTextureUnits), dr = dget(ctx, dctx, D_renderer);
    JSValue gl = JS_UNDEFINED, units = JS_UNDEFINED, dtex = JS_UNDEFINED, dstate = JS_UNDEFINED;
    JSValue result = JS_EXCEPTION;
    if (JS_IsException(gw) || JS_IsException(tu) || JS_IsException(dr)) goto out;
    if (!same_obj(dr, renderer) || !is_fn(ctx, dctx, D_beginDraw, DF_beginDraw) || !is_fn(ctx, gw, D_update, DF_update) ||
        !is_fn(ctx, tu, D_unbindTexture, DF_unbindTexture) || !is_fn(ctx, tu, D_bindUnits, DF_bindUnits) ||
        !is_fn(ctx, tu, D_bind, DF_tuBind)) {
        st_draws_js++;
        result = JS_FALSE;
        goto out;
    }
    gl = dget(ctx, renderer, D_gl);
    units = JS_IsException(gl) ? JS_EXCEPTION : dget(ctx, tu, D_units);
    if (JS_IsException(units)) goto out;
    // drawingContext.beginDraw()
    dtex = dget(ctx, dctx, D_texture);
    if (JS_IsException(dtex)) goto out;
    if (JS_ToBool(ctx, dtex) && tu_unbind(ctx, gw, gl, units, dtex)) goto out;
    dstate = dget(ctx, dctx, D_state);
    if (JS_IsException(dstate) || gw_update(ctx, gw, dstate, false, false)) goto out;
    // program.bind(): js/fastpath4.js's (glWrapper.updateBindingsProgram(glState), then the requests)
    if (is_fn(ctx, program, D_bind, DF_programBind) && is_fn(ctx, program, D__processUniformRequest, DF_processRequest)) {
        JSValue req = dget(ctx, program, D_uniformRequests);
        if (JS_IsException(req)) goto out;
        {
            int rc = -1;
            JSValue pr = dget(ctx, program, D_renderer), pgw = JS_UNDEFINED, gs = JS_UNDEFINED, gsb = JS_UNDEFINED;
            JSValue cur = JS_UNDEFINED, cb = JS_UNDEFINED, pgl = JS_UNDEFINED, ss = JS_UNDEFINED, k = JS_UNDEFINED;
            if (JS_IsException(pr)) goto prog_out;
            pgw = dget(ctx, pr, D_glWrapper);
            gs = JS_IsException(pgw) ? JS_EXCEPTION : dget(ctx, program, D_glState);
            gsb = JS_IsException(gs) ? JS_EXCEPTION : dget(ctx, gs, D_bindings);
            cur = JS_IsException(gsb) ? JS_EXCEPTION : dget(ctx, pgw, D_state);
            cb = JS_IsException(cur) ? JS_EXCEPTION : dget(ctx, cur, D_bindings);
            pgl = JS_IsException(cb) ? JS_EXCEPTION : dget(ctx, pr, D_gl);
            if (JS_IsException(pgl)) goto prog_out;
            if (upd_bind_obj(ctx, gsb, cb, D_program, D_webGLProgram, -1, D_useProgram, false, pgl)) goto prog_out;
            ss = dget(ctx, pr, D_shaderSetters);
            k = JS_IsException(ss) ? JS_EXCEPTION : dget(ctx, ss, D_constants);
            if (JS_IsException(k)) goto prog_out;
            JSValueConst args[4] = {program, req, pgl, k};
            JSValue r = js_p4_bind_uniforms(ctx, JS_UNDEFINED, 4, args);
            if (JS_IsException(r)) goto prog_out;
            rc = 0;
        prog_out:
            JS_FreeValue(ctx, k), JS_FreeValue(ctx, ss), JS_FreeValue(ctx, pgl);
            JS_FreeValue(ctx, cb), JS_FreeValue(ctx, cur), JS_FreeValue(ctx, gsb), JS_FreeValue(ctx, gs);
            JS_FreeValue(ctx, pgw), JS_FreeValue(ctx, pr), JS_FreeValue(ctx, req);
            if (rc) goto out;
        }
    } else if (dcall(ctx, program, D_bind)) goto out;
    // vao.bind(): glWrapper.updateVAO(glState)
    if (is_fn(ctx, vao, D_bind, DF_vaoBind)) {
        JSValue vr = dget(ctx, vao, D_renderer);
        JSValue vgw = JS_IsException(vr) ? JS_EXCEPTION : dget(ctx, vr, D_glWrapper);
        JSValue vcur = JS_IsException(vgw) ? JS_EXCEPTION : dget(ctx, vgw, D_state);
        JSValue vgl = JS_IsException(vcur) ? JS_EXCEPTION : dget(ctx, vr, D_gl);
        JSValue gs = JS_IsException(vgl) ? JS_EXCEPTION : dget(ctx, vao, D_glState);
        int rc = JS_IsException(gs) ? -1 : upd_vao(ctx, gs, vcur, false, vgl);
        JS_FreeValue(ctx, gs), JS_FreeValue(ctx, vgl), JS_FreeValue(ctx, vcur), JS_FreeValue(ctx, vgw), JS_FreeValue(ctx, vr);
        if (rc) goto out;
    } else if (dcall(ctx, vao, D_bind)) goto out;
    // glTextureUnits.bindUnits(textures)
    {
        JSValue lv = dget(ctx, textures, D_length), mv = dget(ctx, renderer, D_maxTextures);
        double len, max;
        int bad = JS_IsException(lv) || JS_IsException(mv) || JS_ToFloat64(ctx, &len, lv) || JS_ToFloat64(ctx, &max, mv);
        JS_FreeValue(ctx, lv), JS_FreeValue(ctx, mv);
        if (bad) goto out;
        double n = len < max ? len : max;
        for (int64_t i = (int64_t)n - 1; i >= 0; i--) {
            JSValue t = JS_GetPropertyUint32(ctx, textures, (uint32_t)i);
            if (JS_IsException(t)) goto out;
            int rc = JS_IsUndefined(t) ? 0 : tu_bind(ctx, gw, gl, units, t, (uint32_t)i, false);
            JS_FreeValue(ctx, t);
            if (rc) goto out;
        }
    }
    {   // gl.drawElements(topology || gl.TRIANGLE_STRIP, count, gl.UNSIGNED_SHORT, offset)
        JSValue args[4] = {JS_ToBool(ctx, argv[7]) ? JS_DupValue(ctx, argv[7]) : JS_NewInt32(ctx, K_TRIANGLE_STRIP),
                           JS_DupValue(ctx, argv[5]), JS_NewInt32(ctx, K_UNSIGNED_SHORT), JS_DupValue(ctx, argv[6])};
        int rc = glc(ctx, gl, D_drawElements, 4, args);
        free_n(ctx, args, 4);
        if (rc) goto out;
    }
    st_draws_native++;
    result = JS_TRUE;
out:
    JS_FreeValue(ctx, dstate);
    JS_FreeValue(ctx, dtex);
    JS_FreeValue(ctx, units);
    JS_FreeValue(ctx, gl);
    JS_FreeValue(ctx, dr);
    JS_FreeValue(ctx, tu);
    JS_FreeValue(ctx, gw);
    return result;
}

// p4DrawSetup({beginDraw, update, unbindTexture, bindUnits, tuBind, vaoBind, programBind,
// processRequest, mapEach}): Phaser's functions (programBind: js/fastpath4.js's), once.
static JSValue js_p4_draw_setup(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (d_ready) return JS_ThrowTypeError(ctx, "p4DrawSetup: once");
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_ThrowTypeError(ctx, "p4DrawSetup: options");
    for (int i = 0; i < DF_COUNT; i++) {
        DFN[i] = JS_GetPropertyStr(ctx, argv[0], df_names[i]);
        if (!JS_IsFunction(ctx, DFN[i])) {
            for (int k = 0; k <= i; k++) JS_FreeValue(ctx, DFN[k]), DFN[k] = JS_UNDEFINED;
            return JS_ThrowTypeError(ctx, "p4DrawSetup: %s is not a function", df_names[i]);
        }
    }
    for (int i = 0; i < D_COUNT; i++) DA[i] = JS_NewAtom(ctx, d_names[i]);
    d_ready = true;
    return JS_UNDEFINED;
}

// ---------------------------------------------------------------- batch flushes
// BatchHandlerQuad.run and what it calls for each group of quads: the batch entries, the shader's
// texture count (finalizeTextureCount), the program (ProgramManager.getCurrentProgramSuite), the
// uniforms and the vertex upload (WebGLBufferWrapper.update). 29% of a battle frame's JS on the Vita
// (log338, 1.3.2): the game's sprites are a batch each. The steps, their order and the GL calls are
// Phaser's; a function that isn't Phaser's (or one of these) is called as Phaser calls it.
//
// getCurrentProgramSuite: Phaser remembers the last configuration (_lastSuite) and builds a key, a
// string of all the additions' names, for any other. Here the last few are kept, each in an object
// like Phaser's own that becomes _lastSuite when it matches, so Phaser's code finds what it expects.
// They are compared by what the key is made of (names, disable flags, features) and the base shader.

#define BA(X) \
    X(instanceCount) X(onRunBegin) X(onRunEnd) X(pushCurrentBatchEntry) X(programManager) X(bytesPerIndexPerInstance) \
    X(indicesPerInstance) X(manager) X(renderer) X(vertexBufferLayout) X(buffer) X(batchEntries) X(_batchEntryPool) \
    X(renderOptions) X(texRes) X(bytesPerInstance) X(setupUniforms) X(length) X(unit) X(finalizeTextureCount) \
    X(getCurrentProgramSuite) X(program) X(vao) X(setupTextureUniforms) X(texture) X(applyUniforms) X(drawElements) \
    X(count) X(start) X(topology) X(currentBatchEntry) X(batchUnit) X(lighting) X(_textureCountAdditions) \
    X(currentConfig) X(additions) X(tags) X(base) X(features) X(_lastSuite) X(suite) X(key) X(baseName) X(name) \
    X(vertexShader) X(fragmentShader) X(names) X(disabled) X(disable) X(programs) X(_pkrSuites) X(uniforms) \
    X(setUniform) X(_resolution) X(width) X(height) X(setProjectionMatrixFromDrawingContext) X(setProjectionMatrix) \
    X(projectionWidth) X(projectionHeight) X(projectionFlipY) X(projectionMatrix) X(val) X(multiTexturing) \
    X(_textureResolutions) X(uniformRequests) X(set) X(has) X(entries) X(size) X(uResolution) X(uProjectionMatrix) \
    X(update) X(bind) X(bufferType) X(bufferUsage) X(_updateView) X(viewU8) X(byteLength) X(dataBuffer) X(subarray) \
    X(bufferData) X(_gpuByteLength) X(_bindState) X(bindings) X(glWrapper) X(updateBindingsArrayBuffer) X(state) X(gl)
enum {
#define X(n) B_##n,
    BA(X)
#undef X
    B_COUNT
};
static const char *const b_names[B_COUNT] = {
#define X(n) #n,
    BA(X)
#undef X
};
static JSAtom BT[B_COUNT], b_mainres;
// Phaser's functions (js/fastpath4.js "flushes"), and the native ones standing in for them.
#define BF(X) \
    X(run) X(pushCurrentBatchEntry) X(finalizeTextureCount) X(getCurrentProgramSuite) X(setupUniforms) \
    X(setupTextureUniforms) X(setUniform) X(runBegin) X(runEnd) X(applyUniforms) \
    X(applyUniformsFast) X(wpwSetUniform) X(mapSet) X(mapHas) X(drawElementsFast) X(drawElements) X(bufferUpdate) X(bufferBind) \
    X(updateBindingsArrayBuffer) X(setProjFromCtx) X(setProj)
enum {
#define X(n) BF_##n,
    BF(X)
#undef X
    BF_COUNT
};
static const char *const bf_names[BF_COUNT] = {
#define X(n) #n,
    BF(X)
#undef X
};
#define BF_NATIVE 7 // the first 7 have a native version
static JSValue BFN[BF_COUNT], BNF[BF_NATIVE], b_str_texture, b_str_texcount;
static bool b_ready;
static double st_flushes, st_flush_draws, st_suite_last, st_suite_kept, st_suite_js;

static JSValue bget(JSContext *ctx, JSValueConst o, int a) { return JS_GetProperty(ctx, o, BT[a]); }
static int bset(JSContext *ctx, JSValueConst o, int a, JSValue v) { return JS_SetProperty(ctx, o, BT[a], v) < 0 ? -1 : 0; }
static int bnum(JSContext *ctx, JSValueConst o, int a, double *out) {
    JSValue v = bget(ctx, o, a);
    if (JS_IsException(v)) return -1;
    if (is_num(v, out)) return 0;
    int r = JS_ToFloat64(ctx, out, v);
    JS_FreeValue(ctx, v);
    return r ? -1 : 0;
}
static int bbool(JSContext *ctx, JSValueConst o, int a) { // !!o[a], -1
    JSValue v = bget(ctx, o, a);
    if (JS_IsException(v)) return -1;
    int r = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    return r;
}
static int blen(JSContext *ctx, JSValueConst arr, uint32_t *n) {
    double d;
    if (bnum(ctx, arr, B_length, &d)) return -1;
    *n = d > 0 ? (uint32_t)d : 0;
    return 0;
}
static bool b_is(JSContext *ctx, JSValueConst o, int a, JSValueConst f) {
    JSValue v = bget(ctx, o, a);
    if (JS_IsException(v)) { JS_FreeValue(ctx, JS_GetException(ctx)); return false; }
    bool r = same_fn(v, f);
    JS_FreeValue(ctx, v);
    return r;
}
static JSValue bcall(JSContext *ctx, JSValueConst o, int a, int argc, JSValueConst *argv) {
    JSValue f = bget(ctx, o, a);
    if (JS_IsException(f)) return f;
    JSValue r = JS_Call(ctx, f, o, argc, argv);
    JS_FreeValue(ctx, f);
    return r;
}
static int bcall_v(JSContext *ctx, JSValueConst o, int a, int argc, JSValueConst *argv) {
    JSValue r = bcall(ctx, o, a, argc, argv);
    if (JS_IsException(r)) return -1;
    JS_FreeValue(ctx, r);
    return 0;
}
// a === b, at once for the same string (shader sources are kilobytes).
static bool b_eq(JSContext *ctx, JSValueConst a, JSValueConst b) {
    if (JS_VALUE_GET_TAG(a) == JS_VALUE_GET_TAG(b) && (JS_IsString(a) || JS_IsObject(a)) &&
        JS_VALUE_GET_PTR(a) == JS_VALUE_GET_PTR(b)) return true;
    return JS_IsStrictEqual(ctx, a, b);
}

// pm.setUniform(name, value): this.uniforms[name] = value. Takes v.
static int set_uniform(JSContext *ctx, JSValueConst pm, JSAtom name, JSValue v) {
    if (JS_IsException(v)) return -1;
    int rc = -1;
    if (b_is(ctx, pm, B_setUniform, BNF[BF_setUniform])) {
        JSValue u = bget(ctx, pm, B_uniforms);
        if (JS_IsException(u)) { JS_FreeValue(ctx, v); return -1; }
        rc = JS_SetProperty(ctx, u, name, v) < 0 ? -1 : 0;
        JS_FreeValue(ctx, u);
        return rc;
    }
    JSValue args[2] = {JS_AtomToString(ctx, name), v};
    rc = bcall_v(ctx, pm, B_setUniform, 2, args);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, v);
    return rc;
}
static JSValue js_b_set_uniform(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    JSAtom name = JS_ValueToAtom(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (name == JS_ATOM_NULL) return JS_EXCEPTION;
    JSValue u = bget(ctx, this_val, B_uniforms);
    int rc = JS_IsException(u) ? -1 : JS_SetProperty(ctx, u, name, argc > 1 ? JS_DupValue(ctx, argv[1]) : JS_UNDEFINED);
    JS_FreeValue(ctx, u);
    JS_FreeAtom(ctx, name);
    return rc < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

// BatchHandlerQuad.pushCurrentBatchEntry.
static int push_entry(JSContext *ctx, JSValueConst bh) {
    JSValue cur = bget(ctx, bh, B_currentBatchEntry), list = JS_UNDEFINED, texs = JS_UNDEFINED, pool = JS_UNDEFINED, ne = JS_UNDEFINED;
    int rc = -1;
    double cnt, inst;
    uint32_t n;
    if (JS_IsException(cur) || bnum(ctx, cur, B_count, &cnt)) goto out;
    if (cnt < 1) { rc = 0; goto out; }
    list = bget(ctx, bh, B_batchEntries);
    if (JS_IsException(list) || blen(ctx, list, &n) || JS_SetPropertyUint32(ctx, list, n, JS_DupValue(ctx, cur)) < 0) goto out;
    texs = bget(ctx, cur, B_texture);
    if (JS_IsException(texs) || blen(ctx, texs, &n)) goto out;
    for (uint32_t i = 0; i < n; i++) {
        JSValue t = JS_GetPropertyUint32(ctx, texs, i);
        int r = JS_IsException(t) ? -1 : bset(ctx, t, B_batchUnit, JS_NewInt32(ctx, -1));
        JS_FreeValue(ctx, t);
        if (r) goto out;
    }
    pool = bget(ctx, bh, B__batchEntryPool);
    if (JS_IsException(pool) || blen(ctx, pool, &n) || bnum(ctx, bh, B_instanceCount, &inst)) goto out;
    if (n > 0) { // pop
        ne = JS_GetPropertyUint32(ctx, pool, n - 1);
        if (JS_IsException(ne) || bset(ctx, pool, B_length, JS_NewUint32(ctx, n - 1))) goto out;
    } else {
        ne = JS_NewObject(ctx);
        JSValue arr = JS_NewArray(ctx);
        if (JS_IsException(ne) || JS_IsException(arr)) { JS_FreeValue(ctx, arr); goto out; }
        // (in Phaser's order: start, count, unit, texture)
        if (bset(ctx, ne, B_start, JS_NewInt32(ctx, 0)) || bset(ctx, ne, B_count, JS_NewInt32(ctx, 0)) ||
            bset(ctx, ne, B_unit, JS_NewInt32(ctx, 0))) { JS_FreeValue(ctx, arr); goto out; }
        if (bset(ctx, ne, B_texture, arr)) goto out;
    }
    if (bset(ctx, ne, B_start, JS_NewNumber(ctx, inst)) || bset(ctx, ne, B_count, JS_NewInt32(ctx, 0)) ||
        bset(ctx, ne, B_unit, JS_NewInt32(ctx, 0))) goto out;
    rc = bset(ctx, bh, B_currentBatchEntry, JS_DupValue(ctx, ne));
out:
    JS_FreeValue(ctx, ne), JS_FreeValue(ctx, pool), JS_FreeValue(ctx, texs), JS_FreeValue(ctx, list), JS_FreeValue(ctx, cur);
    return rc;
}
static JSValue js_b_push_entry(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc, (void)argv;
    return push_entry(ctx, this_val) ? JS_EXCEPTION : JS_UNDEFINED;
}

// tags.indexOf(want) !== -1 for an array of strings. 0/1, -1.
static int tag_in(JSContext *ctx, JSValueConst tags, JSValueConst want) {
    uint32_t n;
    if (blen(ctx, tags, &n)) return -1;
    for (uint32_t i = 0; i < n; i++) {
        JSValue t = JS_GetPropertyUint32(ctx, tags, i);
        if (JS_IsException(t)) return -1;
        bool e = b_eq(ctx, t, want);
        JS_FreeValue(ctx, t);
        if (e) return 1;
    }
    return 0;
}

// BatchHandlerQuad.finalizeTextureCount(count). A count seen for the first time (its additions are
// made then) runs Phaser's; so does anything unexpected (doing it again from the start is harmless).
static int finalize_count(JSContext *ctx, JSValueConst bh, JSValueConst count) {
    JSValue ro = bget(ctx, bh, B_renderOptions), made = JS_UNDEFINED, pair = JS_UNDEFINED, r = JS_UNDEFINED, i = JS_UNDEFINED;
    JSValue pm = JS_UNDEFINED, cfg = JS_UNDEFINED, adds = JS_UNDEFINED;
    int rc = -1, lit;
    double c = 1;
    if (JS_IsException(ro) || (lit = bbool(ctx, ro, B_lighting)) < 0) goto out;
    if (!lit && !is_num(count, &c)) goto js;
    if (!(c >= 0 && c < 4096 && c == (uint32_t)c)) goto js;
    made = bget(ctx, bh, B__textureCountAdditions);
    pair = JS_IsException(made) ? JS_EXCEPTION : JS_GetPropertyUint32(ctx, made, (uint32_t)c);
    if (JS_IsException(pair)) goto out;
    if (!JS_IsArray(pair)) goto js;
    r = JS_GetPropertyUint32(ctx, pair, 0), i = JS_GetPropertyUint32(ctx, pair, 1);
    pm = bget(ctx, bh, B_programManager);
    cfg = JS_IsException(pm) ? JS_EXCEPTION : bget(ctx, pm, B_currentConfig);
    adds = JS_IsException(cfg) ? JS_EXCEPTION : bget(ctx, cfg, B_additions);
    uint32_t n;
    if (JS_IsException(r) || JS_IsException(i) || JS_IsException(adds) || blen(ctx, adds, &n)) goto out;
    bool o = false, s = false;
    for (uint32_t k = 0; k < n && !(o && s); k++) {
        JSValue l = JS_GetPropertyUint32(ctx, adds, k);
        if (JS_IsException(l)) goto out;
        if (same_obj(l, r)) o = true;
        else if (same_obj(l, i)) s = true;
        else {
            JSValue tags = bget(ctx, l, B_tags);
            if (JS_IsException(tags)) { JS_FreeValue(ctx, l); goto out; }
            if (JS_ToBool(ctx, tags)) {
                if (!JS_IsArray(tags)) { JS_FreeValue(ctx, tags), JS_FreeValue(ctx, l); goto js; }
                int t = o ? 0 : tag_in(ctx, tags, b_str_texture);
                if (t == 1) o = true;
                else if (!t && !s) { t = tag_in(ctx, tags, b_str_texcount); if (t == 1) s = true, t = 2; }
                if (t > 0) t = JS_SetPropertyUint32(ctx, adds, k, JS_DupValue(ctx, t == 1 ? r : i));
                if (t < 0) { JS_FreeValue(ctx, tags), JS_FreeValue(ctx, l); goto out; }
            }
            JS_FreeValue(ctx, tags);
        }
        JS_FreeValue(ctx, l);
    }
    rc = 0;
    goto out;
js:
    {
        JSValue v = JS_Call(ctx, BFN[BF_finalizeTextureCount], bh, 1, &count);
        rc = JS_IsException(v) ? -1 : 0;
        JS_FreeValue(ctx, v);
    }
out:
    JS_FreeValue(ctx, adds), JS_FreeValue(ctx, cfg), JS_FreeValue(ctx, pm), JS_FreeValue(ctx, i), JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, pair), JS_FreeValue(ctx, made), JS_FreeValue(ctx, ro);
    return rc;
}
static JSValue js_b_finalize(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    return finalize_count(ctx, this_val, argc > 0 ? argv[0] : JS_UNDEFINED) ? JS_EXCEPTION : JS_UNDEFINED;
}

// The current configuration of a program manager, read once per lookup.
#define MAX_ADDS 48
typedef struct {
    JSValue base[3];       // name, vertexShader, fragmentShader
    JSValue feats;
    uint32_t n, nf;
    JSValue name[MAX_ADDS];
    bool off[MAX_ADDS];
} suite_cfg;

// Whether snapshot s (Phaser's _lastSuite or one like it) is of configuration c, its program still
// the manager's: *out = the suite. 0/1, -1.
static int suite_match(JSContext *ctx, JSValueConst s, const suite_cfg *c, JSValueConst programs, JSValue *out) {
    static const int base[3] = {B_baseName, B_vertexShader, B_fragmentShader};
    JSValue suite = bget(ctx, s, B_suite), names = JS_UNDEFINED, dis = JS_UNDEFINED, feats = JS_UNDEFINED;
    int rc = JS_IsException(suite) ? -1 : 0;
    uint32_t n;
    if (rc || !JS_IsObject(suite)) goto out;
    for (int k = 0; k < 3; k++) {
        JSValue v = bget(ctx, s, base[k]);
        if (JS_IsException(v)) { rc = -1; goto out; }
        bool e = b_eq(ctx, v, c->base[k]);
        JS_FreeValue(ctx, v);
        if (!e) goto out;
    }
    names = bget(ctx, s, B_names), dis = bget(ctx, s, B_disabled), feats = bget(ctx, s, B_features);
    if (JS_IsException(names) || JS_IsException(dis) || JS_IsException(feats)) { rc = -1; goto out; }
    if (blen(ctx, names, &n)) { rc = -1; goto out; }
    if (n != c->n) goto out;
    // (the last added change most often: from the end)
    for (uint32_t k = n; k-- > 0;) {
        JSValue v = JS_GetPropertyUint32(ctx, dis, k);
        if (JS_IsException(v)) { rc = -1; goto out; }
        bool e = JS_ToBool(ctx, v) == c->off[k];
        JS_FreeValue(ctx, v);
        if (!e) goto out;
        v = JS_GetPropertyUint32(ctx, names, k);
        if (JS_IsException(v)) { rc = -1; goto out; }
        e = b_eq(ctx, v, c->name[k]);
        JS_FreeValue(ctx, v);
        if (!e) goto out;
    }
    if (blen(ctx, feats, &n)) { rc = -1; goto out; }
    if (n != c->nf) goto out;
    for (uint32_t k = 0; k < n; k++) {
        JSValue a = JS_GetPropertyUint32(ctx, feats, k), b = JS_GetPropertyUint32(ctx, c->feats, k);
        bool bad = JS_IsException(a) || JS_IsException(b), e = !bad && b_eq(ctx, a, b);
        JS_FreeValue(ctx, a), JS_FreeValue(ctx, b);
        if (bad) { rc = -1; goto out; }
        if (!e) goto out;
    }
    {   // this.programs[key] === suite
        JSValue key = bget(ctx, s, B_key);
        JSAtom ka = JS_IsException(key) ? JS_ATOM_NULL : JS_ValueToAtom(ctx, key);
        JS_FreeValue(ctx, key);
        if (ka == JS_ATOM_NULL) { rc = -1; goto out; }
        JSValue p = JS_GetProperty(ctx, programs, ka);
        JS_FreeAtom(ctx, ka);
        if (JS_IsException(p)) { rc = -1; goto out; }
        rc = same_obj(p, suite);
        JS_FreeValue(ctx, p);
    }
    if (rc) *out = JS_DupValue(ctx, suite);
out:
    JS_FreeValue(ctx, feats), JS_FreeValue(ctx, dis), JS_FreeValue(ctx, names), JS_FreeValue(ctx, suite);
    return rc;
}

static JSValue new_snapshot(JSContext *ctx) { // as ProgramManager's constructor makes _lastSuite
    static const int strs[4] = {B_key, B_baseName, B_vertexShader, B_fragmentShader};
    static const int arrs[4] = {B_additions, B_names, B_disabled, B_features};
    JSValue s = JS_NewObject(ctx);
    if (JS_IsException(s)) return s;
    int bad = bset(ctx, s, B_suite, JS_NULL);
    for (int k = 0; k < 4; k++) bad |= bset(ctx, s, strs[k], JS_NewString(ctx, ""));
    for (int k = 0; k < 4; k++) bad |= bset(ctx, s, arrs[k], JS_NewArray(ctx));
    if (bad) { JS_FreeValue(ctx, s); return JS_EXCEPTION; }
    return s;
}

#define KEPT_SUITES 8
// ProgramManager.getCurrentProgramSuite().
static JSValue current_suite(JSContext *ctx, JSValueConst pm) {
    static uint32_t turn;
    suite_cfg c;
    c.n = c.nf = 0;
    for (int k = 0; k < 3; k++) c.base[k] = JS_UNDEFINED;
    c.feats = JS_UNDEFINED;
    JSValue cfg = bget(ctx, pm, B_currentConfig), base = JS_UNDEFINED, adds = JS_UNDEFINED, programs = JS_UNDEFINED;
    JSValue last = JS_UNDEFINED, kept = JS_UNDEFINED, res = JS_EXCEPTION;
    uint32_t n = 0, nk = 0;
    if (JS_IsException(cfg)) goto out;
    base = bget(ctx, cfg, B_base), adds = bget(ctx, cfg, B_additions), c.feats = bget(ctx, cfg, B_features);
    programs = bget(ctx, pm, B_programs), last = bget(ctx, pm, B__lastSuite), kept = bget(ctx, pm, B__pkrSuites);
    if (JS_IsException(base) || JS_IsException(adds) || JS_IsException(c.feats) || JS_IsException(programs) ||
        JS_IsException(last) || JS_IsException(kept)) goto out;
    if (blen(ctx, adds, &n) || blen(ctx, c.feats, &c.nf)) goto out;
    if (n > MAX_ADDS || !JS_IsObject(last)) goto js;
    c.base[0] = bget(ctx, base, B_name), c.base[1] = bget(ctx, base, B_vertexShader), c.base[2] = bget(ctx, base, B_fragmentShader);
    if (JS_IsException(c.base[0]) || JS_IsException(c.base[1]) || JS_IsException(c.base[2])) goto out;
    for (; c.n < n; c.n++) {
        JSValue a = JS_GetPropertyUint32(ctx, adds, c.n);
        if (JS_IsException(a)) goto out;
        c.name[c.n] = bget(ctx, a, B_name);
        int off = JS_IsException(c.name[c.n]) ? -1 : bbool(ctx, a, B_disable);
        JS_FreeValue(ctx, a);
        if (off < 0) { JS_FreeValue(ctx, c.name[c.n]); goto out; }
        c.off[c.n] = off;
    }
    int m = suite_match(ctx, last, &c, programs, &res);
    if (m) { st_suite_last += m > 0; goto out; }
    if (!JS_IsArray(kept)) {
        JS_FreeValue(ctx, kept);
        kept = JS_NewArray(ctx);
        if (JS_IsException(kept) || JS_SetPropertyUint32(ctx, kept, 0, JS_DupValue(ctx, last)) < 0 ||
            JS_DefinePropertyValue(ctx, pm, BT[B__pkrSuites], JS_DupValue(ctx, kept), JS_PROP_CONFIGURABLE | JS_PROP_WRITABLE) < 0) goto out;
    }
    if (blen(ctx, kept, &nk)) goto out;
    for (uint32_t k = 0; k < nk; k++) {
        JSValue s = JS_GetPropertyUint32(ctx, kept, k);
        if (JS_IsException(s)) goto out;
        m = same_obj(s, last) ? 0 : suite_match(ctx, s, &c, programs, &res);
        if (m > 0 && bset(ctx, pm, B__lastSuite, JS_DupValue(ctx, s))) JS_FreeValue(ctx, res), res = JS_EXCEPTION, m = -1;
        JS_FreeValue(ctx, s);
        if (m) { st_suite_kept += m > 0; goto out; }
    }
    {   // not seen: Phaser's code fills another snapshot (an unused one is filled as it is)
        int used = bbool(ctx, last, B_suite);
        if (used < 0) goto out;
        if (used) {
            JSValue s = new_snapshot(ctx);
            if (JS_IsException(s)) goto out;
            uint32_t at = nk < KEPT_SUITES ? nk : turn++ % KEPT_SUITES;
            if (JS_SetPropertyUint32(ctx, kept, at, JS_DupValue(ctx, s)) < 0) { JS_FreeValue(ctx, s); goto out; }
            if (bset(ctx, pm, B__lastSuite, s)) goto out;
        }
    }
js:
    st_suite_js++;
    res = JS_Call(ctx, BFN[BF_getCurrentProgramSuite], pm, 0, NULL);
out:
    for (uint32_t k = 0; k < c.n; k++) JS_FreeValue(ctx, c.name[k]);
    for (int k = 0; k < 3; k++) JS_FreeValue(ctx, c.base[k]);
    JS_FreeValue(ctx, kept), JS_FreeValue(ctx, last), JS_FreeValue(ctx, programs), JS_FreeValue(ctx, c.feats);
    JS_FreeValue(ctx, adds), JS_FreeValue(ctx, base), JS_FreeValue(ctx, cfg);
    return res;
}
static JSValue js_b_suite(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)argc, (void)argv;
    return current_suite(ctx, this_val);
}

// BatchHandlerQuad.setupUniforms(drawingContext); with lighting, Phaser's.
static int setup_uniforms(JSContext *ctx, JSValueConst bh, JSValueConst dctx) {
    JSValue ro = bget(ctx, bh, B_renderOptions), pm = JS_UNDEFINED, res = JS_UNDEFINED, r = JS_UNDEFINED, w = JS_UNDEFINED, h = JS_UNDEFINED;
    int rc = -1, lit;
    if (JS_IsException(ro) || (lit = bbool(ctx, ro, B_lighting)) < 0) goto out;
    if (lit) {
        JSValue v = JS_Call(ctx, BFN[BF_setupUniforms], bh, 1, &dctx);
        rc = JS_IsException(v) ? -1 : 0;
        JS_FreeValue(ctx, v);
        goto out;
    }
    pm = bget(ctx, bh, B_programManager), res = bget(ctx, bh, B__resolution), r = bget(ctx, dctx, B_renderer);
    w = bget(ctx, dctx, B_width), h = bget(ctx, dctx, B_height);
    if (JS_IsException(pm) || JS_IsException(res) || JS_IsException(r) || JS_IsException(w) || JS_IsException(h)) goto out;
    if (JS_SetPropertyUint32(ctx, res, 0, JS_DupValue(ctx, w)) < 0 || JS_SetPropertyUint32(ctx, res, 1, JS_DupValue(ctx, h)) < 0) goto out;
    if (set_uniform(ctx, pm, BT[B_uResolution], JS_DupValue(ctx, res))) goto out;
    bool same = b_is(ctx, r, B_setProjectionMatrixFromDrawingContext, BFN[BF_setProjFromCtx]) && b_is(ctx, r, B_setProjectionMatrix, BFN[BF_setProj]);
    if (same) { // the renderer's matrix is already this size's
        JSValue pw = bget(ctx, r, B_projectionWidth), ph = bget(ctx, r, B_projectionHeight), pf = bget(ctx, r, B_projectionFlipY);
        same = JS_IsStrictEqual(ctx, w, pw) && JS_IsStrictEqual(ctx, h, ph) && JS_IsStrictEqual(ctx, JS_FALSE, pf);
        JS_FreeValue(ctx, pw), JS_FreeValue(ctx, ph), JS_FreeValue(ctx, pf);
    }
    if (!same && bcall_v(ctx, r, B_setProjectionMatrixFromDrawingContext, 1, &dctx)) goto out;
    JSValue m = bget(ctx, r, B_projectionMatrix);
    JSValue val = JS_IsException(m) ? JS_EXCEPTION : bget(ctx, m, B_val);
    JS_FreeValue(ctx, m);
    rc = set_uniform(ctx, pm, BT[B_uProjectionMatrix], val);
out:
    JS_FreeValue(ctx, h), JS_FreeValue(ctx, w), JS_FreeValue(ctx, r), JS_FreeValue(ctx, res), JS_FreeValue(ctx, pm), JS_FreeValue(ctx, ro);
    return rc;
}
static JSValue js_b_setup_uniforms(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    return setup_uniforms(ctx, this_val, argc > 0 ? argv[0] : JS_UNDEFINED) ? JS_EXCEPTION : JS_UNDEFINED;
}

// BatchHandlerQuad.setupTextureUniforms(textures).
static int setup_texture_uniforms(JSContext *ctx, JSValueConst bh, JSValueConst texs) {
    JSValue ro = bget(ctx, bh, B_renderOptions), pm = JS_UNDEFINED, sizes = JS_UNDEFINED;
    int rc = -1, mt;
    uint32_t n = 1;
    if (JS_IsException(ro) || (mt = bbool(ctx, ro, B_multiTexturing)) < 0) goto out;
    pm = bget(ctx, bh, B_programManager), sizes = bget(ctx, bh, B__textureResolutions);
    if (JS_IsException(pm) || JS_IsException(sizes) || (mt && blen(ctx, texs, &n))) goto out;
    if (bset(ctx, sizes, B_length, JS_NewUint32(ctx, n * 2))) goto out;
    for (uint32_t i = 0; i < n; i++) {
        JSValue t = JS_GetPropertyUint32(ctx, texs, i);
        if (JS_IsException(t)) goto out;
        JSValue w = bget(ctx, t, B_width), h = JS_IsException(w) ? JS_EXCEPTION : bget(ctx, t, B_height);
        JS_FreeValue(ctx, t);
        if (JS_IsException(h)) { JS_FreeValue(ctx, w); goto out; }
        if (JS_SetPropertyUint32(ctx, sizes, i * 2, w) < 0) { JS_FreeValue(ctx, h); goto out; }
        if (JS_SetPropertyUint32(ctx, sizes, i * 2 + 1, h) < 0) goto out;
    }
    rc = set_uniform(ctx, pm, b_mainres, JS_DupValue(ctx, sizes));
out:
    JS_FreeValue(ctx, sizes), JS_FreeValue(ctx, pm), JS_FreeValue(ctx, ro);
    return rc;
}
static JSValue js_b_setup_texture_uniforms(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    return setup_texture_uniforms(ctx, this_val, argc > 0 ? argv[0] : JS_UNDEFINED) ? JS_EXCEPTION : JS_UNDEFINED;
}

// pm.applyUniforms(program): js/fastpath4.js's when installed, done here.
static int apply_uniforms(JSContext *ctx, JSValueConst pm, JSValueConst program) {
    if (b_is(ctx, pm, B_applyUniforms, BFN[BF_applyUniformsFast]) && b_is(ctx, program, B_setUniform, BFN[BF_wpwSetUniform])) {
        JSValue req = bget(ctx, program, B_uniformRequests);
        if (JS_IsObject(req) && b_is(ctx, req, B_set, BFN[BF_mapSet]) && b_is(ctx, req, B_has, BFN[BF_mapHas])) {
            JSValue args[3] = {bget(ctx, pm, B_uniforms), bget(ctx, req, B_entries), bget(ctx, req, B_size)};
            JSValue n = JS_IsException(args[0]) || JS_IsException(args[1]) || JS_IsException(args[2]) ? JS_EXCEPTION
                        : js_p4_apply_uniforms(ctx, JS_UNDEFINED, 3, args);
            free_n(ctx, args, 3);
            int rc = JS_IsException(n) ? -1 : bset(ctx, req, B_size, n);
            JS_FreeValue(ctx, req);
            return rc;
        }
        JS_FreeValue(ctx, req);
    }
    return bcall_v(ctx, pm, B_applyUniforms, 1, &program);
}

// buffer.update(bytes) for a vertex buffer that isn't static: bind(), then bufferData of the used
// part (the view of it kept while its size stays).
static int buffer_update(JSContext *ctx, JSValueConst buf, double bytes) {
    JSValue r = JS_UNDEFINED, gl = JS_UNDEFINED, gw = JS_UNDEFINED, view = JS_UNDEFINED, usage = JS_UNDEFINED;
    int rc = -1;
    double type, use;
    if (!d_ready || !b_is(ctx, buf, B_update, BFN[BF_bufferUpdate]) || !b_is(ctx, buf, B_bind, BFN[BF_bufferBind])) goto js;
    r = bget(ctx, buf, B_renderer);
    gl = JS_IsException(r) ? JS_EXCEPTION : bget(ctx, r, B_gl), gw = JS_IsException(gl) ? JS_EXCEPTION : bget(ctx, r, B_glWrapper);
    usage = JS_IsException(gw) ? JS_EXCEPTION : bget(ctx, buf, B_bufferUsage);
    if (JS_IsException(usage) || bnum(ctx, buf, B_bufferType, &type)) goto out;
    if (type != K_ARRAY_BUFFER || !is_num(usage, &use) || use == 0x88E4 /* STATIC_DRAW */ ||
        !b_is(ctx, gw, B_updateBindingsArrayBuffer, BFN[BF_updateBindingsArrayBuffer])) goto js;
    {
        JSValue bs = bget(ctx, buf, B__bindState), sb = JS_IsException(bs) ? JS_EXCEPTION : bget(ctx, bs, B_bindings);
        JSValue st = JS_IsException(sb) ? JS_EXCEPTION : bget(ctx, gw, B_state), cb = JS_IsException(st) ? JS_EXCEPTION : bget(ctx, st, B_bindings);
        int e = JS_IsException(cb) ? -1 : upd_buffer(ctx, sb, cb, D_arrayBuffer, K_ARRAY_BUFFER, "ARRAY_BUFFER", false, gl);
        JS_FreeValue(ctx, cb), JS_FreeValue(ctx, st), JS_FreeValue(ctx, sb), JS_FreeValue(ctx, bs);
        if (e) goto out;
    }
    view = bget(ctx, buf, B__updateView);
    if (JS_IsException(view)) goto out;
    bool fits = false;
    if (JS_IsObject(view)) {
        double bl;
        if (bnum(ctx, view, B_byteLength, &bl)) goto out;
        if (bl == bytes) {
            JSValue a = bget(ctx, view, B_buffer), b = bget(ctx, buf, B_dataBuffer);
            fits = same_obj(a, b);
            JS_FreeValue(ctx, a), JS_FreeValue(ctx, b);
        }
    }
    if (!fits) {
        JS_FreeValue(ctx, view);
        JSValue u8 = bget(ctx, buf, B_viewU8), args[2] = {JS_NewInt32(ctx, 0), JS_NewNumber(ctx, bytes)};
        view = JS_IsException(u8) ? JS_EXCEPTION : bcall(ctx, u8, B_subarray, 2, args);
        JS_FreeValue(ctx, u8);
        if (JS_IsException(view) || bset(ctx, buf, B__updateView, JS_DupValue(ctx, view))) goto out;
    }
    {
        JSValue args[3] = {JS_NewInt32(ctx, K_ARRAY_BUFFER), view, usage};
        if (bcall_v(ctx, gl, B_bufferData, 3, args)) goto out;
    }
    rc = bset(ctx, buf, B__gpuByteLength, JS_NewNumber(ctx, bytes));
    goto out;
js:
    {
        JSValue v = JS_NewNumber(ctx, bytes);
        rc = bcall_v(ctx, buf, B_update, 1, &v);
    }
out:
    JS_FreeValue(ctx, usage), JS_FreeValue(ctx, view), JS_FreeValue(ctx, gw), JS_FreeValue(ctx, gl), JS_FreeValue(ctx, r);
    return rc;
}

// o[a](arg), an own native version called directly.
#define STEP(o, a, fast, arg) (b_is(ctx, o, B_##a, BNF[BF_##a]) ? (fast) : bcall_v(ctx, o, B_##a, 1, arg))

// BatchHandlerQuad.run(drawingContext).
static int flush_run(JSContext *ctx, JSValueConst bh, JSValueConst dctx) {
    double inst, bpi, ipi, bytes;
    if (bnum(ctx, bh, B_instanceCount, &inst)) return -1;
    if (inst == 0) return 0;
    if (!b_is(ctx, bh, B_onRunBegin, BFN[BF_runBegin]) && bcall_v(ctx, bh, B_onRunBegin, 1, &dctx)) return -1;
    if (b_is(ctx, bh, B_pushCurrentBatchEntry, BNF[BF_pushCurrentBatchEntry]) ? push_entry(ctx, bh)
                                                                           : bcall_v(ctx, bh, B_pushCurrentBatchEntry, 0, NULL)) return -1;
    int rc = -1;
    JSValue pm = bget(ctx, bh, B_programManager), mgr = bget(ctx, bh, B_manager), list = bget(ctx, bh, B_batchEntries);
    JSValue pool = bget(ctx, bh, B__batchEntryPool), ro = bget(ctx, bh, B_renderOptions), lay = bget(ctx, bh, B_vertexBufferLayout);
    JSValue r = JS_UNDEFINED, buf = JS_UNDEFINED, topo = JS_UNDEFINED, suite = JS_NULL, last = JS_NULL, unit_v = JS_UNDEFINED;
    JSValue m = JS_UNDEFINED, texs = JS_UNDEFINED, prog = JS_UNDEFINED, vao = JS_UNDEFINED;
    if (JS_IsException(pm) || JS_IsException(mgr) || JS_IsException(list) || JS_IsException(pool) || JS_IsException(ro) || JS_IsException(lay)) goto out;
    r = bget(ctx, mgr, B_renderer), buf = bget(ctx, lay, B_buffer);
    int res = bbool(ctx, ro, B_texRes);
    if (JS_IsException(r) || JS_IsException(buf) || res < 0) goto out;
    if (bnum(ctx, bh, B_bytesPerIndexPerInstance, &bpi) || bnum(ctx, bh, B_indicesPerInstance, &ipi) || bnum(ctx, bh, B_bytesPerInstance, &bytes)) goto out;
    if (buffer_update(ctx, buf, inst * bytes)) goto out;
    if (STEP(bh, setupUniforms, setup_uniforms(ctx, bh, dctx), &dctx)) goto out;
    uint32_t n;
    double unit = -1;
    if (blen(ctx, list, &n)) goto out;
    bool own_draw = b_is(ctx, r, B_drawElements, BFN[BF_drawElementsFast]);
    for (uint32_t p = 0; p < n; p++) {
        double mu;
        m = JS_GetPropertyUint32(ctx, list, p);
        if (JS_IsException(m)) goto out;
        texs = bget(ctx, m, B_texture), unit_v = bget(ctx, m, B_unit);
        if (JS_IsException(texs) || JS_IsException(unit_v)) goto out;
        mu = to_num(ctx, unit_v);
        if (mu != unit || !JS_IsObject(suite)) {
            if (STEP(bh, finalizeTextureCount, finalize_count(ctx, bh, unit_v), &unit_v)) goto out;
            JS_FreeValue(ctx, suite);
            suite = b_is(ctx, pm, B_getCurrentProgramSuite, BNF[BF_getCurrentProgramSuite]) ? current_suite(ctx, pm)
                                                                                         : bcall(ctx, pm, B_getCurrentProgramSuite, 0, NULL);
            if (JS_IsException(suite)) goto out;
            unit = mu;
        }
        if (JS_IsObject(suite)) {
            double cnt, start;
            prog = bget(ctx, suite, B_program), vao = bget(ctx, suite, B_vao);
            if (JS_IsException(prog) || JS_IsException(vao)) goto out;
            if (res && STEP(bh, setupTextureUniforms, setup_texture_uniforms(ctx, bh, texs), &texs)) goto out;
            if (res || !same_obj(prog, last)) {
                if (apply_uniforms(ctx, pm, prog)) goto out;
                JS_FreeValue(ctx, last);
                last = JS_DupValue(ctx, prog);
            }
            topo = bget(ctx, bh, B_topology);
            if (JS_IsException(topo) || bnum(ctx, m, B_count, &cnt) || bnum(ctx, m, B_start, &start)) goto out;
            JSValueConst args[8] = {r, dctx, texs, prog, vao, JS_NewNumber(ctx, cnt * ipi), JS_NewNumber(ctx, start * bpi), topo};
            JSValue d = own_draw ? js_p4_draw(ctx, JS_UNDEFINED, 8, args) : JS_FALSE;
            if (JS_IsException(d)) goto out;
            if (!JS_ToBool(ctx, d)) {
                // (not ours, or one of the functions it mirrors isn't Phaser's)
                JSValue v = own_draw ? JS_Call(ctx, BFN[BF_drawElements], r, 7, args + 1) : bcall(ctx, r, B_drawElements, 7, args + 1);
                if (JS_IsException(v)) goto out;
                JS_FreeValue(ctx, v);
            }
            JS_FreeValue(ctx, topo), JS_FreeValue(ctx, vao), JS_FreeValue(ctx, prog);
            topo = vao = prog = JS_UNDEFINED;
            st_flush_draws++;
        }
        uint32_t np;
        if (bset(ctx, texs, B_length, JS_NewInt32(ctx, 0)) || blen(ctx, pool, &np) || JS_SetPropertyUint32(ctx, pool, np, m) < 0) { m = JS_UNDEFINED; goto out; }
        JS_FreeValue(ctx, texs), JS_FreeValue(ctx, unit_v);
        m = texs = unit_v = JS_UNDEFINED;
    }
    if (bset(ctx, bh, B_instanceCount, JS_NewInt32(ctx, 0))) goto out;
    m = bget(ctx, bh, B_currentBatchEntry);
    if (JS_IsException(m) || bset(ctx, m, B_start, JS_NewInt32(ctx, 0)) || bset(ctx, list, B_length, JS_NewInt32(ctx, 0))) goto out;
    if (!b_is(ctx, bh, B_onRunEnd, BFN[BF_runEnd]) && bcall_v(ctx, bh, B_onRunEnd, 1, &dctx)) goto out;
    st_flushes++;
    rc = 0;
out:
    JS_FreeValue(ctx, topo), JS_FreeValue(ctx, vao), JS_FreeValue(ctx, prog), JS_FreeValue(ctx, unit_v), JS_FreeValue(ctx, texs), JS_FreeValue(ctx, m);
    JS_FreeValue(ctx, last), JS_FreeValue(ctx, suite), JS_FreeValue(ctx, buf), JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, lay), JS_FreeValue(ctx, ro), JS_FreeValue(ctx, pool), JS_FreeValue(ctx, list), JS_FreeValue(ctx, mgr), JS_FreeValue(ctx, pm);
    return rc;
}
static JSValue js_b_run(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    return flush_run(ctx, this_val, argc > 0 ? argv[0] : JS_UNDEFINED) ? JS_EXCEPTION : JS_UNDEFINED;
}

// p4FlushSetup({run, ...}): Phaser's functions (bf_names; applyUniformsFast and drawElementsFast are
// js/fastpath4.js's), once. Returns the native versions of the first BF_NATIVE, by the same names.
static JSValue js_p4_flush_setup(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    static JSCFunction *const native[BF_NATIVE] = {js_b_run, js_b_push_entry, js_b_finalize, js_b_suite, js_b_setup_uniforms,
                                                   js_b_setup_texture_uniforms, js_b_set_uniform};
    static const int args[BF_NATIVE] = {1, 0, 1, 0, 1, 1, 2};
    if (b_ready) return JS_ThrowTypeError(ctx, "p4FlushSetup: once");
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_ThrowTypeError(ctx, "p4FlushSetup: options");
    for (int i = 0; i < BF_COUNT; i++) {
        BFN[i] = JS_GetPropertyStr(ctx, argv[0], bf_names[i]);
        if (!JS_IsFunction(ctx, BFN[i])) {
            for (int k = 0; k <= i; k++) JS_FreeValue(ctx, BFN[k]), BFN[k] = JS_UNDEFINED;
            return JS_ThrowTypeError(ctx, "p4FlushSetup: %s is not a function", bf_names[i]);
        }
    }
    for (int i = 0; i < B_COUNT; i++) BT[i] = JS_NewAtom(ctx, b_names[i]);
    b_mainres = JS_NewAtom(ctx, "uMainResolution[0]");
    b_str_texture = JS_NewString(ctx, "TEXTURE"), b_str_texcount = JS_NewString(ctx, "TexCount");
    JSValue out = JS_NewObject(ctx);
    for (int i = 0; i < BF_NATIVE; i++) {
        BNF[i] = JS_NewCFunction(ctx, native[i], bf_names[i], args[i]);
        JS_SetPropertyStr(ctx, out, bf_names[i], JS_DupValue(ctx, BNF[i]));
    }
    b_ready = true;
    return out;
}

static JSValue js_p4_render_stats(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "native", JS_NewFloat64(ctx, st_native));
    JS_SetPropertyStr(ctx, o, "custom", JS_NewFloat64(ctx, st_custom));
    JS_SetPropertyStr(ctx, o, "childFast", JS_NewFloat64(ctx, st_child_fast));
    JS_SetPropertyStr(ctx, o, "nineSlice", JS_NewFloat64(ctx, st_nine));
    JS_SetPropertyStr(ctx, o, "bitmapText", JS_NewFloat64(ctx, st_bt));
    JS_SetPropertyStr(ctx, o, "bitmapChars", JS_NewFloat64(ctx, st_bt_chars));
    JS_SetPropertyStr(ctx, o, "childContainer", JS_NewFloat64(ctx, st_child_ct));
    JS_SetPropertyStr(ctx, o, "childSlow", JS_NewFloat64(ctx, st_child_slow));
    JS_SetPropertyStr(ctx, o, "childSlowSetInC", JS_NewFloat64(ctx, st_child_set));
    JS_SetPropertyStr(ctx, o, "childSlowSubmitted", JS_NewFloat64(ctx, st_child_set_fast));
    JS_SetPropertyStr(ctx, o, "runJS", JS_NewFloat64(ctx, st_run_js));
    JS_SetPropertyStr(ctx, o, "batchCalls", JS_NewFloat64(ctx, st_batch));
    JS_SetPropertyStr(ctx, o, "trimmed", JS_NewFloat64(ctx, st_trim));
    JS_SetPropertyStr(ctx, o, "drawsNative", JS_NewFloat64(ctx, st_draws_native));
    JS_SetPropertyStr(ctx, o, "flushes", JS_NewFloat64(ctx, st_flushes));
    JS_SetPropertyStr(ctx, o, "flushDraws", JS_NewFloat64(ctx, st_flush_draws));
    JS_SetPropertyStr(ctx, o, "suiteLast", JS_NewFloat64(ctx, st_suite_last));
    JS_SetPropertyStr(ctx, o, "suiteKept", JS_NewFloat64(ctx, st_suite_kept));
    JS_SetPropertyStr(ctx, o, "suiteJS", JS_NewFloat64(ctx, st_suite_js));
    JS_SetPropertyStr(ctx, o, "drawsJS", JS_NewFloat64(ctx, st_draws_js));
    return o;
}

static JSValue js_p4_render_enable(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    r_on = r_ready && argc > 0 && JS_ToBool(ctx, argv[0]);
    return JS_NewBool(ctx, r_on);
}

// p4RenderSetup({runJS, setRenderOptions, ..., renderMask, skipCheck}): Phaser's functions (see
// f_names), once. Returns {run, container}: the native SubmitterQuad.prototype.run and
// ContainerWebGLRenderer, both off until p4RenderEnable(true).
static JSValue js_p4_render_setup(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (r_ready) return JS_ThrowTypeError(ctx, "p4RenderSetup: once");
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_ThrowTypeError(ctx, "p4RenderSetup: options");
    for (int i = 0; i < A_COUNT; i++) AT[i] = JS_NewAtom(ctx, a_names[i]);
    for (int i = 0; i < F_COUNT; i++) {
        FN[i] = JS_GetPropertyStr(ctx, argv[0], f_names[i]);
        if (!JS_IsFunction(ctx, FN[i])) {
            for (int k = 0; k <= i; k++) JS_FreeValue(ctx, FN[k]), FN[k] = JS_UNDEFINED;
            return JS_ThrowTypeError(ctx, "p4RenderSetup: %s is not a function", f_names[i]);
        }
    }
    JSValue v = JS_GetPropertyStr(ctx, argv[0], "renderMask");
    render_mask = to_i32(to_num(ctx, v));
    JS_FreeValue(ctx, v);
    v = JS_GetPropertyStr(ctx, argv[0], "skipCheck");
    skip_check = to_i32(to_num(ctx, v));
    JS_FreeValue(ctx, v);
    r_ready = true;
    run_fn = JS_NewCFunction(ctx, js_p4_run, "run", 9);
    JSValue out = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, out, "run", JS_DupValue(ctx, run_fn));
    container_fn = JS_NewCFunction(ctx, js_p4_container, "ContainerWebGLRenderer", 7);
    JS_SetPropertyStr(ctx, out, "container", JS_DupValue(ctx, container_fn));
    nine_fn = JS_NewCFunction(ctx, js_p4_nine, "NineSliceWebGLRenderer", 4);
    JS_SetPropertyStr(ctx, out, "nineSlice", JS_DupValue(ctx, nine_fn));
    batch_fn = JS_NewCFunction(ctx, js_p4_batch, "batch", 24);
    JS_SetPropertyStr(ctx, out, "batch", JS_DupValue(ctx, batch_fn));
    bt_fn = JS_NewCFunction(ctx, js_p4_bitmap_text, "BitmapTextWebGLRenderer", 4);
    JS_SetPropertyStr(ctx, out, "bitmapText", JS_DupValue(ctx, bt_fn));
    nine_ro = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, nine_ro, "multiTexturing", JS_TRUE);
    return out;
}

// p4TrimSetup(trimInfo | null): trimmed quads on (see try_trim) or off.
static JSValue js_p4_trim_setup(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    JS_FreeValue(ctx, trim_fn);
    trim_fn = argc > 0 && JS_IsFunction(ctx, argv[0]) ? JS_DupValue(ctx, argv[0]) : JS_UNDEFINED;
    return JS_NewBool(ctx, JS_IsFunction(ctx, trim_fn));
}

void fastpath4_register(JSContext *ctx, JSValue native) {
    trim_fn = JS_UNDEFINED;
    JS_SetPropertyStr(ctx, native, "p4TrimSetup", JS_NewCFunction(ctx, js_p4_trim_setup, "p4TrimSetup", 1));
    JS_SetPropertyStr(ctx, native, "p4BindUniforms", JS_NewCFunction(ctx, js_p4_bind_uniforms, "p4BindUniforms", 4));
    JS_SetPropertyStr(ctx, native, "p4ApplyUniforms", JS_NewCFunction(ctx, js_p4_apply_uniforms, "p4ApplyUniforms", 3));
    JS_SetPropertyStr(ctx, native, "p4RenderSetup", JS_NewCFunction(ctx, js_p4_render_setup, "p4RenderSetup", 1));
    JS_SetPropertyStr(ctx, native, "p4RenderEnable", JS_NewCFunction(ctx, js_p4_render_enable, "p4RenderEnable", 1));
    JS_SetPropertyStr(ctx, native, "p4DrawSetup", JS_NewCFunction(ctx, js_p4_draw_setup, "p4DrawSetup", 1));
    JS_SetPropertyStr(ctx, native, "p4Draw", JS_NewCFunction(ctx, js_p4_draw, "p4Draw", 8));
    JS_SetPropertyStr(ctx, native, "p4FlushSetup", JS_NewCFunction(ctx, js_p4_flush_setup, "p4FlushSetup", 1));
    JS_SetPropertyStr(ctx, native, "p4RenderStats", JS_NewCFunction(ctx, js_p4_render_stats, "p4RenderStats", 0));
}
