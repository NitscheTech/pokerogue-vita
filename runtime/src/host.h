// SPDX-License-Identifier: AGPL-3.0-only
// Shared declarations for the PokeRogue runtime: a minimal browser-like host around QuickJS-ng.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "quickjs.h"

// ---------------------------------------------------------------- config

typedef struct {
    const char *base_url;    // page URL the game is loaded from, e.g. https://pokerogue.net/
    const char *js_dir;      // runtime's own JS (bootstrap, DOM shim)
    const char *data_dir;    // writable: HTTP cache, localStorage, cookies
    const char *control;     // optional FIFO path for test commands (see main.c)
    int win_w, win_h;        // window / screen size
    int exit_after_frames;   // 0 = run forever
    const char *local_dir;   // config.txt local=<dir>: play an offline build from this folder
    bool force_online;       // config.txt online=1
    bool log;                // config.txt log=1: write log.txt in a player build (debug builds always do)
    bool no_profile;         // config.txt profile=0
    bool no_audio;           // config.txt audio=0: no sound (the game gets a silent Web Audio)
    int busy_after_ms;       // config.txt busy=<ms>: loading screen during long frames (0: never)
    bool net_trace;          // config.txt nettrace=1: log API request headers
    bool osk;                // always use the built-in keyboard (config.txt osk=1)
    int fatal_wait;          // config.txt fatal_wait=<s>: how long a start-up error stays without a
                             // button press (default 120; 0: not shown, as in the Vita3K boot check)
    bool fps30;              // config.txt fps30=1: a frame every other vblank (30 fps), steadier than
                             // 30-45 (start screen toggle; L + R + SQUARE in game)
    bool no_start_hold;      // config.txt starthold=0: START reaches the game as it is pressed. Default: a
                             // short press is START when released, held 0.45 s it is the game's "submit"
                             // (the DualShock touchpad click, which the Vita has no button for)
    bool hud;                // debug line over the game (config.txt hud=1; SELECT while holding L+R)
    bool sample;             // profiler sampling without the debug line (control channel "profile",
                             // config.txt sample=1; on from the start in profiling builds)
    int max_textures;        // texture units Phaser is told of (default 4; debug builds: maxtextures=N)
    bool plain_shaders;      // config.txt plainshaders=1 (debug builds): trivial fragment shaders, to measure
    bool gpu_profile;        // config.txt gpuprofile=1 (debug builds): GPU time per shader, one frame every 10 s
    bool no_shader_fix;      // config.txt shaderfix=0 (debug builds): the game's shaders without js/webgl.js's rewrites
    bool no_precompile;      // config.txt precompile=0 (debug builds): shader variants only built when first drawn
    bool no_gamefix;         // config.txt gamefix=0: the game's code without gamefix.c's rewrites
    int profile_rate;        // JS operations between samples (config.txt profile_rate=N; 0: QuickJS's 10000)
    double sample_ms;        // at most one sample per this many ms, so samples follow time rather than
                             // operation counts (config.txt sample_ms=1; 0: every check)
    int interrupt_after_s;   // 0 = never interrupt long-running JS (config.txt interrupt=N)
    const char *dev_server;  // config.txt devserver=<url>: log upload (devtools.c)
    const char *dev_key;     // config.txt devkey=<secret>, sent with each log
    const char *dev_builds;  // config.txt devbuilds=<url of build.json> or off: test builds
    const char *proxy;       // config.txt proxy=<url> or off (NULL: the console's own proxy setting, net.c)
} host_config;

extern host_config g_cfg;

// ---------------------------------------------------------------- logging / time

void host_log(const char *fmt, ...);
bool host_logging(void); // is there a log to write to (player builds: only with config.txt log=1)
void host_log_flush(void); // wait until queued log lines are in log.txt
void host_set_perf_tag(const char *tag); // appended to each [perf] line ("wave 37"); js/bootstrap.js
void host_writes_flush(void); // wait until files queued by writeFileLater are written (js_host.c)
double host_now_ms(void);
void mem_breakdown(const char *stage); // logs where main memory goes

