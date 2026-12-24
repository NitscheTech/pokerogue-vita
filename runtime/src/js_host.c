// SPDX-License-Identifier: AGPL-3.0-only
// QuickJS-ng host: runtime setup, ES module loading over HTTP, and the __native helper object.

#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "host.h"
#include "miniz.h"

static JSRuntime *rt;
static JSContext *g_ctx;

// ---------------------------------------------------------------- URLs

static size_t origin_len(const char *url) {
    const char *p = strstr(url, "://");
    if (!p) return 0;
    p += 3;
    while (*p && *p != '/' && *p != '?' && *p != '#') p++;
    return p - url;
}

// Removes "." and ".." segments from the path part of `url` in place.
static void normalize_path(char *url) {
    size_t o = origin_len(url);
    char *path = url + o;
    char *q = strpbrk(path, "?#");
    char tail[2048] = "";
    if (q) {
        snprintf(tail, sizeof tail, "%s", q);
        *q = 0;
    }
    char out[2048];
    size_t n = 0;
    out[0] = 0;
    char *save, *seg;
    bool trailing = path[0] && path[strlen(path) - 1] == '/';
    for (seg = strtok_r(path, "/", &save); seg; seg = strtok_r(NULL, "/", &save)) {
        if (!strcmp(seg, ".")) continue;
        if (!strcmp(seg, "..")) {
            char *s = strrchr(out, '/');
            n = s ? (size_t)(s - out) : 0;
            out[n] = 0;
            continue;
        }
        n += snprintf(out + n, sizeof out - n, "/%s", seg);
    }
    if (trailing || n == 0) n += snprintf(out + n, sizeof out - n, "/");
    snprintf(path, 2048, "%s%s", out, tail);
}

void url_resolve(const char *base, const char *url, char *out, size_t n) {
    if (strstr(url, "://") || !strncmp(url, "data:", 5) || !strncmp(url, "blob:", 5)) {
        snprintf(out, n, "%s", url);
        return;
    }
    if (!strncmp(url, "//", 2)) {
        const char *colon = strchr(base, ':');
        snprintf(out, n, "%.*s%s", (int)(colon ? colon - base + 1 : 0), base, url);
        return;
    }
    size_t o = origin_len(base);
    if (url[0] == '/') {
        snprintf(out, n, "%.*s%s", (int)o, base, url);
    } else if (url[0] == '?' || url[0] == '#') {
        const char *cut = strpbrk(base + o, url[0] == '?' ? "?#" : "#");
        snprintf(out, n, "%.*s%s", (int)(cut ? cut - base : (long)strlen(base)), base, url);
    } else {
        const char *path_end = strpbrk(base + o, "?#");
        size_t blen = path_end ? (size_t)(path_end - base) : strlen(base);
        const char *slash = NULL;
        for (const char *p = base + o; p < base + blen; p++)
            if (*p == '/') slash = p;
        size_t dir = slash ? (size_t)(slash - base + 1) : blen;
        if (!slash) snprintf(out, n, "%.*s/%s", (int)dir, base, url);
        else snprintf(out, n, "%.*s%s", (int)dir, base, url);
    }
    normalize_path(out);
}

// ---------------------------------------------------------------- exceptions

void host_report_exception(JSContext *ctx) {
    JSValue exc = JS_GetException(ctx);
    const char *msg = JS_ToCString(ctx, exc);
    JSValue stack = JS_IsObject(exc) ? JS_GetPropertyStr(ctx, exc, "stack") : JS_UNDEFINED;
    const char *st = JS_IsUndefined(stack) ? NULL : JS_ToCString(ctx, stack);
    host_log("[js] uncaught: %s\n%s", msg ? msg : "?", st ? st : "");
    JS_FreeCString(ctx, msg);
    JS_FreeCString(ctx, st);
    JS_FreeValue(ctx, stack);
    JS_FreeValue(ctx, exc);
}

static void promise_rejection(JSContext *ctx, JSValueConst promise, JSValueConst reason, bool is_handled,
                              void *opaque) {
    if (is_handled) return;
    const char *msg = JS_ToCString(ctx, reason);
    JSValue stack = JS_IsObject(reason) ? JS_GetPropertyStr(ctx, reason, "stack") : JS_UNDEFINED;
    const char *st = JS_IsUndefined(stack) ? NULL : JS_ToCString(ctx, stack);
    host_log("[js] unhandled rejection: %s\n%s", msg ? msg : "?", st ? st : "");
    JS_FreeCString(ctx, msg);
    JS_FreeCString(ctx, st);
    JS_FreeValue(ctx, stack);
}

void host_run_jobs(JSContext *ctx) {
    JSContext *c;
    int r;
    while ((r = JS_ExecutePendingJob(rt, &c)) != 0) {
        if (r < 0) host_report_exception(c);
    }
}

void host_call_rt(JSContext *ctx, const char *name, int argc, JSValueConst *argv) {
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue rtobj = JS_GetPropertyStr(ctx, global, "__rt");
    JSValue fn = JS_GetPropertyStr(ctx, rtobj, name);
    if (JS_IsFunction(ctx, fn)) {
        JSValue r = JS_Call(ctx, fn, rtobj, argc, argv);
        if (JS_IsException(r)) host_report_exception(ctx);
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, rtobj);
    JS_FreeValue(ctx, global);
}

// ---------------------------------------------------------------- eval

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc(n + 1);
    if (buf && fread(buf, 1, n, f) != (size_t)n) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    if (buf) {
        buf[n] = 0;
        if (len) *len = n;
    }
    return buf;
}

int host_eval_file(JSContext *ctx, const char *path) {
    size_t len;
    char *src = read_file(path, &len);
    if (!src) {
        host_log("cannot read %s", path);
        return -1;
    }
    JSValue v = JS_Eval(ctx, src, len, path, JS_EVAL_TYPE_GLOBAL);
    free(src);
    if (JS_IsException(v)) {
        host_report_exception(ctx);
        return -1;
    }
    JS_FreeValue(ctx, v);
    host_run_jobs(ctx);
    return 0;
}

int host_eval_string(JSContext *ctx, const char *src, const char *name, char **result) {
    JSValue v = JS_Eval(ctx, src, strlen(src), name, JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(v)) {
        host_report_exception(ctx);
        return -1;
    }
    if (result) {
        JSValue json = JS_JSONStringify(ctx, v, JS_UNDEFINED, JS_UNDEFINED);
        const char *s = JS_IsException(json) || JS_IsUndefined(json) ? JS_ToCString(ctx, v) : JS_ToCString(ctx, json);
        *result = strdup(s ? s : "undefined");
        JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, json);
    }
    JS_FreeValue(ctx, v);
    host_run_jobs(ctx);
    return 0;
}

// ---------------------------------------------------------------- modules

static char *module_normalize(JSContext *ctx, const char *base, const char *name, void *opaque) {
    char out[2048];
    if (name[0] == '.' || name[0] == '/' || strstr(name, "://")) url_resolve(base && *base ? base : g_cfg.base_url, name, out, sizeof out);
    else snprintf(out, sizeof out, "%s", name);
    return js_strdup(ctx, out);
}

// ---------------------------------------------------------------- compiled-code cache
// Compiling the game's ~6 MB of JS takes ~25 s on the Vita. The compiled bytecode is kept in
// <data>/bytecode/ (without the functions' source text: with it the files were 21 MB instead of
// 5.6 MB, and reading them from the memory card was most of the 8 s the module graph took).
// The bundler names its chunks by content hash ("assets/name-HASH.js"), so those are keyed by URL
// and, once compiled, never fetched again; other modules are keyed by a hash of URL, source and
// engine version. Entries older than 14 days are deleted at startup (and rewritten when used).
#define BYTECODE_SALT "pkr-bytecode-4" // -3: Phaser's chunk with its source (see bytecode_write_flags); -4: Phaser 4's too
// gamefix.c's rewrites are in the compiled code: a new set of them (or gamefix=0) must not find code
// compiled with another. Bump with every change to its FIXES.
#define GAMEFIX_SALT "gamefix-27-fork2" // the fork has rules of its own: a salt upstream won't use
// .qbc4: each file ends with a checksum of its bytes (BC_MAGIC and their Adler-32). The engine
// trusts compiled code as it reads it, so a file damaged on the memory card could crash every
// start; one that doesn't match is deleted and its module compiled again.
#define BYTECODE_EXT ".qbc4"
#define BC_MAGIC "PKB1"
#define BC_TRAILER 8

// Phaser's chunk keeps its source: js/fastpath.js installs each native fast path only after
// checking Phaser's code (String(fn)), and a function without source prints as "[native code]",
// so from stripped bytecode every check failed and none was installed (0.49-0.54 on the Vita).
// The chunk is recognised by a method only Phaser defines: Phaser 3's createAttribLocation, Phaser 4's
// _processUniformRequest (js/fastpath4.js checks Phaser 4's code the same way).
static bool has_mark(const char *src, size_t len, const char *mark) {
    size_t m = strlen(mark);
    for (size_t i = 0; i + m <= len; i++)
        if (src[i] == mark[0] && !memcmp(src + i, mark, m)) return true;
    return false;
}
int bytecode_write_flags(const char *src, size_t len) {
    bool phaser = has_mark(src, len, "createAttribLocation") || has_mark(src, len, "_processUniformRequest");
    return JS_WRITE_OBJ_BYTECODE | (phaser ? 0 : JS_WRITE_OBJ_STRIP_SOURCE);
}

