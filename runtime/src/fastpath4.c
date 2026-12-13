// SPDX-License-Identifier: AGPL-3.0-only
// Native fast paths for Phaser 4 (js/fastpath4.js installs them after checking Phaser's code).
// Each mirrors a Phaser 4.2.1 function step for step, so the GL calls and vertex data stay the same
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
// The same with a number read from a typed array as a.
static bool is_different_num(double a, JSValueConst b) {
    double d;
    if (is_num(b, &d)) {
        if (a == d) return false;
        return !(isnan(a) && isnan(d));
    }
    return !(isnan(a) && JS_IsUndefined(b));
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
                if (is_different_num(a, b)) {
                    different = true;
                    if (kind == 1) {
                        double d;
                        if (JS_ToFloat64(ctx, &d, b)) { JS_FreeValue(ctx, b); goto done; }
                        ((float *)p)[i] = (float)d;
                    } else {
                        int32_t k;
                        if (JS_ToInt32(ctx, &k, b)) { JS_FreeValue(ctx, b); goto done; }
                        ((int32_t *)p)[i] = k;
                    }
                }
                JS_FreeValue(ctx, b);
            }
        } else {
            int64_t n64;
            if (JS_GetLength(ctx, uv, &n64)) goto done;
            for (int64_t i = 0; i < n64; i++) {
                JSValue a = JS_GetPropertyInt64(ctx, uv, i), b = JS_GetPropertyInt64(ctx, value, i);
                if (JS_IsException(a) || JS_IsException(b)) { JS_FreeValue(ctx, a); JS_FreeValue(ctx, b); goto done; }
                bool d = is_different(ctx, a, b);
                JS_FreeValue(ctx, a);
                if (d) {
                    different = true;
                    if (JS_SetPropertyInt64(ctx, uv, i, b) < 0) goto done;
                } else JS_FreeValue(ctx, b);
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

// p4BindUniforms(programWrapper, requests, gl, constants): the request loop of
// WebGLProgramWrapper.bind (requests: its uniformRequests Map's entries, processed in for-in order,
// then deleted as Map.clear does; JS sets the Map's size to 0).
static JSValue js_p4_bind_uniforms(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (argc < 4) return JS_ThrowTypeError(ctx, "p4BindUniforms: 4 arguments");
    u_setup(ctx);
    JSValueConst pw = argv[0], req = argv[1], gl = argv[2], constants = argv[3];
    JSValue gu = JS_GetProperty(ctx, pw, UA[U_glUniforms]);
    if (JS_IsException(gu)) return JS_EXCEPTION;
    JSValue glu = JS_GetProperty(ctx, gu, UA[U_entries]);
    JS_FreeValue(ctx, gu);
    if (JS_IsException(glu)) return JS_EXCEPTION;
    JSPropertyEnum *tab;
    uint32_t n;
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, req, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)) { JS_FreeValue(ctx, glu); return JS_EXCEPTION; }
    int rc = 0;
    for (uint32_t i = 0; i < n && !rc; i++) {
        JSValue v = JS_GetProperty(ctx, req, tab[i].atom);
        if (JS_IsException(v)) { rc = -1; break; }
        rc = process_request(ctx, pw, glu, tab[i].atom, v, gl, constants);
        JS_FreeValue(ctx, v);
    }
    for (uint32_t i = 0; i < n && !rc; i++)
        if (JS_DeleteProperty(ctx, req, tab[i].atom, 0) < 0) rc = -1;
    JS_FreePropertyEnum(ctx, tab, n);
    JS_FreeValue(ctx, glu);
    return rc ? JS_EXCEPTION : JS_UNDEFINED;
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
// Phaser 4.2.1's code, step for step: matrices are Float32Arrays (each store rounds to float32, each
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
    X(BatchHandler)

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
    F_imageRender, F_textRender, F_containerJS, F_renderStep, F_protoOk, F_nineJS, F_COUNT
};
static const char *const f_names[F_COUNT] = {
    "runJS", "setRenderOptions", "batch", "updateRenderOptions", "batchTextures", "texRun", "trRun",
    "runBegin", "runEnd", "willRender", "willRound", "getViewMatrix", "addToRenderList", "spriteRender",
    "imageRender", "textRender", "containerJS", "renderStep", "protoOk", "nineJS",
};
static JSValue FN[F_COUNT];
static JSValue run_fn; // the native SubmitterQuad.run
static JSValue container_fn; // the native ContainerWebGLRenderer
static JSValue nine_fn;      // the native NineSliceWebGLRenderer
static JSValue nine_ro;      // its render options ({ multiTexturing: true }, as Phaser's)
static int render_mask = 15, skip_check = -1;
static bool r_ready, r_on;
// What ran (p4RenderStats, for tests and the log): objects submitted in C (with Phaser's batch
// handler / with the game's), container children passed the multipliers, children rendered with
// Phaser's round trip, runs left to Phaser's SubmitterQuad.run.
static double st_native, st_custom, st_child_fast, st_child_ct, st_child_slow, st_run_js, st_nine;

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
    bool native_batch = same_fn(f, FN[F_batch]);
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