// ---------------------------------------------------------------- platform (platform_sdl.c)

typedef enum {
    PEV_KEY_DOWN,
    PEV_KEY_UP,
    PEV_POINTER_DOWN,
    PEV_POINTER_MOVE,
    PEV_POINTER_UP,
    PEV_QUIT,
    PEV_TOGGLE_HUD, // debug line on/off
    PEV_SEND_LOG,   // upload the log to the log server (devtools.c)
    PEV_TOGGLE_VARIANTS, // shader variants off/on (gl.c; debug builds, to tell their bugs apart)
    PEV_TOGGLE_FPS_LOCK, // 30 fps lock on/off (L + R + SQUARE)
} plat_event_type;

typedef struct {
    plat_event_type type;
    const char *key;   // DOM KeyboardEvent.key
    const char *code;  // DOM KeyboardEvent.code
    int key_code;      // legacy KeyboardEvent.keyCode (Phaser uses it)
    float x, y;        // pointer position in window pixels
    int pointer_id;
} plat_event;

typedef struct {
    bool connected;
    const char *id;
    float axes[4];
    float buttons[18]; // W3C "standard" layout; 17 = touchpad click (the game's "submit")
} plat_gamepad;

bool plat_init(int w, int h);
// Starts the audio output thread: it calls mix(out, frames) for interleaved 16-bit stereo at `rate`.
bool plat_audio_start(int rate, void (*mix)(int16_t *out, int frames));
// From inside a worker thread: pin it to a CPU core and set its priority relative to the main
// thread's (negative = more urgent) (Vita).
void plat_thread_setup(const char *name, int core, int priority);
void plat_keep_awake(void);                 // reset the console's idle/auto-sleep timer
long long plat_free_space(const char *path); // free bytes on the storage holding path, -1 if unknown
bool offline_install(void);
// Screens drawn outside the game loop (offline_install.c).
bool ui_confirm(const char *msg);       // X yes, O no
void ui_message_wait(const char *msg);  // until X or O
// Finds "key":"value" / "key":number after `from` in a JSON text (flat objects; no escapes).
bool json_str(const char *from, const char *key, char *out, size_t n);
long long json_num(const char *from, const char *key);
bool ui_download(const char *url, const char *path, const char *what, char *err, size_t errn); // with progress, O cancels
// Dev server (devtools.c): test builds and log upload. Dev builds only (PKR_DEV): a player's build
// never replaces its own code or sends data anywhere but the game's servers.
#ifdef PKR_DEV
void dev_early(void);                  // before graphics init: the steps that need the system's installer
void dev_start(const char *prev_log);  // after net_init: uploads the previous run's log
bool dev_offer_update(void);           // start screen: installs a newer test build (restarts the app)
void dev_send_log(void);               // L + R + START in game: uploads the current log
void dev_send_bench_log(void);         // the benchmark page (bench/) is done: uploads its log
void dev_frame(void);                  // main loop: shows upload results
bool dev_upload_active(void);          // a log is being sent (the start screen says so)
#else
static inline void dev_early(void) {}
static inline void dev_start(const char *prev_log) { (void)prev_log; }
static inline bool dev_offer_update(void) { return false; }
static inline void dev_send_log(void) {}
static inline void dev_send_bench_log(void) {}
static inline void dev_frame(void) {}
static inline bool dev_upload_active(void) { return false; }
#endif                 // offline_install.c: download <data>/game.zip (or an update)
void offline_update_check_start(void);      // background check for a newer offline game release
const char *offline_update_available(const char *installed); // its tag, or NULL
bool offline_check_active(void);          // that check is still waiting for GitHub
void plat_shutdown(void);
// Returns false when there are no more events.
bool plat_poll_event(plat_event *ev);
void plat_swap(void);
void plat_set_frame_interval(int vblanks); // 1: every vblank (60 Hz), 2: every other one (30 fps)
void plat_gpu_stats(double *avg_ms, double *max_ms, int *samples); // debug builds: sampled GPU time per frame
void plat_drawable_size(int *w, int *h);
int plat_gamepads(plat_gamepad *pads, int max);
extern bool g_pad_read_by_game; // set by js_host.c for its call: this reading goes to the game (platform_vita.c)
// Inject a synthetic key press/release (control channel).
void plat_inject_key(const char *key, bool down);
// Inject a synthetic pointer event at window coordinates (control channel).
void plat_inject_pointer(plat_event_type type, float x, float y);