static uint64_t fnv64(uint64_t h, const void *data, size_t n) {
    const uint8_t *p = data;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

// "https://host/assets/name-AbC123_x.js": the bundler's content hash (8 characters of A-Za-z0-9_-)
// ends the file name.
static bool chunk_url(const char *url) {
    const char *a = strstr(url, "/assets/");
    if (!a || strpbrk(url, "?#")) return false;
    size_t n = strlen(url);
    if (n < 8 + 1 + 1 + 3 || strcmp(url + n - 3, ".js") || url[n - 12] != '-') return false;
    for (const char *p = url + n - 11; p < url + n - 3; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '_' || *p == '-')) return false;
    return !strchr(a + 8, '/');
}
bool module_chunk_url(const char *url) { return chunk_url(url); }

static void bytecode_path(const char *url, const char *src, size_t len, char *out, size_t n) {
    uint64_t h = 14695981039346656037ull;
    const char *v = JS_GetVersion();
    h = fnv64(h, BYTECODE_SALT, strlen(BYTECODE_SALT));
    if (!g_cfg.no_gamefix) h = fnv64(h, GAMEFIX_SALT, strlen(GAMEFIX_SALT));
    h = fnv64(h, v, strlen(v));
    h = fnv64(h, url, strlen(url) + 1);
    if (src) h = fnv64(h, src, len);
    snprintf(out, n, "%s/bytecode/%016llx%s", g_cfg.data_dir, (unsigned long long)h, BYTECODE_EXT);
}

void module_bytecode_path(const char *url, char *out, size_t n) { bytecode_path(url, NULL, 0, out, n); }

static void bytecode_cleanup(void) {
    char dir[600], list[700];
    snprintf(dir, sizeof dir, "%s/bytecode", g_cfg.data_dir);
    DIR *d = opendir(dir);
    if (!d) return;
    // What the last run loaded stays however old it is: a file is only written when it is compiled.
    snprintf(list, sizeof list, "%s/startup.txt", dir);
    size_t ln = 0;
    char *used = read_file(list, &ln);
    time_t now = time(NULL);
    struct dirent *e;
    while ((e = readdir(d))) {
        char path[900];
        char *miss = strstr(e->d_name, ".miss"); // gamefix.c's note beside a file: goes with it
        if (miss) {
            snprintf(path, sizeof path, "%s/%.*s%s", dir, (int)(miss - e->d_name), e->d_name, BYTECODE_EXT);
            struct stat st;
            if (stat(path, &st) != 0) snprintf(path, sizeof path, "%s/%s", dir, e->d_name), remove(path);
            continue;
        }
        bool old_format = strstr(e->d_name, ".qbc") && !strstr(e->d_name, BYTECODE_EXT); // 21 MB with sources
        if (!old_format && !strstr(e->d_name, BYTECODE_EXT)) continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        bool in_use = used && strstr(used, e->d_name);
        if (stat(path, &st) == 0 && (old_format || (!in_use && now - st.st_mtime > 14 * 24 * 3600))) remove(path);
    }
    free(used);
    closedir(d);
}

static void bc_trailer(const void *bc, size_t len, unsigned char *out) {
    uint32_t sum = (uint32_t)mz_adler32(MZ_ADLER32_INIT, bc, len);
    memcpy(out, BC_MAGIC, 4);
    for (int i = 0; i < 4; i++) out[4 + i] = (unsigned char)(sum >> (8 * i));
}

// Reads a compiled module's file (any thread) and checks it; *len is the code's length. A file
// that doesn't match its checksum is deleted.
static char *bytecode_read(const char *path, size_t *len) {
    size_t n = 0;
    char *buf = read_file(path, &n);
    if (!buf) return NULL;
    unsigned char want[BC_TRAILER];
    if (n > BC_TRAILER) bc_trailer(buf, n - BC_TRAILER, want);
    if (n <= BC_TRAILER || memcmp(buf + n - BC_TRAILER, want, BC_TRAILER)) {
        host_log("[module] %s is damaged (%lu bytes, checksum); deleted", path, (unsigned long)n);
        free(buf);
        remove(path);
        return NULL;
    }
    *len = n - BC_TRAILER;
    return buf;
}

// Writes a compiled module (any thread). Returns false if the file couldn't be written.
bool module_bytecode_write(const char *path, const void *bc, size_t blen) {
    char dir[600], tmp[720];
    snprintf(dir, sizeof dir, "%s/bytecode", g_cfg.data_dir);
#ifdef __vita__
    mkdir(dir, 0777);
#else
    mkdir(dir, 0755);
#endif
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    unsigned char trailer[BC_TRAILER];
    bc_trailer(bc, blen, trailer);
    bool ok = f && fwrite(bc, 1, blen, f) == blen && fwrite(trailer, 1, sizeof trailer, f) == sizeof trailer;
    if (f) ok &= fclose(f) == 0;
    if (ok) ok = rename(tmp, path) == 0;
    if (!ok) remove(tmp);
    return ok;
}

static void bytecode_save(JSContext *ctx, JSValueConst fn, const char *path, int flags) {
    size_t blen = 0;
    uint8_t *bc = JS_WriteObject(ctx, &blen, fn, flags);
    if (!bc) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return;
    }
    module_bytecode_write(path, bc, blen);
    js_free(ctx, bc);
}

// ---- compiled modules in memory: read ahead by a thread, or handed over by precompile.c
// The module graph's compiled files are read from the memory card by a thread that starts with the
// app (the main thread spends its first second fetching the page), in the order the last run
// loaded them (<data>/bytecode/startup.txt). module_load takes a file from here when it's there.
enum { BC_QUEUED = 1, BC_READING, BC_READY, BC_TAKEN };
typedef struct {
    char path[700];
    char *buf;
    size_t len;
    int state;
} bc_entry;
#define BC_MAX 48
static bc_entry bc_tab[BC_MAX];
static pthread_mutex_t bc_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t bc_cond = PTHREAD_COND_INITIALIZER;
static char bc_loaded[BC_MAX][700]; // paths in the order this run loaded them, for startup.txt
static int bc_loaded_n;
static bool bc_list_dirty;
static double bc_list_t;

static bc_entry *bc_find(const char *path) {
    for (int i = 0; i < BC_MAX; i++)
        if (bc_tab[i].state && !strcmp(bc_tab[i].path, path)) return &bc_tab[i];
    return NULL;
}

// Hands a compiled module (malloc'd, ownership taken) to the loader without a disk read.
void module_bytecode_put(const char *path, char *buf, size_t len) {
    pthread_mutex_lock(&bc_lock);
    bc_entry *e = bc_find(path);
    if (!e)
        for (int i = 0; i < BC_MAX && !e; i++)
            if (!bc_tab[i].state) e = &bc_tab[i];
    if (e && e->state != BC_READING) {
        free(e->buf);
        snprintf(e->path, sizeof e->path, "%s", path);
        e->buf = buf, e->len = len, e->state = BC_READY;
        buf = NULL;
        pthread_cond_broadcast(&bc_cond);
    }
    pthread_mutex_unlock(&bc_lock);
    free(buf);
}

// The compiled file for `path`: from the table when it's there (waiting for a read in progress),
// else read now. Returns malloc'd bytes or NULL.
static char *bytecode_take(const char *path, size_t *len, bool *from_table) {
    *from_table = false;
    pthread_mutex_lock(&bc_lock);
    bc_entry *e = bc_find(path);
    while (e && e->state == BC_READING) pthread_cond_wait(&bc_cond, &bc_lock);
    char *buf = NULL;
    if (e && e->state == BC_READY) {
        buf = e->buf, *len = e->len;
        e->buf = NULL;
        *from_table = buf != NULL;
    }
    if (e) e->state = BC_TAKEN;
    pthread_mutex_unlock(&bc_lock);
    return buf ? buf : bytecode_read(path, len);
}

static void *bytecode_prefetch_thread(void *arg) {
    (void)arg;
    plat_thread_setup("pkr_prefetch", 2, 0);
    for (int i = 0; i < BC_MAX; i++) {
        pthread_mutex_lock(&bc_lock);
        bc_entry *e = &bc_tab[i];
        if (e->state != BC_QUEUED) {
            pthread_mutex_unlock(&bc_lock);
            continue;
        }
        e->state = BC_READING;
        char path[sizeof e->path];
        memcpy(path, e->path, sizeof path);
        pthread_mutex_unlock(&bc_lock);
        size_t len = 0;
        char *buf = bytecode_read(path, &len);
        pthread_mutex_lock(&bc_lock);
        e->buf = buf, e->len = len;
        e->state = buf ? BC_READY : BC_TAKEN;
        pthread_cond_broadcast(&bc_cond);
        pthread_mutex_unlock(&bc_lock);
    }
    return NULL;
}

static void bytecode_prefetch_start(void) {
    char list[700];
    snprintf(list, sizeof list, "%s/bytecode/startup.txt", g_cfg.data_dir);
    size_t n = 0;
    char *txt = read_file(list, &n);
    if (!txt) return;
    int count = 0;
    char *save = NULL;
    for (char *l = strtok_r(txt, "\r\n", &save); l && count < BC_MAX; l = strtok_r(NULL, "\r\n", &save)) {
        struct stat st;
        if (strstr(l, "..") || strncmp(l, g_cfg.data_dir, strlen(g_cfg.data_dir)) || stat(l, &st) != 0) continue;
        snprintf(bc_tab[count].path, sizeof bc_tab[count].path, "%s", l);
        bc_tab[count++].state = BC_QUEUED;
    }
    free(txt);
    if (!count) return;
    pthread_t t;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 128 * 1024);
    if (pthread_create(&t, &attr, bytecode_prefetch_thread, NULL) == 0) pthread_detach(t);
    else
        for (int i = 0; i < count; i++) bc_tab[i].state = 0;
    pthread_attr_destroy(&attr);
}

