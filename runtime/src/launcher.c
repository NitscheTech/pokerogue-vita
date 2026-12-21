// SPDX-License-Identifier: AGPL-3.0-only
// Start screen (the fork's own): play the live site (online) or the game copied to the memory card
// (offline). Shown before anything else loads, since the choice decides which game and which saves
// are used.
// Kept slim: the first page has only what starts the game, and starts the last choice by itself
// after a few seconds (config.txt autostart=0 or the settings page turns that off); any button or
// touch stops the countdown. Everything else is on the settings page: on/off options of config.txt,
// written back to it (all are read after this), the offline game's download and update, and in
// debug builds the shader benchmark.
// D-pad / left stick and cross (or START), circle for back, or touch.
// Texts are ASCII: the 8x8 font has no umlauts.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gles.h"
#include "host.h"

#define AUTOSTART_MS 3000

#define W 560
#define H 420
#define HEAD_H 76
#define FOOT_Y (H - 40)
#define MAIN_ROW 56
#define SET_ROW 23 // the debug builds' longest page (14 rows) still fits above the footer
#define SET_Y0 48

typedef enum { R_ONLINE, R_OFFLINE, R_SETTINGS, R_TOGGLE, R_DOWNLOAD, R_UPDATE, R_BENCH, R_BACK } row_kind;
typedef struct {
    row_kind kind;
    int toggle;
} row;

typedef struct {
    const char *label, *key;
    bool *v;
    bool inverted; // the field says "off" (no_*)
} toggle;
static const toggle toggles[] = {
    {"Direkt starten", "autostart", &g_cfg.no_autostart, true},
    {"30-fps-Sperre (L+R+Quadrat)", "fps30", &g_cfg.fps30, false},
#ifndef PKR_DEBUG
    // config.txt log=1 (for bug reports, README): turned on, it starts log.txt at once
    {"Protokoll schreiben (log.txt)", "log", &g_cfg.log, false},
#else
    {"Game fixes (gamefix)", "gamefix", &g_cfg.no_gamefix, true},
    {"Shader fixes (shaderfix)", "shaderfix", &g_cfg.no_shader_fix, true},
    {"Precompile shaders", "precompile", &g_cfg.no_precompile, true},
    {"Profiler (sample)", "sample", &g_cfg.sample, false},
    {"Debug line (hud)", "hud", &g_cfg.hud, false},
    {"GPU profile (gpuprofile)", "gpuprofile", &g_cfg.gpu_profile, false},
    {"Plain shaders (measuring)", "plainshaders", &g_cfg.plain_shaders, false},
    {"API headers (nettrace)", "nettrace", &g_cfg.net_trace, false},
#endif
};
#define N_TOGGLES (int)(sizeof toggles / sizeof toggles[0])
#define MAX_ROWS (N_TOGGLES + 4)
static bool toggle_on(int i) { return *toggles[i].v != toggles[i].inverted; }

static uint8_t img[W * H * 4];

static const uint8_t c_bg[4] = {18, 20, 28, 255}, c_sel[4] = {38, 44, 60, 255}, c_accent[4] = {240, 92, 78, 255},
                     c_fg[4] = {240, 242, 248, 255}, c_dim[4] = {128, 136, 156, 255}, c_on[4] = {112, 214, 140, 255};

static void fill(int x, int y, int w, int h, const uint8_t c[4]) {
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++)
            if (i >= 0 && j >= 0 && i < W && j < H) memcpy(img + ((size_t)j * W + i) * 4, c, 4);
}

static void text(int x, int y, const char *s, int scale, const uint8_t c[4]) { overlay_blit_text(img, W, H, x, y, s, scale, c); }
static void text_right(int x, int y, const char *s, const uint8_t c[4]) { text(x - 8 * (int)strlen(s), y, s, 1, c); }

// What runs in the background while the start screen is up (the previous log going to the log
// server in test builds, the offline release check): the screen waited on them without a word
// before (up to ~30 s on busy Wi-Fi).
static const char *status_text(void) {
    return dev_upload_active() ? "Sende das letzte Protokoll..." : offline_check_active() ? "Suche nach Offline-Update..." : "";
}

static int main_rows(row *r, bool offline_ok) {
    int n = 0;
    r[n++] = (row){R_ONLINE, 0};
    if (offline_ok) r[n++] = (row){R_OFFLINE, 0};
    r[n++] = (row){R_SETTINGS, 0};
    return n;
}

static int settings_rows(row *r, bool offline_ok, const char *update, bool bench_ok) {
    int n = 0;
    for (int i = 0; i < N_TOGGLES; i++) r[n++] = (row){R_TOGGLE, i};
    if (!offline_ok) r[n++] = (row){R_DOWNLOAD, 0};
    else if (update) r[n++] = (row){R_UPDATE, 0};
    if (bench_ok) r[n++] = (row){R_BENCH, 0};
    r[n++] = (row){R_BACK, 0};
    return n;
}

static int row_y(bool settings, int i) { return settings ? SET_Y0 + i * SET_ROW : HEAD_H + 24 + i * MAIN_ROW; }
static int row_h(bool settings) { return settings ? SET_ROW : MAIN_ROW; }