#ifndef __vita__
// Desktop text entry answered through the control channel ("ime <text>", "ime-cancel"; osk.c): the
// Vita uses the built-in keyboard only. plat_ime_poll returns 0 while a field waits for its text,
// 1 when answered (text in out), -1 when cancelled.
bool plat_ime_open(const char *title, const char *initial, int max_len, bool password);
int plat_ime_poll(char *out, size_t n);
void plat_ime_answer(const char *text); // NULL = cancel
#endif

// ---------------------------------------------------------------- JS host (js_host.c)

JSContext *host_js_init(void);
void host_js_shutdown(void);
int host_eval_file(JSContext *ctx, const char *path);
int host_eval_string(JSContext *ctx, const char *src, const char *name, char **result);
void host_report_exception(JSContext *ctx);
void host_run_jobs(JSContext *ctx);
// Call globalThis.__rt[name](args...), report exceptions.
void host_call_rt(JSContext *ctx, const char *name, int argc, JSValueConst *argv);
// Resolve `url` against `base` into out (size n).
void url_resolve(const char *base, const char *url, char *out, size_t n);

// ---------------------------------------------------------------- networking (net.c)

void net_init(void);
bool net_connected(void); // Vita: Wi-Fi joined and an address given; elsewhere true
void net_shutdown(void);
void host_js_set_interrupt(JSInterruptHandler *cb);
// Compiled-code cache (js_host.c), used by precompile.c
char *gamefix_source(const char *url, const char *bc_path, const char *src, size_t len, size_t *out_len); // gamefix.c
void gamefix_loaded(const char *url, const char *bc_path);
char *gamefix_missed(void);
bool module_chunk_url(const char *url);                           // "/assets/name-HASH.js": compiled code is keyed by URL
void module_bytecode_path(const char *url, char *out, size_t n);  // the cache file of such a chunk
int bytecode_write_flags(const char *src, size_t len);           // JS_WriteObject flags for a chunk
bool module_bytecode_write(const char *path, const void *bc, size_t len); // any thread
void module_bytecode_put(const char *path, char *buf, size_t len);        // hand a compiled chunk to the loader (takes buf)
void module_list_flush(void);                                     // from the main loop
// Compiles a module and its imports on worker threads, filling the cache (precompile.c).
void precompile_graph(const char *entry_url);
void mem_report(const char *stage); // largest malloc + system free memory, to the log

// Built-in sampling profiler (profiler.c): reports to the log every 30 s and to <data>/profile.txt.
void prof_init(void);
void prof_phase(const char *name, double ms); // time spent in one main-loop step
void prof_poll(JSContext *ctx); // from the JS interrupt handler
void prof_long_frame(JSContext *ctx, double t0, double now, const char *phase); // ditto: a stack at 0.5, 5, 20 s
void prof_frame(double js_ms); // once per frame, with its JS time (slow frames are reported)
void net_poll(JSContext *ctx);                 // deliver finished requests
void net_pump(void);                           // progress transfers only (from long JS runs)
void net_set_origin(const char *page_url);
double net_clock_offset_ms(void);              // server time - console clock (0 if unknown/close)     // the page origin sent as Origin/Referer
// data (or NULL) gets every piece once it is written to the file, in order (a running checksum).
bool net_download_file(const char *url, const char *path, bool (*progress)(long long done, long long total, void *ud),
                       void (*data)(const void *p, size_t n, void *ud), void *ud, char *err, size_t errn);