static void bytecode_note_loaded(const char *path) {
    pthread_mutex_lock(&bc_lock);
    if (bc_loaded_n < BC_MAX) {
        snprintf(bc_loaded[bc_loaded_n++], sizeof bc_loaded[0], "%s", path);
        bc_list_dirty = true;
        bc_list_t = host_now_ms();
    }
    pthread_mutex_unlock(&bc_lock);
}

// From the main loop: once the modules loaded so far haven't changed for 3 s, remember their order.
void module_list_flush(void) {
    if (!bc_list_dirty || host_now_ms() - bc_list_t < 3000) return;
    bc_list_dirty = false;
    char path[700], tmp[720], text[BC_MAX * 710];
    size_t o = 0;
    pthread_mutex_lock(&bc_lock);
    for (int i = 0; i < bc_loaded_n; i++) o += snprintf(text + o, sizeof text - o, "%s\n", bc_loaded[i]);
    pthread_mutex_unlock(&bc_lock);
    snprintf(path, sizeof path, "%s/bytecode/startup.txt", g_cfg.data_dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    bool ok = fwrite(text, 1, o, f) == o;
    ok &= fclose(f) == 0;
    if (ok) rename(tmp, path);
    else remove(tmp);
}

// ---- the module loader. JS_ReadObject loads a module's imports from inside (nested calls), so the
// time of the callee is subtracted from the caller's in the log.
static double nested_ms;

// Reads the compiled module in `bc` (taken: freed here). False if it's unusable (file removed).
static bool read_compiled(JSContext *ctx, char *bc, size_t blen, const char *bc_path, const char *url, const char *base,
                          JSValue *fn, double *t_load) {
    char msg[600];
    if (blen > 512 * 1024) {
        snprintf(msg, sizeof msg, "PokeRogue\n\nLoading game code\n%s (%lu KB)", base, (unsigned long)(blen / 1024));
        overlay_present(msg);
    }
    double t = host_now_ms();
    *fn = JS_ReadObject(ctx, (const uint8_t *)bc, blen, JS_READ_OBJ_BYTECODE);
    *t_load = host_now_ms() - t;
    free(bc);
    if (!JS_IsException(*fn) && JS_VALUE_GET_TAG(*fn) == JS_TAG_MODULE) return true;
    host_log("[module] cached code for %s unusable; compiling", url);
    if (JS_IsException(*fn)) JS_FreeValue(ctx, JS_GetException(ctx));
    else JS_FreeValue(ctx, *fn);
    *fn = JS_UNDEFINED;
    remove(bc_path);
    return false;
}

static JSModuleDef *module_load(JSContext *ctx, const char *url, void *opaque) {
    double t0 = host_now_ms(), outer_nested = nested_ms;
    nested_ms = 0;
    const char *base = strrchr(url, '/');
    base = base ? base + 1 : url;
    char msg[600], bc_path[700];
    bool by_url = chunk_url(url);
    char *src = NULL, *bc = NULL;
    size_t len = 0, blen = 0;
    long status = 0;
    bool from_table = false, cached = false;
    double t_fetch = 0, t_read = 0, t_load = 0;
    JSValue fn = JS_UNDEFINED;

    // 1. Compiled code. For a chunk it's found by URL, without looking at the source.
    if (by_url) {
        module_bytecode_path(url, bc_path, sizeof bc_path);
        double t = host_now_ms();
        bc = bytecode_take(bc_path, &blen, &from_table);
        t_read = host_now_ms() - t;
        if (bc) cached = read_compiled(ctx, bc, blen, bc_path, url, base, &fn, &t_load);
    }
    // 2. The source (and for other modules, compiled code found by its hash)
    if (!cached) {
        double t = host_now_ms();
        snprintf(msg, sizeof msg, "PokeRogue\n\nDownloading game code\n%s", base);
        overlay_present(msg);
        src = net_get_sync(url, &len, &status);
        t_fetch = host_now_ms() - t;
        if (!src || status != 200) {
            JS_ThrowReferenceError(ctx, "could not load module %s (HTTP %ld)", url, status);
            free(src);
            nested_ms = outer_nested + (host_now_ms() - t0);
            return NULL;
        }
        if (!by_url) {
            bytecode_path(url, src, len, bc_path, sizeof bc_path);
            t = host_now_ms();
            bc = bytecode_take(bc_path, &blen, &from_table);
            t_read = host_now_ms() - t;
            if (bc) cached = read_compiled(ctx, bc, blen, bc_path, url, base, &fn, &t_load);
        }
    }
    // 3. Compile it
    if (!cached) {
        snprintf(msg, sizeof msg, "PokeRogue\n\nPreparing game code\n%s (%lu KB)\n\nThe first start after an update takes a while.", base,
                 (unsigned long)(len / 1024));
        overlay_present(msg);
        double t = host_now_ms();
        size_t flen = 0;
        char *fixed = gamefix_source(url, bc_path, src, len, &flen);
        if (fixed) free(src), src = fixed, len = flen;
        fn = JS_Eval(ctx, src, len, url, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
        // Source that doesn't compile and came from the disk cache: the copy may be damaged, and
        // it would be read again at every start. It is dropped and downloaded once more.
        if (JS_IsException(fn) && net_cache_forget(url)) {
            host_log("[module] %s from the disk cache doesn't compile; downloading it again", url);
            char *again = net_get_sync(url, &len, &status);
            if (again && status == 200) {
                JS_FreeValue(ctx, JS_GetException(ctx));
                free(src);
                src = again;
                if (!by_url) bytecode_path(url, src, len, bc_path, sizeof bc_path);
                if ((fixed = gamefix_source(url, bc_path, src, len, &flen))) free(src), src = fixed, len = flen;
                fn = JS_Eval(ctx, src, len, url, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
            } else {
                free(again);
            }
        }
        t_load = host_now_ms() - t;
        if (!JS_IsException(fn)) bytecode_save(ctx, fn, bc_path, bytecode_write_flags(src, len));
    }
    free(src);
    if (JS_IsException(fn)) {
        nested_ms = outer_nested + (host_now_ms() - t0);
        return NULL;
    }
    bytecode_note_loaded(bc_path);
    gamefix_loaded(url, bc_path);
    JSModuleDef *m = JS_VALUE_GET_PTR(fn);
    JSValue meta = JS_GetImportMeta(ctx, m);
    JS_SetPropertyStr(ctx, meta, "url", JS_NewString(ctx, url));
    JS_FreeValue(ctx, meta);
    double total = host_now_ms() - t0;
    host_log("[module] %s (%lu KB): %s, %.0f ms of its own (fetch %.0f, read %.0f%s, %s %.0f incl. imports)", url,
             (unsigned long)((cached ? blen : len) / 1024), cached ? "compiled code loaded" : "compiled now", total - nested_ms, t_fetch,
             t_read, from_table ? " ahead of time" : "", cached ? "load" : "compile", t_load);
    nested_ms = outer_nested + total;
    if (len > 256 * 1024 || blen > 256 * 1024) mem_breakdown("after compiling");
    JS_FreeValue(ctx, fn);
    return m;
}

// ---------------------------------------------------------------- __native helpers

static JSValue n_log(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *s = argc > 0 ? JS_ToCString(ctx, argv[0]) : NULL;
    host_log("%s", s ? s : "");
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue n_now(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    return JS_NewFloat64(ctx, host_now_ms());
}

// readFile(relPath) -> string | null, relative to the data dir.
static JSValue n_read_file(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *rel = JS_ToCString(ctx, argv[0]);
    if (!rel || strstr(rel, "..")) {
        JS_FreeCString(ctx, rel);
        return JS_NULL;
    }
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", g_cfg.data_dir, rel);
    JS_FreeCString(ctx, rel);
    size_t len;
    char *s = read_file(path, &len);
    if (!s) return JS_NULL;
    JSValue v = JS_NewStringLen(ctx, s, len);
    free(s);
    return v;
}

// rename() that replaces `to` also where the system's can't (then `to` is removed first). Without
// a `from` nothing is touched, and that is checked before rename is called at all: on the Vita
// build, renaming a file that isn't there left `to` deleted (1.1.4's first Vita3K run), which
// here would be the saves' backup.
static bool rename_over(const char *from, const char *to) {
    FILE *f = fopen(from, "rb");
    if (!f) return false;
    fclose(f);
    if (rename(from, to) == 0) return true;
    remove(to);
    return rename(from, to) == 0;
}

// Writes data to `path` through a temp file and a rename, so a crash never leaves half a file.
// keep_bak: the file it replaces stays as <path>.bak (the saves: js/storage.js reads it when the
// file itself is missing or damaged). The file is whole before anything is moved, and at every
// point one of the two is a complete copy.
static bool write_atomic(const char *path, const char *data, size_t len, bool keep_bak) {
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, len, f) == len;
    ok &= fclose(f) == 0;
    if (!ok) {
        remove(tmp);
        return false;
    }
    if (keep_bak) {
        char bak[1100];
        snprintf(bak, sizeof bak, "%s.bak", path);
        rename_over(path, bak);
    }
    return rename_over(tmp, path);
}

// `rel` under the data folder, with its missing parent folders created; false for "..".
static bool data_path(const char *rel, char *path, size_t size) {
    if (!rel || strstr(rel, "..")) return false;
    snprintf(path, size, "%s/%s", g_cfg.data_dir, rel);
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", path);
    for (char *p = dir + strlen(g_cfg.data_dir) + 1; (p = strchr(p, '/')); p++) {
        *p = 0;
        mkdir(dir, 0777);
        *p = '/';
    }
    return true;
}

// The bytes of a string, ArrayBuffer or typed array (*s is set for a string, to free).
static const char *js_bytes(JSContext *ctx, JSValueConst v, size_t *len, const char **s) {
    *s = NULL, *len = 0;
    if (JS_IsString(v)) return *s = JS_ToCStringLen(ctx, len, v);
    const char *bin = (const char *)JS_GetArrayBuffer(ctx, len, v);
    if (bin) return bin;
    JS_FreeValue(ctx, JS_GetException(ctx));
    size_t off, tlen, bpe, total;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, v, &off, &tlen, &bpe);
    if (JS_IsException(ab)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return NULL;
    }
    const char *base = (const char *)JS_GetArrayBuffer(ctx, &total, ab);
    JS_FreeValue(ctx, ab);
    if (base) bin = base + off, *len = tlen;
    return bin;
}

// writeFile(relPath, string | ArrayBuffer | TypedArray, keepBackup = false) -> bool. Written at once,
// atomically; missing folders on the way are created. keepBackup: see write_atomic.
static JSValue n_write_file(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *rel = JS_ToCString(ctx, argv[0]), *s;
    size_t len;
    const char *data = js_bytes(ctx, argv[1], &len, &s);
    char path[1024];
    bool ok = data && data_path(rel, path, sizeof path) && write_atomic(path, data, len, argc > 2 && JS_ToBool(ctx, argv[2]) > 0);
    JS_FreeCString(ctx, rel);
    JS_FreeCString(ctx, s);
    return JS_NewBool(ctx, ok);
}

// renameFile(relFrom, relTo) -> bool: moves a file within the data folder, replacing relTo.
static JSValue n_rename_file(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *from = JS_ToCString(ctx, argv[0]), *to = JS_ToCString(ctx, argv[1]);
    char a[1024], b[1024];
    bool ok = from && to && !strstr(from, "..") && data_path(to, b, sizeof b);
    if (ok) {
        snprintf(a, sizeof a, "%s/%s", g_cfg.data_dir, from);
        ok = rename_over(a, b);
    }
    JS_FreeCString(ctx, from);
    JS_FreeCString(ctx, to);
    return JS_NewBool(ctx, ok);
}

// Files written by a thread of their own (writeFileLater): local storage is saved after each of
// the game's saves, and writing it to the memory card from the game's thread stalled a frame for
// 300 ms (log83). Jobs run in order; a newer one for a file still waiting replaces it.
// host_writes_flush (also at exit, and storage's forced flush before a restart) waits for them.
typedef struct wjob {
    char path[1024];
    char *data;
    size_t len;
    bool keep_bak;
    struct wjob *next;
} wjob;
static pthread_mutex_t wq_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wq_more = PTHREAD_COND_INITIALIZER, wq_done = PTHREAD_COND_INITIALIZER;
static wjob *wq_head;
static bool wq_busy;
static int wq_state; // 0: no thread yet, 1: running, -1: couldn't start (written at once)

static void *writer_thread(void *arg) {
    (void)arg;
    pthread_mutex_lock(&wq_lock);
    for (;;) {
        while (!wq_head) pthread_cond_wait(&wq_more, &wq_lock);
        wjob *j = wq_head;
        wq_head = j->next;
        wq_busy = true;
        pthread_mutex_unlock(&wq_lock);
        double t0 = host_now_ms();
        // A write that fails (memory card busy or full) is tried again a second later, up to 5
        // times, unless a newer copy of the file is waiting (that one replaces it).
        bool ok = false;
        for (int attempt = 0; attempt < 5 && !ok; attempt++) {
            if (attempt) {
                bool newer = false;
                pthread_mutex_lock(&wq_lock);
                for (wjob *w = wq_head; w && !newer; w = w->next) newer = !strcmp(w->path, j->path);
                pthread_mutex_unlock(&wq_lock);
                if (newer) break;
                struct timespec ts = {1, 0};
                nanosleep(&ts, NULL);
            }
            ok = write_atomic(j->path, j->data, j->len, j->keep_bak);
            if (!ok) host_log("[storage] failed to write %s (attempt %d)", j->path, attempt + 1);
        }
        if (ok && host_now_ms() - t0 >= 100) host_log("[storage] %s written in %.0f ms (on its own thread)", j->path, host_now_ms() - t0);
        free(j->data);
        free(j);
        pthread_mutex_lock(&wq_lock);
        wq_busy = false;
        pthread_cond_broadcast(&wq_done);
    }
    return NULL;
}

void host_writes_flush(void) {
    pthread_mutex_lock(&wq_lock);
    while (wq_state == 1 && (wq_head || wq_busy)) pthread_cond_wait(&wq_done, &wq_lock);
    pthread_mutex_unlock(&wq_lock);
}

// writeFileLater(relPath, string | ArrayBuffer | TypedArray, keepBackup = false) -> bool: copies the
// data and writes it on the writer thread (false only if it can't even be queued).
static JSValue n_write_file_later(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *rel = JS_ToCString(ctx, argv[0]), *s;
    size_t len;
    const char *data = js_bytes(ctx, argv[1], &len, &s);
    wjob *j = calloc(1, sizeof *j);
    bool ok = j && data && data_path(rel, j->path, sizeof j->path) && (j->data = malloc(len ? len : 1));
    JS_FreeCString(ctx, rel);
    if (ok) memcpy(j->data, data, len), j->len = len, j->keep_bak = argc > 2 && JS_ToBool(ctx, argv[2]) > 0;
    JS_FreeCString(ctx, s);
    if (!ok) {
        if (j) free(j->data), free(j);
        return JS_FALSE;
    }
    pthread_mutex_lock(&wq_lock);
    if (!wq_state) {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 64 * 1024);
        pthread_t t;
        wq_state = pthread_create(&t, &attr, writer_thread, NULL) == 0 ? 1 : -1;
        if (wq_state == 1) {
            pthread_detach(t);
            atexit(host_writes_flush); // before exit() closes stdio
        }
        pthread_attr_destroy(&attr);
    }
    if (wq_state < 0) {
        pthread_mutex_unlock(&wq_lock);
        ok = write_atomic(j->path, j->data, j->len, j->keep_bak);
        free(j->data), free(j);
        return JS_NewBool(ctx, ok);
    }
    wjob **pp = &wq_head;
    for (; *pp; pp = &(*pp)->next) {
        if (strcmp((*pp)->path, j->path)) continue;
        free((*pp)->data); // still waiting: the newer data replaces it, in its place
        (*pp)->data = j->data, (*pp)->len = j->len;
        free(j);
        j = NULL;
        break;
    }
    if (j) *pp = j;
    pthread_cond_signal(&wq_more);
    pthread_mutex_unlock(&wq_lock);
    return JS_TRUE;
}

// waitWrites(): until writeFileLater's queue is written.
static JSValue n_wait_writes(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    host_writes_flush();
    return JS_UNDEFINED;
}

bool g_pad_read_by_game;

// The same array as the previous call while nothing changed (js/input.js then keeps its pad objects).
static JSValue n_gamepads(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    static plat_gamepad last[4];
    static char last_id[4][128]; // copies: the platform's name strings may go with their pad
    static int last_n = -1;
    static JSValue last_arr; // valid once last_n >= 0
    plat_gamepad pads[4];
    g_pad_read_by_game = true;
    int n = plat_gamepads(pads, 4);
    g_pad_read_by_game = false;
    if (osk_mutes_pad() || link_mutes_pad()) // the built-in keyboard or a shown link has the controls
        for (int i = 0; i < n; i++) memset(pads[i].axes, 0, sizeof pads[i].axes), memset(pads[i].buttons, 0, sizeof pads[i].buttons);
    bool same = n == last_n;
    for (int i = 0; same && i < n; i++)
        same = pads[i].connected == last[i].connected && !memcmp(pads[i].axes, last[i].axes, sizeof pads[i].axes) &&
               !memcmp(pads[i].buttons, last[i].buttons, sizeof pads[i].buttons) &&
               !strcmp(pads[i].id ? pads[i].id : "", last_id[i]);
    if (same) return JS_DupValue(ctx, last_arr);
    JSValue arr = JS_NewArray(ctx);
    for (int i = 0; i < n; i++) {
        JSValue p = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, p, "id", JS_NewString(ctx, pads[i].id ? pads[i].id : "gamepad"));
        JSValue axes = JS_NewArray(ctx), buttons = JS_NewArray(ctx);
        for (int a = 0; a < 4; a++) JS_SetPropertyUint32(ctx, axes, a, JS_NewFloat64(ctx, pads[i].axes[a]));
        for (int b = 0; b < 18; b++) JS_SetPropertyUint32(ctx, buttons, b, JS_NewFloat64(ctx, pads[i].buttons[b]));
        JS_SetPropertyStr(ctx, p, "axes", axes);
        JS_SetPropertyStr(ctx, p, "buttons", buttons);
        JS_SetPropertyUint32(ctx, arr, i, p);
    }
    for (int i = 0; i < n; i++) last[i] = pads[i], snprintf(last_id[i], sizeof last_id[i], "%s", pads[i].id ? pads[i].id : "");
    if (last_n >= 0) JS_FreeValue(ctx, last_arr);
    last_n = n;
    last_arr = JS_DupValue(ctx, arr);
    return arr;
}