static void render(bool settings, const row *rows, int n, int sel, const char *offline_version, const char *update,
                   const char *foot) {
    fill(0, 0, W, H, c_bg);
    if (settings) text(20, 16, "Einstellungen", 2, c_fg);
    else {
        text(20, 20, "PokeRogue", 4, c_fg);
        fill(20, 62, 72, 4, c_accent);
    }
    for (int i = 0; i < n; i++) {
        int y = row_y(settings, i), h = row_h(settings);
        bool s = i == sel;
        if (s) fill(0, y, W, h - 2, c_sel), fill(0, y, 4, h - 2, c_accent);
        const uint8_t *tc = s ? c_fg : c_dim;
        const char *title = "", *note = "";
        char buf[96];
        switch (rows[i].kind) {
        case R_ONLINE: title = "Spielen", note = "pokerogue.net"; break;
        case R_OFFLINE:
            title = "Offline spielen";
            snprintf(buf, sizeof buf, "Version %s", offline_version);
            note = buf;
            break;
        case R_SETTINGS: title = "Einstellungen"; break;
        case R_TOGGLE: title = toggles[rows[i].toggle].label; break;
        case R_DOWNLOAD: title = "Offline-Spiel laden", note = "ca. 530 MB"; break;
        case R_UPDATE:
            title = "Offline-Spiel aktualisieren";
            snprintf(buf, sizeof buf, "Version %s, ca. 530 MB", update);
            note = buf;
            break;
        case R_BENCH: title = "Shader benchmark"; break;
        case R_BACK: title = "Zurueck"; break;
        }
        int ty = y + (h - 2 - (settings ? 8 : 16)) / 2;
        text(20, ty, title, settings ? 1 : 2, tc);
        if (rows[i].kind == R_TOGGLE) {
            bool on = toggle_on(rows[i].toggle);
            text_right(W - 20, ty, on ? "an" : "aus", on ? c_on : c_dim);
        } else if (note[0]) {
            text_right(W - 20, y + (h - 2 - 8) / 2, note, c_dim);
        }
    }
    text(20, FOOT_Y, foot, 1, c_fg);
    text(20, FOOT_Y + 20, host_version_string(), 1, c_dim);
}

static int hit(bool settings, int n, float px, float py, int ox, int oy) {
    int x = (int)px - ox, y = (int)py - oy;
    if (x < 0 || x >= W) return -1;
    for (int i = 0; i < n; i++)
        if (y >= row_y(settings, i) && y < row_y(settings, i) + row_h(settings)) return i;
    return -1;
}

// Cross on an option: flips it, for this run and in config.txt.
static void flip(int i) {
    *toggles[i].v = !*toggles[i].v;
    config_set(toggles[i].key, toggle_on(i) ? "1" : "0");
    if (!strcmp(toggles[i].key, "log") && toggle_on(i)) host_log_open("log turned on at the start screen");
    host_log("[start] %s=%d", toggles[i].key, toggle_on(i));
}

static void choice_path(char *out, size_t n) { snprintf(out, n, "%s/launcher.txt", g_cfg.data_dir); }