void net_stats(char *out, size_t n);           // one-line summary for the log
void image_decode_stats(char *out, size_t n);   // images decoded since the last call (canvas2d.c)
void net_register(JSContext *ctx, JSValue native);
bool host_random_bytes(void *buf, size_t n);
// Blocking GET used by the module loader. Returns malloc'd body or NULL.
char *net_get_sync(const char *url, size_t *len, long *status);
bool net_cache_forget(const char *url); // drops url's disk-cache copy; true if there was one
char *net_get_threadsafe(const char *url, size_t *len, long *status); // own connection, any thread
long net_post_threadsafe(const char *url, const char *const *headers, const void *body, size_t len, char *err, size_t errn);
#define LOCAL_ORIGIN "https://offline.invalid" // origin of the game in local mode (local=<dir>)
bool net_is_local(const char *url);

// ---------------------------------------------------------------- bindings

void gl_register(JSContext *ctx, JSValue native);        // gl.c
void gl_buffer_sub_data(int target, int offset, const void *p, size_t len); // gl.c
void gl_draw_stats(double *total_ms, double *max_frame_ms, int *restores, int *draws); // gl.c
void gl_after_frame(void);
void gl_restore_state(void);
void gl_vao_none(void);    // the runtime's own drawing: the game's vertex array unbound
void gl_vao_restore(void); // and bound again // after drawing over the game mid-frame
int gl_precompile(double budget_ms); // shader variants built ahead of use; returns how many are left
int gl_precompile_left(int *total);
bool gl_toggle_variants(void); // shader variants off/on; returns true when now on
void gl_texture_memory(size_t *bytes, size_t *peak, int *count);
enum { GL_POOL_VIDEO, GL_POOL_RAM, GL_POOL_PHYCONT, GL_POOL_DIALOG, GL_POOL_HEAP, GL_POOLS };
void gl_texture_pools(size_t bytes[GL_POOLS], size_t largest_out[3]); // Vita: texture bytes per memory pool
void canvas_register(JSContext *ctx, JSValue native);    // canvas2d.c
void fastpath_register(JSContext *ctx, JSValue native);  // fastpath.c
void fastpath4_register(JSContext *ctx, JSValue native); // fastpath4.c
void audio_init(void);                                    // audio.c: decoder thread + output
void audio_register(JSContext *ctx, JSValue native);      // audio.c: __native.audio*
void savecrypt_register(JSContext *ctx, JSValue native);  // savecrypt.c: __native.aesEncrypt/aesDecrypt
void audio_memory(size_t *pcm, size_t *mp3, int *active_voices);
void host_busy_before_build(void); // main.c: the loading screen before a slow shader build in a long frame
void audio_frame_begin(void); // audio.c: around each frame's JS (sounds are written out after long frames)
void audio_frame_end(void);
void audio_set_keep_budget(size_t bytes); // decoded M4A samples kept (config.txt audiokeep=<MB>, audio.c)
void audio_memory_kept(size_t *kept_pcm, size_t *files, int *dropped, int *redecoded, int *written); // M4A and WAV buffers (audio.c)