static JSValue n_resolve_url(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *base = JS_ToCString(ctx, argv[0]);
    const char *url = JS_ToCString(ctx, argv[1]);
    char out[4096];
    url_resolve(base ? base : "", url ? url : "", out, sizeof out);
    JS_FreeCString(ctx, base);
    JS_FreeCString(ctx, url);
    return JS_NewString(ctx, out);
}

// importModule(url) -> Promise: dynamic import from the bootstrap (a classic script).
static JSValue n_import(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *url = JS_ToCString(ctx, argv[0]);
    if (!url) return JS_EXCEPTION;
    char abs[2048];
    url_resolve(g_cfg.base_url, url, abs, sizeof abs);
    precompile_graph(abs); // after a game update: all cores compile its chunks
    JSValue p = JS_LoadModule(ctx, g_cfg.base_url, url);
    JS_FreeCString(ctx, url);
    return p;
}

// loadScript(name): evaluate one of the runtime's own JS files (from the js dir) as a classic script.
static JSValue n_load_script(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *name = JS_ToCString(ctx, argv[0]);
    if (!name) return JS_EXCEPTION;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", g_cfg.js_dir, name);
    JS_FreeCString(ctx, name);
    size_t len;
    char *src = read_file(path, &len);
    if (!src) return JS_ThrowReferenceError(ctx, "loadScript: cannot read %s", path);
    JSValue v = JS_Eval(ctx, src, len, path, JS_EVAL_TYPE_GLOBAL);
    free(src);
    return v;
}