// Phaser's NineSliceWebGLRenderer(renderer, src, drawingContext, parentMatrix) when its batch
// handler is Phaser's (BatchHandlerQuad.batch as quad_batch). GetCalcMatrix's matrices are its
// module's own, overwritten at each use: kept here in locals. m: a container's multipliers.
// 1: drawn; 0: another batch handler (the caller runs Phaser's); -1.
static int nine_slice(JSContext *ctx, JSValueConst src, JSValueConst dctx, JSValueConst parent, const mul_t *m) {
    JSValue bh = role_node(ctx, src, AT[A_BatchHandler]);
    if (JS_IsException(bh)) return -1;
    JSValue b = JS_GetProperty(ctx, bh, AT[A_batch]), ur = JS_GetProperty(ctx, bh, AT[A_updateRenderOptions]),
            bt = JS_GetProperty(ctx, bh, AT[A_batchTextures]);
    bool mine = same_fn(b, FN[F_batch]) && same_fn(ur, FN[F_updateRenderOptions]) && same_fn(bt, FN[F_batchTextures]);
    JS_FreeValue(ctx, b);
    JS_FreeValue(ctx, ur);
    JS_FreeValue(ctx, bt);
    if (!mine) { JS_FreeValue(ctx, bh); return 0; }
    int rc = -1;
    JSValue verts = JS_GetProperty(ctx, src, AT[A_vertices]), camera = JS_UNDEFINED, cmat = JS_UNDEFINED;
    JSValue frame = JS_UNDEFINED, source = JS_UNDEFINED, gltex = JS_UNDEFINED;
    double n;
    if (JS_IsException(verts) || gnum(ctx, verts, A_length, &n)) goto out;
    if (n == 0) { rc = 1; goto out; }
    camera = JS_GetProperty(ctx, dctx, AT[A_camera]);
    if (JS_IsException(camera) || add_to_render_list(ctx, camera, src)) goto out;
    double alpha;
    if (gnum(ctx, src, A_alpha, &alpha)) goto out;
    if (m->on) alpha = clamp01(alpha * m->alpha);
    // GetCalcMatrix(src, camera, parentMatrix, !useCanvas).calc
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
    float cm[6], sm[6];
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
    JS_FreeValue(ctx, cmat);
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
// own read the object, and might read its alpha). 1: drawn; 0: not one (the caller does what
// Phaser does); -1.
static int child_fast(JSContext *ctx, JSValueConst child, JSValueConst dctx, JSValueConst camera, JSValueConst tm, const mul_t *m) {
    int ok = proto_fast(ctx, child);
    if (ok != 1) return ok < 0 ? -1 : 0;
    JSValue steps = JS_GetProperty(ctx, child, AT[A__renderSteps]);
    if (JS_IsException(steps)) return -1;
    JSValue step = JS_GetPropertyUint32(ctx, steps, 0);
    JS_FreeValue(ctx, steps);
    if (JS_IsException(step)) return -1;
    bool text = same_fn(step, FN[F_textRender]);
    bool fast = text || same_fn(step, FN[F_spriteRender]) || same_fn(step, FN[F_imageRender]);
    JS_FreeValue(ctx, step);
    if (!fast) return 0;
    JSValue sub = role_node(ctx, child, AT[A_Submitter]);
    if (JS_IsException(sub)) return -1;
    JSValue run = JS_GetProperty(ctx, sub, AT[A_run]), sro = JS_GetProperty(ctx, sub, AT[A_setRenderOptions]);
    bool mine = same_fn(run, run_fn) && same_fn(sro, FN[F_setRenderOptions]);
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
            JSValue chbm = JS_GetProperty(ctx, child, AT[A_blendMode]), curbm = JS_GetProperty(ctx, cur, AT[A_blendMode]);
            bool other = !JS_IsStrictEqual(ctx, chbm, curbm) && !JS_IsStrictEqual(ctx, chbm, JS_NewInt32(ctx, skip_check));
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
        {
            int f = child_fast(ctx, child, cur, camera, tm, &m);
            if (f < 0) goto child_out;
            if (f) { rc = 0; st_child_fast++; goto child_out; }
            f = child_container(ctx, renderer, child, cur, tm, children, i, &m);
            if (f < 0) goto child_out;
            if (f) { rc = 0; st_child_ct++; goto child_out; }
            f = child_nine(ctx, child, cur, tm, &m);
            if (f < 0) goto child_out;
            if (f) { rc = 0; goto child_out; }
        }
        st_child_slow++;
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

static JSValue js_p4_render_stats(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "native", JS_NewFloat64(ctx, st_native));
    JS_SetPropertyStr(ctx, o, "custom", JS_NewFloat64(ctx, st_custom));
    JS_SetPropertyStr(ctx, o, "childFast", JS_NewFloat64(ctx, st_child_fast));
    JS_SetPropertyStr(ctx, o, "nineSlice", JS_NewFloat64(ctx, st_nine));
    JS_SetPropertyStr(ctx, o, "childContainer", JS_NewFloat64(ctx, st_child_ct));
    JS_SetPropertyStr(ctx, o, "childSlow", JS_NewFloat64(ctx, st_child_slow));
    JS_SetPropertyStr(ctx, o, "runJS", JS_NewFloat64(ctx, st_run_js));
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
    nine_ro = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, nine_ro, "multiTexturing", JS_TRUE);
    return out;
}

void fastpath4_register(JSContext *ctx, JSValue native) {
    JS_SetPropertyStr(ctx, native, "p4BindUniforms", JS_NewCFunction(ctx, js_p4_bind_uniforms, "p4BindUniforms", 4));
    JS_SetPropertyStr(ctx, native, "p4ApplyUniforms", JS_NewCFunction(ctx, js_p4_apply_uniforms, "p4ApplyUniforms", 3));
    JS_SetPropertyStr(ctx, native, "p4RenderSetup", JS_NewCFunction(ctx, js_p4_render_setup, "p4RenderSetup", 1));
    JS_SetPropertyStr(ctx, native, "p4RenderEnable", JS_NewCFunction(ctx, js_p4_render_enable, "p4RenderEnable", 1));
    JS_SetPropertyStr(ctx, native, "p4RenderStats", JS_NewCFunction(ctx, js_p4_render_stats, "p4RenderStats", 0));
}