// Status messages drawn before the game takes over the screen (overlay.c).
void overlay_set(const char *msg);
void overlay_present(const char *msg); // draw + swap immediately (main thread is about to block)
bool overlay_draw(void);
void overlay_disable(void);
bool overlay_active(void);
void overlay_hud_draw(const char *text); // debug line over the game (top-right)
void host_boot_cover(const char *text); // main.c: loading screen kept up while the game starts (NULL: off)
void overlay_busy_draw(const char *text); // full-screen message during a long frame (caller swaps)
void overlay_notice_draw(const char *text); // short line over the game (bottom-left)
void overlay_blit_text(uint8_t *px, int W, int H, int x, int y, const char *text, int scale, const uint8_t rgba[4]);
void overlay_image_draw(const uint8_t *rgba, int w, int h, bool changed, int *ox, int *oy);
void overlay_rgba_at(int slot, const uint8_t *rgba, int w, int h, bool changed, float x, float y, float dw, float dh);
void gl_game_to_screen(float gx, float gy, float *sx, float *sy, float *scale);
void host_frame_drawn(void); // screenshots from screens outside the game loop
int launcher_run(bool offline_ok, const char *offline_version, bool bench_ok, void (*poll)(bool *quit)); // 0 online, 1 offline, 4 benchmark, -1 quit
void config_set(const char *key, const char *value); // key=value in config.txt (main.c)
bool fields_draw(void); // the game's text input fields (js/input.js -> __native.setFieldOverlays)
void fields_set(int n);
bool fields_draw_pending(void);
void host_js_memory(double *live, double *heap_size); // JS left by the last collection, fixed heap (main.c)
void host_log_open(const char *why);   // starts log.txt (main.c): at startup, or the start screen's toggle
bool host_gc_for_alloc(const char *what); // an allocation failed: collect, true if it did (main.c)
void gc_at_save_request(void);       // the game saved its run: a good time to collect (main.c)
bool text_field_shown(void);           // a game text field (login form...) was drawn last frame (js/input.js)
void field_update(int i, const uint8_t *rgba, int w, int h, float x, float y, float dw, float dh);

// Text entry: the built-in keyboard (osk.c; on the desktop, the control channel unless osk=1).
bool textin_open(const char *title, const char *initial, int max_len, bool password);
int textin_poll(char *out, size_t n); // 0 open, 1 confirmed, -1 cancelled / not open
bool osk_active(void);
bool osk_mutes_pad(void);             // game input muted (keyboard open, or its buttons still held)
bool osk_event(const plat_event *ev); // true if the keyboard consumed the event
void osk_frame(const plat_gamepad *pad); // buttons and stick, once per frame
bool osk_draw(void);                  // draws the keyboard if open (caller wraps GL state for Phaser)

// Links the game opens, shown as a QR code (dialogs.c).
void link_show(const char *url, const char *caption);
bool link_active(void);
bool link_mutes_pad(void);             // game input muted (code shown, or its closing button still held)
bool link_event(const plat_event *ev); // true if consumed
void link_frame(const plat_gamepad *pad);
bool link_draw(void);
void dialog_notice(const char *text);
void host_notice(const char *text, int ms); // a short line over the game for ms; takes no input
void dialog_pick_open(const char *title, const char *dir, const char *exts);
int dialog_pick_poll(const char **path); // 0 nothing, 1 chosen, -1 cancelled (reported once)
void dialog_choice_open(const char *title, const char *opts); // opts: one per line
int dialog_choice_poll(void); // the option chosen (reported once), else -1
// Restarts the app (location.reload), straight back into the online or offline game.
void plat_relaunch(int argc, char **argv);
extern bool g_relaunch;
extern bool g_relaunch_to_start; // without relaunch.txt: the start screen comes up
const char *host_version_string(void);  // "PokeRogue Vita 0.18 (abc1234)"

// Bytes held by decoded-image objects: compressed files kept, and decoded pixels currently alive.
void canvas_image_memory(size_t *encoded, size_t *decoded);
void canvas_trim_images(void);
void canvas_image_trim_stats(int *dropped, int *redecoded, double *redecode_ms);
void canvas_memory(size_t *canvas_bytes, int *canvas_count, size_t *font_bytes);

// Pixel source lookup shared by gl.c (texImage2D) and canvas2d.c (drawImage).
// Returns RGBA8 pixels (straight alpha) of an Image/Canvas/ImageData-like object, or NULL.
// *owned is set when the caller must free() the returned buffer.
const uint8_t *pixels_from_js(JSContext *ctx, JSValueConst obj, int *w, int *h, bool *owned);
const uint8_t *pixels_from_js_ex(JSContext *ctx, JSValueConst obj, int *w, int *h, bool *owned, bool want_premultiplied,
                                 bool *premultiplied);
bool canvas_is_blank(JSContext *ctx, JSValueConst obj, int *w, int *h); // never drawn since sized: all transparent
JSValue bitmap_ref(JSContext *ctx, JSValueConst obj); // Bitmap behind an image source, or undefined