// gc() -> ms: runs QuickJS's cycle collector now (diagnostics: how long a collection takes).
static JSValue n_gc(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    double t0 = host_now_ms();
    JS_RunGC(JS_GetRuntime(ctx));
    return JS_NewFloat64(ctx, host_now_ms() - t0);
}

// jsMemory() -> [what the last collection left of the JS heap, the fixed heap's size (0: none)], bytes
static JSValue n_js_memory(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    double live, heap;
    host_js_memory(&live, &heap);
    JSValue a = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, a, 0, JS_NewFloat64(ctx, live));
    JS_SetPropertyUint32(ctx, a, 1, JS_NewFloat64(ctx, heap));
    return a;
}

// utf8Decode(ArrayBuffer|TypedArray[, start, end]) -> string
static JSValue n_utf8_decode(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    size_t len = 0;
    uint8_t *p = JS_GetArrayBuffer(ctx, &len, argv[0]);
    if (!p) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        size_t off, tlen, bpe, total;
        JSValue ab = JS_GetTypedArrayBuffer(ctx, argv[0], &off, &tlen, &bpe);
        if (JS_IsException(ab)) return JS_EXCEPTION;
        p = JS_GetArrayBuffer(ctx, &total, ab);
        JS_FreeValue(ctx, ab);
        if (!p) return JS_NewString(ctx, "");
        p += off;
        len = tlen;
    }
    // Skip a UTF-8 BOM, like TextDecoder does.
    if (len >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) {
        p += 3;
        len -= 3;
    }
    return JS_NewStringLen(ctx, (const char *)p, len);
}

// btoa(string) -> string | null (null: a character above U+00FF). The JS versions built the result a
// character at a time; offline saves are base64 of the whole save (megabytes), which took seconds.
static JSValue n_btoa(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t len;
    const char *s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s) return JS_EXCEPTION;
    // UTF-8 back to Latin-1 bytes (in place: never longer).
    uint8_t *b = js_malloc(ctx, len + 1);
    if (!b) {
        JS_FreeCString(ctx, s);
        return JS_EXCEPTION;
    }
    size_t n = 0;
    bool ok = true;
    for (size_t i = 0; i < len; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c < 0x80) b[n++] = c;
        else if ((c & 0xE0) == 0xC0 && c <= 0xC3 && i + 1 < len) b[n++] = (uint8_t)(((c & 3) << 6) | (s[++i] & 0x3F));
        else { ok = false; break; }
    }
    JS_FreeCString(ctx, s);
    if (!ok) {
        js_free(ctx, b);
        return JS_NULL;
    }
    size_t olen = (n + 2) / 3 * 4;
    char *o = js_malloc(ctx, olen + 1);
    if (!o) {
        js_free(ctx, b);
        return JS_EXCEPTION;
    }
    size_t j = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)b[i] << 16 | (i + 1 < n ? (uint32_t)b[i + 1] << 8 : 0) | (i + 2 < n ? b[i + 2] : 0);
        o[j++] = b64[v >> 18 & 63];
        o[j++] = b64[v >> 12 & 63];
        o[j++] = i + 1 < n ? b64[v >> 6 & 63] : '=';
        o[j++] = i + 2 < n ? b64[v & 63] : '=';
    }
    js_free(ctx, b);
    JSValue r = JS_NewStringLen(ctx, o, j);
    js_free(ctx, o);
    return r;
}

// atob(string) -> string | null (null: not base64). The result is a byte string (U+0000..U+00FF).
static JSValue n_atob(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    size_t len;
    const char *s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s) return JS_EXCEPTION;
    // Bytes >= 0x80 take two bytes in UTF-8, so the output is at most 2 * 3/4 of the input.
    char *o = js_malloc(ctx, len * 3 / 2 + 4);
    if (!o) {
        JS_FreeCString(ctx, s);
        return JS_EXCEPTION;
    }
    size_t j = 0, nchars = 0, pad = 0;
    uint32_t acc = 0;
    int bits = 0;
    bool ok = true;
    for (size_t i = 0; i < len && ok; i++) {
        uint8_t c = (uint8_t)s[i];
        int v;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r') continue;
        if (c == '=') { pad++; continue; }
        if (pad) { ok = false; break; } // data after padding
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+') v = 62;
        else if (c == '/') v = 63;
        else { ok = false; break; }
        nchars++;
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            uint8_t byte = (uint8_t)(acc >> bits);
            if (byte < 0x80) o[j++] = (char)byte;
            else {
                o[j++] = (char)(0xC0 | byte >> 6);
                o[j++] = (char)(0x80 | (byte & 0x3F));
            }
        }
    }
    JS_FreeCString(ctx, s);
    if (ok && (nchars % 4 == 1 || pad > 2 || (pad && (nchars + pad) % 4))) ok = false;
    JSValue r = ok ? JS_NewStringLen(ctx, o, j) : JS_NULL;
    js_free(ctx, o);
    return r;
}

// utf8Encode(string) -> ArrayBuffer
static JSValue n_utf8_encode(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    size_t len;
    const char *s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s) return JS_EXCEPTION;
    JSValue ab = JS_NewArrayBufferCopy(ctx, (const uint8_t *)s, len);
    JS_FreeCString(ctx, s);
    return ab;
}

// imeOpen(title, initialText, maxLength, isPassword) -> bool
static JSValue n_ime_open(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *title = JS_ToCString(ctx, argv[0]), *init = JS_ToCString(ctx, argv[1]);
    int32_t max_len = 0;
    JS_ToInt32(ctx, &max_len, argv[2]);
    bool ok = textin_open(title ? title : "", init ? init : "", max_len, JS_ToBool(ctx, argv[3]));
    JS_FreeCString(ctx, title);
    JS_FreeCString(ctx, init);
    return JS_NewBool(ctx, ok);
}

// imePoll() -> undefined while open, {ok: true, text} when confirmed, {ok: false} when cancelled
static JSValue n_ime_poll(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    char text[4096];
    int r = textin_poll(text, sizeof text);
    if (r == 0) return JS_UNDEFINED;
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "ok", JS_NewBool(ctx, r > 0));
    if (r > 0) JS_SetPropertyStr(ctx, o, "text", JS_NewString(ctx, text));
    return o;
}

// setFieldOverlays([{x, y, w, h, pix?: ArrayBuffer, pw, ph}]): text of the game's input fields to
// draw over the game (game canvas coordinates; pix only when the text changed).
static JSValue n_set_field_overlays(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    int64_t n = 0;
    if (JS_GetLength(ctx, argv[0], &n) < 0) return JS_EXCEPTION;
    for (int64_t i = 0; i < n && i < 8; i++) {
        JSValue o = JS_GetPropertyInt64(ctx, argv[0], i);
        double v[4] = {0};
        static const char *names[4] = {"x", "y", "w", "h"};
        for (int k = 0; k < 4; k++) {
            JSValue jv = JS_GetPropertyStr(ctx, o, names[k]);
            JS_ToFloat64(ctx, &v[k], jv);
            JS_FreeValue(ctx, jv);
        }
        JSValue pix = JS_GetPropertyStr(ctx, o, "pix");
        int32_t pw = 0, ph = 0;
        JSValue jw = JS_GetPropertyStr(ctx, o, "pw"), jh = JS_GetPropertyStr(ctx, o, "ph");
        JS_ToInt32(ctx, &pw, jw), JS_ToInt32(ctx, &ph, jh);
        size_t len = 0;
        uint8_t *p = NULL;
        if (!JS_IsUndefined(pix) && !JS_IsNull(pix)) {
            p = JS_GetArrayBuffer(ctx, &len, pix);
            if (!p) JS_FreeValue(ctx, JS_GetException(ctx)); // not an ArrayBuffer
            else if (len < (size_t)pw * ph * 4) p = NULL;
        }
        field_update((int)i, p, pw, ph, (float)v[0], (float)v[1], (float)v[2], (float)v[3]);
        JS_FreeValue(ctx, jw), JS_FreeValue(ctx, jh), JS_FreeValue(ctx, pix), JS_FreeValue(ctx, o);
    }
    fields_set((int)n);
    return JS_UNDEFINED;
}

// gcAtSave(): the game just saved its run (js/storage.js, js/net.js); main.c may collect next frame.
static JSValue n_gc_at_save(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    gc_at_save_request();
    return JS_UNDEFINED;
}