// Returns 0 for online, 1 for offline, 2 to download the offline game, 3 to update it, 4 for the
// shader benchmark, -1 if the user quit. With the offline game installed, a newer release is
// looked for in the background. `autostart`: the last choice may start by itself (not after a
// failed start or a message, or it would go round and round).
int launcher_run(bool offline_ok, const char *offline_version, bool bench_ok, bool autostart, void (*poll)(bool *quit)) {
    if (offline_ok) offline_update_check_start();
    const char *update = NULL;
    char path[600], saved[32] = "";
    choice_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (f) {
        if (fgets(saved, sizeof saved, f)) saved[strcspn(saved, "\r\n")] = 0;
        fclose(f);
    }
    row rows[MAX_ROWS];
    bool settings = false;
    int n = main_rows(rows, offline_ok), sel = offline_ok && !strcmp(saved, "offline") ? 1 : 0;
    // Nothing chosen yet (first start): wait for the user.
    bool counting = autostart && !g_cfg.no_autostart && (!strcmp(saved, "online") || (offline_ok && !strcmp(saved, "offline")));
    bool prev[18] = {0}, prev_dir[4] = {0}, dirty = true, quit = false, by_itself = false;
    int ox = 0, oy = 0, result = -1;
    // Only presses count, not buttons already held when the screen opens (cross from launching the
    // app): the first reading only sets what is held. Until 1.1 nothing counted until every button
    // read as released at once, and fingers resting on the rear touchpad's upper half (L2 / R2) kept
    // the screen from taking input for half a minute and more (log235: 47 s, log240: 27 s).
    bool seen_pad = false, first_input_logged = false;
    char foot[96] = "";
    double shown = host_now_ms(), last = shown;
    while (result < 0 && !quit) {
        double now = host_now_ms();
        if (now - last > 500) host_log("[start] the start screen didn't run for %.1f s", (now - last) / 1000);
        last = now;
        poll(&quit);
        if (offline_ok && !update && (update = offline_update_available(offline_version)) && settings) {
            row_kind k = rows[sel].kind;
            n = settings_rows(rows, offline_ok, update, bench_ok);
            if (k == R_BENCH || k == R_BACK) sel++; // the new row comes before these
            dirty = true;
        }
        int dy = 0, pick = -1;
        bool input = false, back = false;
        plat_event ev;
        while (plat_poll_event(&ev)) {
            if (ev.type == PEV_QUIT) quit = true;
            else if (ev.type == PEV_KEY_DOWN && ev.key) {
                input = true;
                if (!strcmp(ev.key, "ArrowUp")) dy = -1;
                else if (!strcmp(ev.key, "ArrowDown")) dy = 1;
                else if (!strcmp(ev.key, "Enter") || !strcmp(ev.key, " ")) pick = sel;
                else if (!strcmp(ev.key, "Escape") || !strcmp(ev.key, "Backspace")) back = true;
            } else if (ev.type == PEV_POINTER_DOWN) {
                input = true;
                int b = hit(settings, n, ev.x, ev.y, ox, oy);
                if (b >= 0) sel = pick = b;
            }
        }
        plat_gamepad pad;
        if (plat_gamepads(&pad, 1) > 0) {
            bool held[18], dir[4] = {pad.buttons[12] > 0.5f || pad.axes[1] < -0.6f, pad.buttons[13] > 0.5f || pad.axes[1] > 0.6f,
                                     pad.buttons[14] > 0.5f || pad.axes[0] < -0.6f, pad.buttons[15] > 0.5f || pad.axes[0] > 0.6f};
            for (int i = 0; i < 18; i++) held[i] = pad.buttons[i] > 0.5f;
            if (seen_pad) {
                for (int i = 0; i < 18; i++) input |= held[i] && !prev[i];
                for (int i = 0; i < 4; i++) input |= dir[i] && !prev_dir[i];
                if (dir[0] && !prev_dir[0]) dy = -1;
                if (dir[1] && !prev_dir[1]) dy = 1;
                if ((held[0] && !prev[0]) || (held[9] && !prev[9])) pick = sel;
                if (held[1] && !prev[1]) back = true;
            }
            seen_pad = true;
            memcpy(prev, held, sizeof prev), memcpy(prev_dir, dir, sizeof prev_dir);
        }
        if (input) {
            counting = false, dirty = true;
            if (!first_input_logged) {
                first_input_logged = true;
                host_log("[start] first button press after %.1f s", (now - shown) / 1000);
            }
        }
        if (dy) sel = (sel + dy + n) % n;
        if (counting && now - shown >= AUTOSTART_MS) pick = sel, by_itself = true;
        if (pick < 0 && back && settings) pick = n - 1; // circle: the last row is "back"
        if (pick >= 0) {
            switch (rows[pick].kind) {
            case R_ONLINE: result = 0; break;
            case R_OFFLINE: result = 1; break;
            case R_DOWNLOAD: result = 2; break;
            case R_UPDATE: result = 3; break;
            case R_BENCH: result = 4; break;
            case R_TOGGLE: flip(rows[pick].toggle); break;
            case R_SETTINGS:
                settings = true, sel = 0;
                n = settings_rows(rows, offline_ok, update, bench_ok);
                break;
            case R_BACK:
                settings = false;
                n = main_rows(rows, offline_ok), sel = n - 1;
                break;
            }
            dirty = true;
        }

        char line[96];
        const char *st = status_text();
        if (counting) snprintf(line, sizeof line, "Startet in %d ... (Taste: anhalten)", 1 + (int)((AUTOSTART_MS - (now - shown)) / 1000.001));
        else snprintf(line, sizeof line, "%s", st[0] ? st : settings ? "X: umschalten   O: zurueck" : "X: auswaehlen");
        if (strcmp(line, foot)) snprintf(foot, sizeof foot, "%s", line), dirty = true;

        int sw, sh;
        plat_drawable_size(&sw, &sh);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, sw, sh);
        glClearColor(c_bg[0] / 255.0f, c_bg[1] / 255.0f, c_bg[2] / 255.0f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        if (dirty) render(settings, rows, n, sel, offline_version, update, foot);
        overlay_image_draw(img, W, H, false, dirty, &ox, &oy);
        dirty = false;
        host_frame_drawn();
        plat_swap();
#ifndef __vita__
        struct timespec ts = {0, 16 * 1000000L};
        nanosleep(&ts, NULL);
#endif
    }
    if (result < 0) return -1;
    const char *st = status_text();
    host_log("[start] chosen after %.1f s on the start screen%s%s%s%s", (host_now_ms() - shown) / 1000,
             by_itself ? ", by itself" : "", st[0] ? " (still: " : "", st, st[0] ? ")" : "");
    if (result <= 1) {
        f = fopen(path, "w");
        if (f) {
            fputs(result == 1 ? "offline\n" : "online\n", f);
            fclose(f);
        }
    }
    return result;
}