// setTextFieldShown(bool): whether one of the game's text fields (login, registration, rename) is on
// screen; the Vita's rear touchpad is off then (platform_vita.c).
static bool text_field_on;
bool text_field_shown(void) { return text_field_on; }
static JSValue n_set_text_field_shown(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    text_field_on = JS_ToBool(ctx, argv[0]) > 0;
    return JS_UNDEFINED;
}

static JSValue n_clock_offset(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    return JS_NewFloat64(ctx, net_clock_offset_ms());
}

// memoryUsage() -> QuickJS's own accounting, in bytes and counts.
static JSValue n_memory_usage(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    JSMemoryUsage m;
    JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &m);
    JSValue o = JS_NewObject(ctx);
#define M(f) JS_SetPropertyStr(ctx, o, #f, JS_NewFloat64(ctx, (double)m.f))
    M(malloc_size); M(malloc_count); M(memory_used_size); M(atom_count); M(atom_size); M(str_count); M(str_size);
    M(obj_count); M(obj_size); M(prop_count); M(prop_size); M(shape_count); M(shape_size); M(js_func_count);
    M(js_func_size); M(js_func_code_size); M(js_func_pc2line_size); M(array_count); M(fast_array_count);
    M(fast_array_elements); M(binary_object_count); M(binary_object_size);
#undef M
    return o;
}

// showMessage(text | null): full-screen status message (only before the game takes over the screen)
static JSValue n_show_message(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *msg = JS_IsNull(argv[0]) || JS_IsUndefined(argv[0]) ? NULL : JS_ToCString(ctx, argv[0]);
    overlay_set(msg);
    JS_FreeCString(ctx, msg);
    return JS_UNDEFINED;
}

// bootCover(text | null): the loading screen kept up, with this text, while the game starts (main.c)
static JSValue n_boot_cover(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *msg = JS_IsNull(argv[0]) || JS_IsUndefined(argv[0]) ? NULL : JS_ToCString(ctx, argv[0]);
    host_boot_cover(msg);
    JS_FreeCString(ctx, msg);
    return JS_UNDEFINED;
}

// showLink(url, caption): a link the game opens, as a QR code over the game (dialogs.c)
static JSValue n_show_link(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *url = JS_ToCString(ctx, argv[0]);
    const char *cap = argc > 1 ? JS_ToCString(ctx, argv[1]) : NULL;
    if (url) link_show(url, cap ? cap : "");
    JS_FreeCString(ctx, url);
    JS_FreeCString(ctx, cap);
    return JS_UNDEFINED;
}

// gamefixMissed(): gamefix.c's rules that don't fit the files loaded so far (js/compat.js)
static JSValue n_gamefix_missed(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    char *s = gamefix_missed();
    JSValue v = JS_NewString(ctx, s ? s : "");
    free(s);
    return v;
}

// notice(text): a message over the game until a button is pressed (dialogs.c)
static JSValue n_notice(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *t = JS_ToCString(ctx, argv[0]);
    if (t) dialog_notice(t);
    JS_FreeCString(ctx, t);
    return JS_UNDEFINED;
}

// pickFile(title, relDir, extensions): file picker over the game on <data>/relDir (dialogs.c)
static JSValue n_pick_file(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *title = JS_ToCString(ctx, argv[0]), *rel = JS_ToCString(ctx, argv[1]), *ext = JS_ToCString(ctx, argv[2]);
    if (title && rel && ext && !strstr(rel, "..")) {
        char dir[1024];
        snprintf(dir, sizeof dir, "%s/%s", g_cfg.data_dir, rel);
        mkdir(dir, 0777);
        dialog_pick_open(title, dir, ext);
    }
    JS_FreeCString(ctx, title), JS_FreeCString(ctx, rel), JS_FreeCString(ctx, ext);
    return JS_UNDEFINED;
}

// pickPoll() -> undefined (nothing yet) | null (cancelled) | [name, ArrayBuffer]
static JSValue n_pick_poll(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *path;
    int r = dialog_pick_poll(&path);
    if (!r) return JS_UNDEFINED;
    if (r < 0) return JS_NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return JS_NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc(n > 0 ? n : 1);
    bool ok = buf && fread(buf, 1, n, f) == (size_t)n;
    fclose(f);
    JSValue ret = JS_NULL;
    if (ok) {
        ret = JS_NewArray(ctx);
        const char *slash = strrchr(path, '/');
        JS_SetPropertyUint32(ctx, ret, 0, JS_NewString(ctx, slash ? slash + 1 : path));
        JS_SetPropertyUint32(ctx, ret, 1, JS_NewArrayBufferCopy(ctx, buf, n));
    }
    free(buf);
    return ret;
}

// choose(title, options): a choice over the game, options one per line (dialogs.c)
static JSValue n_choose(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *title = JS_ToCString(ctx, argv[0]), *opts = JS_ToCString(ctx, argv[1]);
    if (title && opts) dialog_choice_open(title, opts);
    JS_FreeCString(ctx, title), JS_FreeCString(ctx, opts);
    return JS_UNDEFINED;
}

// choicePoll() -> the option chosen (once), or -1
static JSValue n_choice_poll(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    return JS_NewInt32(ctx, dialog_choice_poll());
}

// setPerfTag(text): what the game is at, for the [perf] lines (main.c)
static JSValue n_set_perf_tag(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *t = JS_ToCString(ctx, argv[0]);
    host_set_perf_tag(t);
    JS_FreeCString(ctx, t);
    return JS_UNDEFINED;
}

// parseRevived(text, reviver, names, suffix, bigintExcept) -> JSON.parse(text, reviver) without the
// root's call, for a reviver that can only change members named in `names` or ending in `suffix` and
// returns every other value unchanged (js/core.js __pkrParseSome, gamefix.c "system save parsed
// with fewer calls"). The standard's walk (members first, in key order; undefined deletes the
// member), with the reviver called only for those members: in a late system save ~1 in 20 of
// ~21,000. With bigintExcept (an array of names), a member ending in `suffix` and not in it gets
// BigInt(value ?? 0) here instead of a call (the reviver's own rule for them, which gamefix.c
// checks by its text); one in bigintExcept keeps its value.
typedef struct {
    JSValueConst reviver;
    JSAtom names[8];
    int n_names;
    const char *suffix;
    size_t suffix_len;
    JSAtom except[8];
    int n_except; // -1: no BigInt rule, suffix members go to the reviver
    JSValue bigint; // the global BigInt, for what isn't a whole number
    JSAtom seen[512]; // per key, what happens to it (keys repeat: ~60 different ones)
    uint8_t runs[512];
} revive_ctx;

enum { REV_NONE, REV_CALL, REV_BIGINT };

static int revive_key(JSContext *ctx, revive_ctx *rc, JSAtom a) {
    unsigned h = (a * 2654435761u) & 511;
    for (unsigned i = 0; i < 512; i++, h = (h + 1) & 511) {
        if (rc->seen[h] == a) return rc->runs[h];
        if (rc->seen[h] == JS_ATOM_NULL) break;
    }
    int r = REV_NONE;
    for (int i = 0; i < rc->n_names && !r; i++)
        if (rc->names[i] == a) r = REV_CALL;
    if (!r) {
        size_t len;
        const char *k = JS_AtomToCStringLen(ctx, &len, a);
        if (k && len >= rc->suffix_len && !memcmp(k + len - rc->suffix_len, rc->suffix, rc->suffix_len)) {
            r = rc->n_except < 0 ? REV_CALL : REV_BIGINT;
            for (int i = 0; i < rc->n_except; i++)
                if (rc->except[i] == a) r = REV_NONE;
        }
        JS_FreeCString(ctx, k);
    }
    if (rc->seen[h] == JS_ATOM_NULL) rc->seen[h] = a, rc->runs[h] = (uint8_t)r; // (a full table only stops caching)
    return r;
}

// BigInt(v ?? 0); v is a JSON value (null, boolean, number, string, object or array)
static JSValue revive_bigint(JSContext *ctx, revive_ctx *rc, JSValueConst v) {
    if (JS_IsNull(v) || JS_IsUndefined(v)) return JS_NewBigInt64(ctx, 0);
    if (JS_IsNumber(v)) {
        double d;
        JS_ToFloat64(ctx, &d, v);
        if (d > -9.2e18 && d < 9.2e18 && d == (double)(int64_t)d) return JS_NewBigInt64(ctx, (int64_t)d); // (NaN fails the range)
    }
    return JS_Call(ctx, rc->bigint, JS_UNDEFINED, 1, &v); // anything else: BigInt's own answer (or error)
}

static int revive_walk(JSContext *ctx, revive_ctx *rc, JSValueConst val, int depth) {
    if (!JS_IsObject(val)) return 0;
    if (depth > 512) {
        JS_ThrowRangeError(ctx, "parseRevived: too deep");
        return -1;
    }
    if (JS_IsArray(val)) { // (index keys never match: the reviver's keys are names)
        int64_t n;
        if (JS_GetLength(ctx, val, &n) < 0) return -1;
        for (int64_t i = 0; i < n; i++) {
            JSValue v = JS_GetPropertyInt64(ctx, val, i);
            int r = JS_IsException(v) ? -1 : revive_walk(ctx, rc, v, depth + 1);
            JS_FreeValue(ctx, v);
            if (r < 0) return -1;
        }
        return 0;
    }
    JSPropertyEnum *tab;
    uint32_t len;
    // (every object walked comes from JSON.parse: all its members are enumerable)
    if (JS_GetOwnPropertyNames(ctx, &tab, &len, val, JS_GPN_STRING_MASK) < 0) return -1;
    int ret = 0;
    for (uint32_t i = 0; i < len && ret == 0; i++) {
        JSAtom a = tab[i].atom;
        JSValue v = JS_GetProperty(ctx, val, a);
        if (JS_IsException(v) || revive_walk(ctx, rc, v, depth + 1) < 0) {
            JS_FreeValue(ctx, v);
            ret = -1;
            break;
        }
        int what = revive_key(ctx, rc, a);
        if (what == REV_NONE) {
            JS_FreeValue(ctx, v);
            continue;
        }
        JSValue r;
        if (what == REV_BIGINT) {
            r = revive_bigint(ctx, rc, v);
        } else {
            JSValue args[2] = {JS_AtomToString(ctx, a), v};
            r = JS_Call(ctx, rc->reviver, val, 2, args);
            JS_FreeValue(ctx, args[0]);
        }
        JS_FreeValue(ctx, v);
        if (JS_IsException(r)) ret = -1;
        else if (JS_IsUndefined(r)) ret = JS_DeleteProperty(ctx, val, a, 0) < 0 ? -1 : 0;
        else ret = JS_DefinePropertyValue(ctx, val, a, r, JS_PROP_C_W_E) < 0 ? -1 : 0;
    }
    JS_FreePropertyEnum(ctx, tab, len);
    return ret;
}

static JSValue n_parse_revived(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 4 || !JS_IsFunction(ctx, argv[1])) return JS_ThrowTypeError(ctx, "parseRevived(text, reviver, names, suffix[, bigintExcept])");
    revive_ctx rc = {.reviver = argv[1], .n_except = -1, .bigint = JS_UNDEFINED};
    int64_t nn = 0, ne = 0;
    bool except = argc > 4 && JS_IsArray(argv[4]);
    if (JS_GetLength(ctx, argv[2], &nn) < 0 || (except && JS_GetLength(ctx, argv[4], &ne) < 0)) return JS_EXCEPTION;
    if (nn > 8 || ne > 8) return JS_ThrowRangeError(ctx, "parseRevived: at most 8 names");
    for (int64_t i = 0; i < nn; i++) {
        JSValue s = JS_GetPropertyInt64(ctx, argv[2], i);
        rc.names[rc.n_names++] = JS_ValueToAtom(ctx, s);
        JS_FreeValue(ctx, s);
    }
    if (except) {
        rc.n_except = 0;
        for (int64_t i = 0; i < ne; i++) {
            JSValue s = JS_GetPropertyInt64(ctx, argv[4], i);
            rc.except[rc.n_except++] = JS_ValueToAtom(ctx, s);
            JS_FreeValue(ctx, s);
        }
        JSValue glob = JS_GetGlobalObject(ctx);
        rc.bigint = JS_GetPropertyStr(ctx, glob, "BigInt");
        JS_FreeValue(ctx, glob);
    }
    JSValue out = JS_EXCEPTION;
    size_t tlen;
    const char *text = JS_ToCStringLen(ctx, &tlen, argv[0]);
    rc.suffix = JS_ToCStringLen(ctx, &rc.suffix_len, argv[3]);
    if (text && rc.suffix) {
        out = JS_ParseJSON(ctx, text, tlen, "<json>");
        if (!JS_IsException(out) && revive_walk(ctx, &rc, out, 0) < 0) {
            JS_FreeValue(ctx, out);
            out = JS_EXCEPTION;
        }
    }
    JS_FreeCString(ctx, text);
    JS_FreeCString(ctx, rc.suffix);
    for (int i = 0; i < rc.n_names; i++) JS_FreeAtom(ctx, rc.names[i]);
    for (int i = 0; i < rc.n_except; i++) JS_FreeAtom(ctx, rc.except[i]);
    JS_FreeValue(ctx, rc.bigint);
    return out;
}

// saveJSON(value) -> what JSON.stringify(value, (k, v) => typeof v == "bigint" ? v <= 0x80000000 ?
// Number(v) : v.toString() : v) gives, or undefined for the caller to ask JSON.stringify itself: for
// anything whose text isn't plain here (boxed values, proxies, a negative BigInt, a lone surrogate,
// deep or cyclic data). js/core.js __pkrSaveJSON, gamefix.c "saves written with fewer calls": the
// engine calls a replacer for each of a save's ~23,000 members, ~2,000 of them BigInts.
typedef struct {
    JSContext *ctx;
    char *buf;
    size_t len, cap;
    JSAtom to_json;
    JSClassID object_class;
} save_json;

enum { SJ_ERROR = -2, SJ_BAIL = -1, SJ_NONE = 0, SJ_OK = 1 }; // SJ_NONE: undefined or a function (no text)

static bool sj_room(save_json *w, size_t n) {
    if (w->len + n <= w->cap) return true;
    size_t cap = w->cap ? w->cap : 65536;
    while (cap < w->len + n) cap += cap / 2;
    char *b = realloc(w->buf, cap);
    if (!b) return false;
    w->buf = b, w->cap = cap;
    return true;
}

static int sj_put(save_json *w, const char *s, size_t n) {
    if (!sj_room(w, n)) return SJ_BAIL;
    memcpy(w->buf + w->len, s, n);
    w->len += n;
    return SJ_OK;
}

static int sj_quote(save_json *w, const char *s, size_t n) {
    if (!sj_room(w, n * 6 + 2)) return SJ_BAIL;
    char *o = w->buf + w->len;
    *o++ = '"';
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') *o++ = '\\', *o++ = (char)c;
        else if (c >= 0x20) {
            if (c == 0xED && i + 1 < n && (unsigned char)s[i + 1] >= 0xA0) return SJ_BAIL; // a lone surrogate
            *o++ = (char)c;
        } else {
            static const char esc[32] = {['\b'] = 'b', ['\t'] = 't', ['\n'] = 'n', ['\f'] = 'f', ['\r'] = 'r'};
            *o++ = '\\';
            if (esc[c]) *o++ = esc[c];
            else o += sprintf(o, "u%04x", c);
        }
    }
    *o++ = '"';
    w->len = (size_t)(o - w->buf);
    return SJ_OK;
}

static int sj_quote_value(save_json *w, JSValueConst v) {
    size_t n;
    const char *s = JS_ToCStringLen(w->ctx, &n, v);
    if (!s) return SJ_ERROR;
    int r = sj_quote(w, s, n);
    JS_FreeCString(w->ctx, s);
    return r;
}

// v is owned by the caller; key (an atom, or an array index when key is JS_ATOM_NULL) for toJSON
static int sj_value(save_json *w, JSValueConst v, JSAtom key, int64_t index, int depth) {
    JSContext *ctx = w->ctx;
    if (JS_IsString(v)) return sj_quote_value(w, v);
    if (JS_IsNumber(v)) {
        if (JS_VALUE_GET_TAG(v) == JS_TAG_INT) {
            char t[16];
            return sj_put(w, t, (size_t)sprintf(t, "%d", JS_VALUE_GET_INT(v)));
        }
        double d;
        JS_ToFloat64(ctx, &d, v);
        if (!isfinite(d)) return sj_put(w, "null", 4);
    } else if (JS_IsNull(v)) {
        return sj_put(w, "null", 4);
    } else if (JS_IsBool(v)) {
        return JS_VALUE_GET_BOOL(v) ? sj_put(w, "true", 4) : sj_put(w, "false", 5);
    } else if (JS_IsUndefined(v) || JS_IsSymbol(v)) {
        return SJ_NONE;
    }
    if (!JS_IsObject(v)) { // a number's or a BigInt's digits
        size_t n;
        const char *s = JS_ToCStringLen(ctx, &n, v);
        if (!s) return SJ_ERROR;
        int r;
        if (!JS_IsBigInt(v)) r = sj_put(w, s, n);
        else if (s[0] == '-') r = SJ_BAIL;
        else if (n < 10 || (n == 10 && strcmp(s, "2147483648") <= 0)) r = sj_put(w, s, n);
        else r = sj_quote(w, s, n);
        JS_FreeCString(ctx, s);
        return r;
    }
    if (depth > 64) return SJ_BAIL; // (a cycle ends here too: JSON.stringify throws its error)
    JSValue f = JS_GetProperty(ctx, v, w->to_json);
    if (JS_IsException(f)) return SJ_ERROR;
    if (JS_IsFunction(ctx, f)) {
        JSValue k = key != JS_ATOM_NULL ? JS_AtomToString(ctx, key) : JS_UNDEFINED;
        if (key == JS_ATOM_NULL) {
            char t[24];
            sprintf(t, "%lld", (long long)index);
            k = JS_NewString(ctx, t);
        }
        JSValue r = JS_Call(ctx, f, v, 1, (JSValueConst *)&k);
        JS_FreeValue(ctx, k);
        JS_FreeValue(ctx, f);
        if (JS_IsException(r)) return SJ_ERROR;
        // its answer is written as it is (a toJSON of its own isn't asked)
        JSAtom saved = w->to_json;
        int ret = SJ_BAIL;
        if (!JS_IsObject(r)) {
            ret = sj_value(w, r, key, index, depth + 1);
        } else {
            JSValue again = JS_GetProperty(ctx, r, saved);
            bool plain = JS_IsUndefined(again);
            if (JS_IsException(again)) ret = SJ_ERROR;
            JS_FreeValue(ctx, again);
            if (plain) ret = sj_value(w, r, key, index, depth + 1);
        }
        JS_FreeValue(ctx, r);
        return ret;
    }
    JS_FreeValue(ctx, f);
    if (JS_IsFunction(ctx, v)) return SJ_NONE;
    if (JS_IsArray(v)) {
        int64_t n;
        if (JS_GetLength(ctx, v, &n) < 0) return SJ_ERROR;
        int r = sj_put(w, "[", 1);
        for (int64_t i = 0; i < n && r > 0; i++) {
            if (i && (r = sj_put(w, ",", 1)) < 0) break;
            JSValue e = JS_GetPropertyInt64(ctx, v, i);
            r = JS_IsException(e) ? SJ_ERROR : sj_value(w, e, JS_ATOM_NULL, i, depth + 1);
            JS_FreeValue(ctx, e);
            if (r == SJ_NONE) r = sj_put(w, "null", 4);
        }
        return r < 0 ? r : sj_put(w, "]", 1);
    }
    if (JS_GetClassID(v) != w->object_class) return SJ_BAIL;
    JSPropertyEnum *tab;
    uint32_t n;
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) return SJ_ERROR;
    int r = sj_put(w, "{", 1);
    bool any = false;
    for (uint32_t i = 0; i < n && r > 0; i++) {
        size_t start = w->len, kl;
        JSValue e = JS_GetProperty(ctx, v, tab[i].atom);
        const char *k = JS_IsException(e) ? NULL : JS_AtomToCStringLen(ctx, &kl, tab[i].atom);
        if (!k) r = SJ_ERROR;
        else if ((!any || (r = sj_put(w, ",", 1)) > 0) && (r = sj_quote(w, k, kl)) > 0 && (r = sj_put(w, ":", 1)) > 0)
            r = sj_value(w, e, tab[i].atom, 0, depth + 1);
        JS_FreeCString(ctx, k);
        JS_FreeValue(ctx, e);
        if (r == SJ_NONE) w->len = start, r = SJ_OK; // no text: the member is left out
        else any = true;
    }
    JS_FreePropertyEnum(ctx, tab, n);
    return r < 0 ? r : sj_put(w, "}", 1);
}

static JSValue n_save_json(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc < 1 || !JS_IsObject(argv[0])) return JS_UNDEFINED;
    save_json w = {.ctx = ctx, .to_json = JS_NewAtom(ctx, "toJSON")};
    JSValue plain = JS_NewObject(ctx);
    w.object_class = JS_GetClassID(plain);
    JS_FreeValue(ctx, plain);
    JSAtom root = JS_NewAtom(ctx, "");
    int r = sj_value(&w, argv[0], root, 0, 0);
    JSValue out = r == SJ_OK ? JS_NewStringLen(ctx, w.buf, w.len) : r == SJ_ERROR ? JS_EXCEPTION : JS_UNDEFINED;
    free(w.buf);
    JS_FreeAtom(ctx, root);
    JS_FreeAtom(ctx, w.to_json);
    return out;
}

// relaunch(toStart): location.reload, done by restarting the app after this frame (main.c);
// toStart: to the start screen instead of back into the same game (js/bootstrap.js, no connection)
static JSValue n_relaunch(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    g_relaunch = true;
    g_relaunch_to_start = argc > 0 && JS_ToBool(ctx, argv[0]);
    return JS_UNDEFINED;
}

// randomBytes(n) -> ArrayBuffer of cryptographically secure random bytes
static JSValue n_random_bytes(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    uint32_t n = 0;
    JS_ToUint32(ctx, &n, argv[0]);
    if (n > 65536) return JS_ThrowRangeError(ctx, "randomBytes: at most 65536 bytes");
    uint8_t *buf = malloc(n ? n : 1);
    bool ok = host_random_bytes(buf, n);
    JSValue ab = ok ? JS_NewArrayBufferCopy(ctx, buf, n) : JS_ThrowInternalError(ctx, "no random source");
    free(buf);
    return ab;
}

#ifdef PKR_DEV
// devSendBenchLog(): the benchmark page (bench/) uploads its log (devtools.c).
static JSValue n_dev_send_bench_log(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    dev_send_bench_log();
    return JS_UNDEFINED;
}
#endif

static const JSCFunctionListEntry native_funcs[] = {
    JS_CFUNC_DEF("randomBytes", 1, n_random_bytes),
    JS_CFUNC_DEF("showLink", 2, n_show_link),
    JS_CFUNC_DEF("notice", 1, n_notice),
    JS_CFUNC_DEF("gamefixMissed", 0, n_gamefix_missed),
    JS_CFUNC_DEF("pickFile", 3, n_pick_file),
    JS_CFUNC_DEF("pickPoll", 0, n_pick_poll),
    JS_CFUNC_DEF("choose", 2, n_choose),
    JS_CFUNC_DEF("choicePoll", 0, n_choice_poll),
    JS_CFUNC_DEF("relaunch", 1, n_relaunch),
    JS_CFUNC_DEF("setPerfTag", 1, n_set_perf_tag),
    JS_CFUNC_DEF("parseRevived", 5, n_parse_revived),
    JS_CFUNC_DEF("saveJSON", 1, n_save_json),
    JS_CFUNC_DEF("showMessage", 1, n_show_message),
    JS_CFUNC_DEF("bootCover", 1, n_boot_cover),
    JS_CFUNC_DEF("memoryUsage", 0, n_memory_usage),
    JS_CFUNC_DEF("imeOpen", 4, n_ime_open),
    JS_CFUNC_DEF("imePoll", 0, n_ime_poll),
    JS_CFUNC_DEF("setFieldOverlays", 1, n_set_field_overlays),
    JS_CFUNC_DEF("setTextFieldShown", 1, n_set_text_field_shown),
    JS_CFUNC_DEF("gcAtSave", 0, n_gc_at_save),
    JS_CFUNC_DEF("clockOffset", 0, n_clock_offset),
    JS_CFUNC_DEF("loadScript", 1, n_load_script),
    JS_CFUNC_DEF("utf8Decode", 1, n_utf8_decode),
    JS_CFUNC_DEF("utf8Encode", 1, n_utf8_encode),
    JS_CFUNC_DEF("btoa", 1, n_btoa),
    JS_CFUNC_DEF("gc", 0, n_gc),
    JS_CFUNC_DEF("jsMemory", 0, n_js_memory),
    JS_CFUNC_DEF("atob", 1, n_atob),
    JS_CFUNC_DEF("log", 1, n_log),
    JS_CFUNC_DEF("now", 0, n_now),
    JS_CFUNC_DEF("readFile", 1, n_read_file),
    JS_CFUNC_DEF("writeFile", 3, n_write_file),
    JS_CFUNC_DEF("renameFile", 2, n_rename_file),
    JS_CFUNC_DEF("writeFileLater", 3, n_write_file_later),
    JS_CFUNC_DEF("waitWrites", 0, n_wait_writes),
    JS_CFUNC_DEF("gamepads", 0, n_gamepads),
    JS_CFUNC_DEF("resolveURL", 2, n_resolve_url),
    JS_CFUNC_DEF("importModule", 1, n_import),
};

void host_js_set_interrupt(JSInterruptHandler *cb) { JS_SetInterruptHandler(rt, cb, NULL); }

JSContext *host_js_init(void) {
    bytecode_cleanup();
    bytecode_prefetch_start();
    rt = JS_NewRuntime();
    JS_SetMaxStackSize(rt, 4 * 1024 * 1024);
    JS_UpdateStackTop(rt);
    JS_SetModuleLoaderFunc(rt, module_normalize, module_load, NULL);
    JS_SetHostPromiseRejectionTracker(rt, promise_rejection, NULL);
    JSContext *ctx = JS_NewContext(rt);
    g_ctx = ctx;

    JSValue global = JS_GetGlobalObject(ctx);
    JSValue native = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, native, native_funcs, sizeof native_funcs / sizeof *native_funcs);
#ifdef PKR_DEV
    JS_SetPropertyStr(ctx, native, "devSendBenchLog", JS_NewCFunction(ctx, n_dev_send_bench_log, "devSendBenchLog", 0));
#endif
    JS_SetPropertyStr(ctx, native, "baseURL", JS_NewString(ctx, g_cfg.base_url));
    JS_SetPropertyStr(ctx, native, "jsDir", JS_NewString(ctx, g_cfg.js_dir));
    JS_SetPropertyStr(ctx, native, "version", JS_NewString(ctx, host_version_string()));
    JS_SetPropertyStr(ctx, native, "dataDir", JS_NewString(ctx, g_cfg.data_dir));
#ifdef PKR_DEBUG
    JS_SetPropertyStr(ctx, native, "debug", JS_TRUE); // debug build: debug.js, the probes' hooks
    JS_SetPropertyStr(ctx, native, "plainShaders", JS_NewBool(ctx, g_cfg.plain_shaders)); // js/webgl.js
    JS_SetPropertyStr(ctx, native, "shaderFix", JS_NewBool(ctx, !g_cfg.no_shader_fix));
#else
    JS_SetPropertyStr(ctx, native, "debug", JS_FALSE);
#endif
    JS_SetPropertyStr(ctx, native, "logging", JS_NewBool(ctx, host_logging())); // console.* writes to the log
    JS_SetPropertyStr(ctx, native, "precompile", JS_NewBool(ctx, !g_cfg.no_precompile)); // js/bootstrap.js
    JS_SetPropertyStr(ctx, native, "screenWidth", JS_NewInt32(ctx, g_cfg.win_w));
    JS_SetPropertyStr(ctx, native, "screenHeight", JS_NewInt32(ctx, g_cfg.win_h));
    net_register(ctx, native);
    gl_register(ctx, native);
    canvas_register(ctx, native);
    fastpath_register(ctx, native);
    fastpath4_register(ctx, native);
    audio_register(ctx, native);
    savecrypt_register(ctx, native);
    JS_SetPropertyStr(ctx, global, "__native", native);
    JS_FreeValue(ctx, global);
    return ctx;
}

void host_js_shutdown(void) {
    // Freeing a runtime that still holds the game's object graph is slow and pointless at exit.
    g_ctx = NULL;
}
