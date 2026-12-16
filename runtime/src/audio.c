// SPDX-License-Identifier: AGPL-3.0-only
// Native audio for the Web Audio stand-in in js/audio.js: decoding and mixing.
//
// - Decoding runs on its own thread (decodeAudioData is asynchronous in browsers too): WAV is
//   converted to 16-bit PCM, M4A/AAC (the game's cries) is demuxed with minimp4 and decoded with
//   faad2, short MP3s are decoded whole. Long MP3s (music, 1-3 MB each) stay compressed and are
//   decoded while they play: a whole track as PCM would take 30-60 MB.
// - Mixing runs on the platform's audio thread (platform_*.c), 48 kHz stereo: up to MAX_VOICES
//   playing buffers, each with a start time on the output sample clock (AudioBufferSourceNode.start
//   (when, offset, duration)), looping, playback rate (linear interpolation) and left/right gain
//   (js/audio.js folds the gain/panner node chain into those).
// - Decoded samples of M4A and WAV buffers are kept within KEPT_PCM_BUDGET: past it, the samples
//   of the least recently played ones that aren't playing are dropped, and brought back on the
//   decode thread when one plays next (its voice starts once they are back, a few tens of ms late).
//   The game loads a cry for every species it shows and a sound for every move animation, and keeps
//   them for the session: decoded, they grew from 13 to 27 MB in 30 minutes on the Vita (log246).
//   An M4A (cries, some move sounds) keeps its file, ~1/8 of its samples, and is decoded again
//   (1.1.3). A WAV (common sound effects, most move sounds) is about as big as its samples, so the
//   first time one is chosen to drop, its samples are written to <data>/audio-cache/ on the decode
//   thread and read back from there (1.1.5: WAVs were 26 of 32 MB decoded after 1 h 42 min, log256).
//   The folder is emptied at start. Writing waits while the game's frames are long (1.2.4: a
//   battle's start, when the card is busy reading the battle's files and saving the game: log322
//   wrote 17 sounds there, in a 6.9 s frame).
// One mutex protects voices and buffer reference counts; the mixer holds it while it mixes one block.

#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MINIMP3_IMPLEMENTATION
#include "minimp3/minimp3_ex.h"

#include "host.h"

#define OUT_RATE 48000
#define MAX_VOICES 32
#define STREAM_MIN_BYTES (384 * 1024) // MP3s bigger than this play from the compressed data
#define WINDOW_FRAMES 2304            // decoded frames held per streaming voice
#define KEPT_PCM_BUDGET kept_budget // decoded M4A and WAV samples kept beyond what is playing
static size_t kept_budget = (size_t)10 << 20; // config.txt audiokeep=<MB>

typedef struct abuf {
    int refs;
    int channels, rate;
    int64_t frames;
    int16_t *pcm;          // interleaved PCM, or NULL for a streamed MP3
    uint8_t *mp3;          // compressed MP3 (streamed)
    size_t mp3_size;
    // M4A: its file, kept so that pcm can be dropped and decoded again (see KEPT_PCM_BUDGET)
    uint8_t *src;
    size_t src_size;
    // WAV: its samples written to <data>/audio-cache/<spill_id>.pcm before pcm is dropped
    uint32_t spill_id;     // 0: not written yet
    bool spilling;         // being written (pcm stays until it is)
    bool no_spill;         // writing failed: stays decoded
    bool kept;             // in the kept list (M4A or WAV)
    uint64_t used;         // play_counter at its last start (least recently played go first)
    int playing;           // voices using it
    bool decoding;         // its samples are being brought back (its pcm is NULL until then)
    struct abuf *kept_prev, *kept_next;
} abuf;

typedef struct {
    bool used;
    uint32_t id;
    abuf *b;
    int64_t start_at, stop_at; // output sample clock
    double pos, end;           // source frames
    bool loop;
    double loop_start, loop_end;
    double rate;               // playbackRate (and detune) times source/output rate
    float gl, gr;
    bool pending;              // its buffer's samples are being decoded again: starts once they are back
    // streamed MP3: a window of decoded frames [win_base, win_base + win_frames)
    mp3dec_ex_t *mp3;
    int16_t *win;
    int64_t win_base;
    int win_frames;
} voice;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static voice voices[MAX_VOICES];
static uint32_t next_voice_id = 1;
static int64_t out_clock; // frames mixed so far
static uint32_t ended_ids[256];
static int ended_n;
static size_t pcm_bytes, mp3_bytes; // memory held by buffers (for the log)
static bool output_ok;
static abuf *kept_head;             // buffers whose samples may be dropped (M4A, WAV)
static size_t kept_pcm_bytes, src_bytes;
static size_t spill_pending;        // samples being written out (not counted against the budget)
static uint64_t play_counter;
static uint32_t next_spill_id;
static int n_dropped, n_redecoded, n_spilled;
static void redecode_queue(abuf *b);
static void spill_queue_locked(abuf *b);

static void spill_path(char *out, size_t n, uint32_t id) {
    snprintf(out, n, "%s/audio-cache/%u.pcm", g_cfg.data_dir ? g_cfg.data_dir : ".", (unsigned)id);
}

// ---------------------------------------------------------------- buffers

static size_t pcm_size(const abuf *b) { return (size_t)b->frames * b->channels * 2; }

static void abuf_unref_locked(abuf *b) {
    if (!b || --b->refs > 0) return;
    if (b->pcm) pcm_bytes -= pcm_size(b);
    if (b->mp3) mp3_bytes -= b->mp3_size;
    if (b->kept) {
        if (b->pcm) kept_pcm_bytes -= pcm_size(b);
        src_bytes -= b->src_size;
        if (b->kept_prev) b->kept_prev->kept_next = b->kept_next;
        else kept_head = b->kept_next;
        if (b->kept_next) b->kept_next->kept_prev = b->kept_prev;
    }
    // (a written-out file stays until the next start empties the folder: no file I/O under the lock)
    free(b->pcm);
    free(b->mp3);
    free(b->src);
    free(b);
}

// Drops the samples of the least recently played kept buffers (not playing, not being decoded)
// until those kept fit KEPT_PCM_BUDGET. A WAV's samples are written out first (the decode thread
// does it, then calls this again), so they are counted as gone while that happens.
static void evict_locked(void) {
    while (kept_pcm_bytes > KEPT_PCM_BUDGET + spill_pending) {
        abuf *victim = NULL;
        for (abuf *b = kept_head; b; b = b->kept_next)
            if (b->pcm && !b->playing && !b->decoding && !b->spilling && !b->no_spill && (!victim || b->used < victim->used))
                victim = b;
        if (!victim) return;
        size_t n = pcm_size(victim);
        if (!victim->src && !victim->spill_id) {
            spill_queue_locked(victim);
            continue;
        }
        free(victim->pcm);
        victim->pcm = NULL;
        pcm_bytes -= n, kept_pcm_bytes -= n;
        n_dropped++;
    }
}

void audio_buffer_release(void *p) {
    pthread_mutex_lock(&lock);
    abuf_unref_locked(p);
    pthread_mutex_unlock(&lock);
}

void audio_buffer_info(void *p, int *channels, int *rate, double *frames) {
    abuf *b = p;
    *channels = b->channels, *rate = b->rate, *frames = (double)b->frames;
}

// ---------------------------------------------------------------- decoding

static uint32_t rd32le(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16le(const uint8_t *p) { return p[0] | p[1] << 8; }

static abuf *decode_wav(const uint8_t *d, size_t n) {
    if (n < 12 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "WAVE", 4)) return NULL;
    int fmt = 0, ch = 0, rate = 0, bits = 0;
    const uint8_t *data = NULL;
    size_t data_n = 0;
    for (size_t o = 12; o + 8 <= n;) {
        uint32_t sz = rd32le(d + o + 4);
        const uint8_t *c = d + o + 8;
        if (!memcmp(d + o, "fmt ", 4) && sz >= 16 && o + 8 + 16 <= n) {
            fmt = rd16le(c), ch = rd16le(c + 2), rate = (int)rd32le(c + 4), bits = rd16le(c + 14);
            if (fmt == 0xFFFE && sz >= 26) fmt = rd16le(c + 24); // WAVE_FORMAT_EXTENSIBLE: subformat
        } else if (!memcmp(d + o, "data", 4)) {
            data = c;
            data_n = sz <= n - (o + 8) ? sz : n - (o + 8);
        }
        o += 8 + sz + (sz & 1);
    }
    if (!data || ch < 1 || ch > 2 || rate <= 0 || !(fmt == 1 || fmt == 3)) return NULL;
    int bps = bits / 8;
    if (bps < 1 || bps > 4 || (fmt == 3 && bps != 4)) return NULL;
    int64_t frames = (int64_t)(data_n / (size_t)(bps * ch));
    abuf *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    b->pcm = malloc((size_t)(frames > 0 ? frames : 1) * ch * 2);
    if (!b->pcm) {
        free(b);
        return NULL;
    }
    for (int64_t i = 0; i < frames * ch; i++) {
        const uint8_t *s = data + i * bps;
        int v;
        if (fmt == 3) {
            union { uint32_t u; float f; } x = {rd32le(s)};
            float f = x.f < -1 ? -1 : x.f > 1 ? 1 : x.f;
            v = (int)(f * 32767);
        } else if (bps == 1) v = (s[0] - 128) << 8;
        else if (bps == 2) v = (int16_t)rd16le(s);
        else if (bps == 3) v = (int16_t)(s[1] | s[2] << 8);
        else v = (int16_t)rd16le(s + 2);
        b->pcm[i] = (int16_t)v;
    }
    b->channels = ch, b->rate = rate, b->frames = frames;
    return b;
}

// M4A/AAC: src/audio_m4a.c (minimp4 and minimp3 can't share a file).
void *audio_decode_m4a(const uint8_t *d, size_t n, int16_t **pcm, int *channels, int *rate, int64_t *frames);
static abuf *decode_m4a(const uint8_t *d, size_t n) {
    int16_t *pcm = NULL;
    int ch = 0, rate = 0;
    int64_t frames = 0;
    if (!audio_decode_m4a(d, n, &pcm, &ch, &rate, &frames)) return NULL;
    abuf *b = calloc(1, sizeof *b);
    if (!b) {
        free(pcm);
        return NULL;
    }
    b->pcm = pcm, b->channels = ch, b->rate = rate, b->frames = frames;
    return b;
}

// MP3: short ones decoded whole; long ones keep the (copied) compressed data for streaming.
static abuf *decode_mp3(uint8_t *d, size_t n, bool *took_data) {
    mp3dec_ex_t *dec = malloc(sizeof *dec);
    if (!dec) return NULL;
    abuf *b = NULL;
    if (mp3dec_ex_open_buf(dec, d, n, MP3D_SEEK_TO_SAMPLE) || !dec->samples || dec->info.channels < 1) {
        free(dec);
        return NULL;
    }
    b = calloc(1, sizeof *b);
    if (!b) goto out;
    b->channels = dec->info.channels > 2 ? 2 : dec->info.channels;
    b->rate = dec->info.hz;
    b->frames = (int64_t)(dec->samples / dec->info.channels);
    if (n >= STREAM_MIN_BYTES) {
        b->mp3 = d, b->mp3_size = n;
        *took_data = true;
    } else {
        b->pcm = malloc((size_t)dec->samples * sizeof(int16_t));
        if (!b->pcm) {
            free(b);
            b = NULL;
            goto out;
        }
        size_t got = mp3dec_ex_read(dec, b->pcm, (size_t)dec->samples);
        b->frames = (int64_t)(got / dec->info.channels);
    }
out:
    mp3dec_ex_close(dec);
    free(dec);
    return b;
}

typedef struct job {
    double held_at; // a spill job set aside while writes wait (see writes_held_locked)
    uint32_t id;
    uint8_t *data;
    size_t size;
    abuf *result;
    abuf *redo;  // a kept buffer whose samples to bring back (not reported to JS)
    abuf *spill; // a WAV buffer whose samples to write out before they are dropped
    struct job *next;
} job;
static pthread_mutex_t jlock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jcond = PTHREAD_COND_INITIALIZER;
static job *jin, *jin_tail, *jout;
static uint32_t next_job_id = 1;

// Sounds are written out once the game's frames are short again: not while a frame's JS has run
// HOLD_FRAME_MS, nor for HOLD_QUIET_MS after one that did. Waiting jobs keep their samples (as a
// write in progress does), so at most HOLD_MAX_BYTES of them, and none for over HOLD_MAX_MS.
#define HOLD_FRAME_MS 150
#define HOLD_QUIET_MS 2000
#define HOLD_MAX_BYTES ((size_t)8 << 20)
#define HOLD_MAX_MS 20000
static double frame_t0;     // the current frame's JS started (0: between frames); under jlock
static double writes_after; // under jlock
static job *held, *held_tail;
static size_t held_bytes;
static int held_run; // set aside in the current stretch
static double held_run_t0;

static bool writes_held_locked(double now) {
    if (held && (held_bytes > HOLD_MAX_BYTES || now - held->held_at > HOLD_MAX_MS)) return false;
    return (frame_t0 && now - frame_t0 > HOLD_FRAME_MS) || now < writes_after;
}

// main.c, around each frame's JS
void audio_frame_begin(void) {
    pthread_mutex_lock(&jlock);
    frame_t0 = host_now_ms();
    pthread_mutex_unlock(&jlock);
}
void audio_frame_end(void) {
    pthread_mutex_lock(&jlock);
    double now = host_now_ms();
    if (frame_t0 && now - frame_t0 > HOLD_FRAME_MS) writes_after = now + HOLD_QUIET_MS;
    frame_t0 = 0;
    pthread_mutex_unlock(&jlock);
}

static void job_push(job *j) {
    pthread_mutex_lock(&jlock);
    if (jin_tail) jin_tail->next = j;
    else jin = j;
    jin_tail = j;
    pthread_cond_signal(&jcond);
    pthread_mutex_unlock(&jlock);
}

// Queues a WAV buffer's samples to be written out (with `lock` held; jlock is never held while
// `lock` is taken, so the order is safe).
static void spill_queue_locked(abuf *b) {
    job *j = calloc(1, sizeof *j);
    if (!j) {
        b->no_spill = true;
        return;
    }
    b->spilling = true;
    b->refs++;
    spill_pending += pcm_size(b);
    j->spill = b;
    job_push(j);
}

// The decode thread: writes a buffer's samples out (the buffer can't lose them meanwhile: spilling).
static void spill_write(abuf *b) {
    static bool dir_made;
    char path[700];
    uint32_t id = ++next_spill_id;
    spill_path(path, sizeof path, id);
    if (!dir_made) {
        char dir[700];
        snprintf(dir, sizeof dir, "%s/audio-cache", g_cfg.data_dir ? g_cfg.data_dir : ".");
        mkdir(dir, 0777);
        dir_made = true;
    }
    size_t n = pcm_size(b);
    FILE *f = fopen(path, "wb");
    bool ok = f && fwrite(b->pcm, 1, n, f) == n;
    if (f && fclose(f)) ok = false;
    if (!ok) remove(path);
    pthread_mutex_lock(&lock);
    b->spilling = false;
    spill_pending -= n;
    if (ok) b->spill_id = id, n_spilled++;
    else b->no_spill = true;
    evict_locked(); // now it can go, if it is still among the least recently played
    abuf_unref_locked(b);
    pthread_mutex_unlock(&lock);
}

// The decode thread: a dropped WAV's samples read back.
static int16_t *spill_read(const abuf *b) {
    char path[700];
    spill_path(path, sizeof path, b->spill_id);
    size_t n = pcm_size(b);
    int16_t *pcm = malloc(n ? n : 1);
    FILE *f = fopen(path, "rb");
    bool ok = pcm && f && fread(pcm, 1, n, f) == n;
    if (f) fclose(f);
    if (!ok) {
        free(pcm);
        return NULL;
    }
    return pcm;
}

// Empties <data>/audio-cache/ (files left by the previous run).
static void spill_clear(void) {
    char dir[700];
    snprintf(dir, sizeof dir, "%s/audio-cache", g_cfg.data_dir ? g_cfg.data_dir : ".");
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    int n = 0;
    while ((e = readdir(d))) {
        if (!strstr(e->d_name, ".pcm")) continue;
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        n += remove(path) == 0;
    }
    closedir(d);
    if (n) host_log("[audio] removed %d sound files written by the previous run", n);
}

static void *decode_thread(void *arg) {
    (void)arg;
    plat_thread_setup("pkr_audio_decode", 2, 10); // below the main and network threads
    for (;;) {
        pthread_mutex_lock(&jlock);
        job *j = NULL;
        while (!j) {
            double now = host_now_ms();
            bool hold = writes_held_locked(now);
            if (held && !hold) { // the oldest set-aside write first
                j = held, held = j->next;
                if (!held) held_tail = NULL;
                held_bytes -= pcm_size(j->spill);
                if (!held && held_run) {
                    host_log("[audio] %d sound writes set aside during %.1f s of long frames, done now", held_run,
                             (now - held_run_t0) / 1000);
                    held_run = 0;
                }
            } else if (jin) {
                j = jin, jin = j->next;
                if (!jin) jin_tail = NULL;
                if (j->spill && (hold || held)) { // set aside (behind any already waiting)
                    j->next = NULL, j->held_at = now;
                    if (held_tail) held_tail->next = j;
                    else held = j;
                    held_tail = j;
                    held_bytes += pcm_size(j->spill);
                    if (!held_run++) held_run_t0 = now;
                    j = NULL;
                }
            } else if (held) { // wait for the frames to get short again
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                long long ns = ts.tv_nsec + 250000000LL;
                ts.tv_sec += (time_t)(ns / 1000000000LL);
                ts.tv_nsec = (long)(ns % 1000000000LL);
                pthread_cond_timedwait(&jcond, &jlock, &ts);
            } else {
                pthread_cond_wait(&jcond, &jlock);
            }
        }
        if (j) j->next = NULL;
        pthread_mutex_unlock(&jlock);

        if (j->spill) {
            spill_write(j->spill);
            free(j);
            continue;
        }
        if (j->redo) { // samples dropped: decode the kept file again, or read them back (the job holds a reference)
            abuf *b = j->redo;
            int16_t *pcm = NULL;
            int ch = b->channels, rate = 0;
            int64_t frames = b->frames;
            bool ok = b->src ? audio_decode_m4a(b->src, b->src_size, &pcm, &ch, &rate, &frames) != NULL
                             : (pcm = spill_read(b)) != NULL;
            pthread_mutex_lock(&lock);
            if (ok && ch == b->channels && frames == b->frames) {
                b->pcm = pcm;
                pcm_bytes += pcm_size(b), kept_pcm_bytes += pcm_size(b);
                n_redecoded++;
            } else {
                free(pcm); // (its waiting voices end without playing)
            }
            b->decoding = false;
            evict_locked();
            abuf_unref_locked(b);
            pthread_mutex_unlock(&lock);
            free(j);
            continue;
        }
        bool took = false, m4a = false, wav = false;
        abuf *b = NULL;
        if (j->size >= 12 && !memcmp(j->data, "RIFF", 4)) b = decode_wav(j->data, j->size), wav = true;
        else if (j->size >= 12 && !memcmp(j->data + 4, "ftyp", 4)) b = decode_m4a(j->data, j->size), m4a = true;
        else b = decode_mp3(j->data, j->size, &took);
        if (b && m4a) b->src = j->data, b->src_size = j->size, took = true; // kept (see KEPT_PCM_BUDGET)
        if (!took) free(j->data);
        j->data = NULL;
        if (b) {
            b->refs = 1;
            pthread_mutex_lock(&lock);
            if (b->pcm) pcm_bytes += pcm_size(b);
            if (b->mp3) mp3_bytes += b->mp3_size;
            if (b->src || (wav && b->pcm)) {
                b->kept = true;
                src_bytes += b->src_size, kept_pcm_bytes += pcm_size(b);
                b->used = ++play_counter; // as if just played: not the first to go
                b->kept_next = kept_head;
                if (kept_head) kept_head->kept_prev = b;
                kept_head = b;
                evict_locked();
            }
            pthread_mutex_unlock(&lock);
        }
        j->result = b;
        pthread_mutex_lock(&jlock);
        j->next = jout;
        jout = j;
        pthread_mutex_unlock(&jlock);
    }
    return NULL;
}

// Queues a kept buffer's file for decoding again (called with `lock` not held).
static void redecode_queue(abuf *b) {
    job *j = calloc(1, sizeof *j);
    if (!j) {
        pthread_mutex_lock(&lock);
        b->decoding = false;
        abuf_unref_locked(b);
        pthread_mutex_unlock(&lock);
        return;
    }
    j->redo = b;
    job_push(j);
}

// Queues `data` (copied) for decoding; returns the job id.
uint32_t audio_decode_async(const uint8_t *data, size_t size) {
    job *j = calloc(1, sizeof *j);
    if (!j) return 0;
    j->data = malloc(size ? size : 1);
    if (!j->data) {
        free(j);
        return 0;
    }
    memcpy(j->data, data, size);
    j->size = size;
    pthread_mutex_lock(&jlock);
    j->id = next_job_id++;
    if (jin_tail) jin_tail->next = j;
    else jin = j;
    jin_tail = j;
    pthread_cond_signal(&jcond);
    uint32_t id = j->id;
    pthread_mutex_unlock(&jlock);
    return id;
}

// Finished decodes: calls cb(id, buffer or NULL) for each (the callback owns the reference).
void audio_decode_poll(void (*cb)(void *ctx, uint32_t id, void *buffer), void *ctx) {
    pthread_mutex_lock(&jlock);
    job *done = jout;
    jout = NULL;
    pthread_mutex_unlock(&jlock);
    while (done) {
        job *j = done;
        done = j->next;
        cb(ctx, j->id, j->result);
        free(j);
    }
}

// ---------------------------------------------------------------- voices

static voice *find_voice(uint32_t id) {
    for (int i = 0; i < MAX_VOICES; i++)
        if (voices[i].used && voices[i].id == id) return &voices[i];
    return NULL;
}

static void voice_free_locked(voice *v, bool report) {
    if (report && ended_n < (int)(sizeof ended_ids / sizeof *ended_ids)) ended_ids[ended_n++] = v->id;
    if (v->mp3) {
        mp3dec_ex_close(v->mp3);
        free(v->mp3);
    }
    free(v->win);
    if (v->b) v->b->playing--;
    abuf_unref_locked(v->b);
    memset(v, 0, sizeof *v);
}

uint32_t audio_start(void *buffer, double when, double offset, double duration, bool loop, double loop_start,
                     double loop_end, double rate, float gl, float gr) {
    abuf *b = buffer;
    if (!b || b->frames <= 0) return 0;
    mp3dec_ex_t *mp3 = NULL;
    int16_t *win = NULL;
    if (!b->pcm && b->mp3) { // streamed: its own decoder (the scan for the seek index happens here, not in the mixer)
        mp3 = malloc(sizeof *mp3);
        win = malloc(WINDOW_FRAMES * b->channels * sizeof(int16_t));
        if (!mp3 || !win || mp3dec_ex_open_buf(mp3, b->mp3, b->mp3_size, MP3D_SEEK_TO_SAMPLE)) {
            free(mp3);
            free(win);
            return 0;
        }
    }
    pthread_mutex_lock(&lock);
    voice *v = NULL;
    for (int i = 0; i < MAX_VOICES && !v; i++)
        if (!voices[i].used) v = &voices[i];
    if (!v) { // all busy: replace the one that started first
        v = &voices[0];
        for (int i = 1; i < MAX_VOICES; i++)
            if (voices[i].start_at < v->start_at) v = &voices[i];
        voice_free_locked(v, true);
    }
    v->used = true;
    v->id = next_voice_id++;
    if (!v->id) v->id = next_voice_id++;
    v->b = b;
    b->refs++;
    b->playing++;
    b->used = ++play_counter;
    // samples dropped (a kept M4A or WAV): brought back first, the voice waits for them
    bool redo = false;
    if (!b->pcm && !b->mp3) {
        v->pending = true;
        if (!b->decoding && (b->src || b->spill_id)) b->decoding = true, b->refs++, redo = true;
    }
    int64_t at = (int64_t)llround(when * OUT_RATE);
    v->start_at = at > out_clock ? at : out_clock;
    v->stop_at = INT64_MAX;
    double total = (double)b->frames;
    v->pos = offset > 0 ? offset * b->rate : 0;
    if (v->pos > total) v->pos = total;
    v->end = duration >= 0 ? v->pos + duration * b->rate : total;
    if (v->end > total) v->end = total;
    v->loop = loop;
    v->loop_start = loop_start > 0 ? loop_start * b->rate : 0;
    v->loop_end = loop_end > 0 ? loop_end * b->rate : total;
    if (v->loop_end > total || v->loop_end <= v->loop_start) v->loop_end = total, v->loop_start = 0;
    v->rate = rate * b->rate / OUT_RATE;
    v->gl = gl, v->gr = gr;
    v->mp3 = mp3, v->win = win, v->win_base = 0, v->win_frames = 0;
    uint32_t id = v->id;
    pthread_mutex_unlock(&lock);
    if (redo) redecode_queue(b);
    return id;
}

void audio_update(uint32_t id, double rate, float gl, float gr, bool loop, double loop_start, double loop_end) {
    pthread_mutex_lock(&lock);
    voice *v = find_voice(id);
    if (v) {
        v->rate = rate * v->b->rate / OUT_RATE;
        v->gl = gl, v->gr = gr;
        v->loop = loop;
        double total = (double)v->b->frames;
        v->loop_start = loop_start > 0 ? loop_start * v->b->rate : 0;
        v->loop_end = loop_end > 0 ? loop_end * v->b->rate : total;
        if (v->loop_end > total || v->loop_end <= v->loop_start) v->loop_end = total, v->loop_start = 0;
    }
    pthread_mutex_unlock(&lock);
}

void audio_stop(uint32_t id, double when) {
    pthread_mutex_lock(&lock);
    voice *v = find_voice(id);
    if (v) {
        int64_t at = (int64_t)llround(when * OUT_RATE);
        if (at <= out_clock) voice_free_locked(v, true);
        else v->stop_at = at;
    }
    pthread_mutex_unlock(&lock);
}

double audio_time(void) {
    pthread_mutex_lock(&lock);
    int64_t c = out_clock;
    pthread_mutex_unlock(&lock);
    return (double)c / OUT_RATE;
}

// Voice ids that finished (played to the end, or stopped) since the last call.
int audio_ended(uint32_t *ids, int max) {
    pthread_mutex_lock(&lock);
    int n = ended_n < max ? ended_n : max;
    memcpy(ids, ended_ids, n * sizeof *ids);
    memmove(ended_ids, ended_ids + n, (ended_n - n) * sizeof *ids);
    ended_n -= n;
    pthread_mutex_unlock(&lock);
    return n;
}

void audio_set_keep_budget(size_t bytes) { kept_budget = bytes; }

void audio_memory_kept(size_t *kept_pcm, size_t *files, int *dropped, int *redecoded, int *written) {
    pthread_mutex_lock(&lock);
    *kept_pcm = kept_pcm_bytes, *files = src_bytes, *dropped = n_dropped, *redecoded = n_redecoded, *written = n_spilled;
    pthread_mutex_unlock(&lock);
}

void audio_memory(size_t *pcm, size_t *mp3, int *active) {
    pthread_mutex_lock(&lock);
    *pcm = pcm_bytes, *mp3 = mp3_bytes;
    int a = 0;
    for (int i = 0; i < MAX_VOICES; i++) a += voices[i].used;
    *active = a;
    pthread_mutex_unlock(&lock);
}

bool audio_output_ok(void) { return output_ok; }

// ---------------------------------------------------------------- mixing

// Makes frames idx and idx + 1 available in a streamed voice's window. False at the end.
static bool stream_fill(voice *v, int64_t idx) {
    int ch = v->b->channels;
    if (idx >= v->win_base && idx + 1 < v->win_base + v->win_frames) return true;
    int keep = 0;
    int64_t last = v->win_base + v->win_frames - 1;
    if (v->win_frames > 0 && idx == last) { // sequential: keep the last frame
        memcpy(v->win, v->win + (size_t)(v->win_frames - 1) * ch, ch * sizeof(int16_t));
        v->win_base = idx;
        keep = 1;
    } else if (v->win_frames > 0 && idx > last && idx - last < WINDOW_FRAMES) { // a little ahead: read on
        int64_t skip = idx - last - 1;
        while (skip > 0) {
            size_t n = (size_t)(skip < WINDOW_FRAMES ? skip : WINDOW_FRAMES);
            size_t got = mp3dec_ex_read(v->mp3, v->win, n * ch) / ch;
            if (got == 0) return false;
            skip -= (int64_t)got;
        }
        v->win_base = idx;
    } else { // jump (start, loop): seek
        if (mp3dec_ex_seek(v->mp3, (uint64_t)idx * v->mp3->info.channels)) return false;
        v->win_base = idx;
    }
    // mp3dec_ex_read returns the file's channel count; mono/stereo match b->channels (>2 never kept)
    size_t want = (size_t)(WINDOW_FRAMES - keep) * ch;
    size_t got = mp3dec_ex_read(v->mp3, v->win + (size_t)keep * ch, want);
    v->win_frames = keep + (int)(got / ch);
    return idx < v->win_base + v->win_frames;
}

static inline void frame_at(voice *v, int64_t idx, int *l, int *r) {
    const int16_t *p;
    int ch = v->b->channels;
    if (v->b->pcm) {
        if (idx >= v->b->frames) idx = v->b->frames - 1;
        p = v->b->pcm + (size_t)idx * ch;
    } else {
        int64_t k = idx - v->win_base;
        if (k >= v->win_frames) k = v->win_frames - 1;
        if (k < 0) k = 0;
        p = v->win + (size_t)k * ch;
    }
    *l = p[0];
    *r = ch > 1 ? p[1] : p[0];
}

// Fills `out` (interleaved stereo) with `frames` mixed frames. Called on the audio thread.
void audio_mix(int16_t *out, int frames) {
    static int32_t acc[4096 * 2];
    if (frames > 4096) frames = 4096;
    memset(acc, 0, (size_t)frames * 2 * sizeof *acc);
    pthread_mutex_lock(&lock);
    for (int vi = 0; vi < MAX_VOICES; vi++) {
        voice *v = &voices[vi];
        if (!v->used) continue;
        if (v->pending) { // its samples are being decoded again
            if (out_clock >= v->stop_at || (!v->b->pcm && !v->b->decoding)) { // stopped, or the decode failed
                voice_free_locked(v, true);
                continue;
            }
            if (!v->b->pcm) continue;
            v->pending = false;
            if (v->start_at < out_clock) v->start_at = out_clock; // late by the decode: from its start
        }
        int i = 0;
        if (v->start_at > out_clock) {
            int64_t wait = v->start_at - out_clock;
            if (wait >= frames) continue;
            i = (int)wait;
        }
        bool done = false;
        for (; i < frames; i++) {
            if (out_clock + i >= v->stop_at) { done = true; break; }
            if (v->loop && v->pos >= v->loop_end) v->pos = v->loop_start + fmod(v->pos - v->loop_start, v->loop_end - v->loop_start);
            if (!v->loop && v->pos >= v->end) { done = true; break; }
            int64_t idx = (int64_t)v->pos;
            if (!v->b->pcm && !stream_fill(v, idx)) { done = true; break; }
            float frac = (float)(v->pos - (double)idx);
            int l0, r0, l1, r1;
            frame_at(v, idx, &l0, &r0);
            frame_at(v, idx + 1 < v->b->frames ? idx + 1 : idx, &l1, &r1);
            float l = l0 + (l1 - l0) * frac, r = r0 + (r1 - r0) * frac;
            acc[i * 2] += (int32_t)(l * v->gl);
            acc[i * 2 + 1] += (int32_t)(r * v->gr);
            v->pos += v->rate;
        }
        if (done) voice_free_locked(v, true);
    }
    out_clock += frames;
    pthread_mutex_unlock(&lock);
    for (int i = 0; i < frames * 2; i++) {
        int32_t s = acc[i];
        out[i] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
    }
}

// ---------------------------------------------------------------- JS natives
// AudioData: a decoded (or streamable) buffer, owned by an AudioBuffer in js/audio.js.

static JSClassID data_class;
static void data_finalizer(JSRuntime *rt, JSValue v) {
    void *b = JS_GetOpaque(v, data_class);
    if (b) audio_buffer_release(b);
}

static double argnum(JSContext *ctx, int argc, JSValueConst *argv, int i, double def) {
    double d = def;
    if (i < argc && !JS_IsUndefined(argv[i]) && !JS_IsNull(argv[i])) JS_ToFloat64(ctx, &d, argv[i]);
    return d;
}

// audioDecode(ArrayBuffer | TypedArray) -> job id (0 on failure)
static JSValue n_decode(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    size_t len = 0;
    uint8_t *p = JS_GetArrayBuffer(ctx, &len, argv[0]);
    if (!p) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        size_t off, tlen, bpe, total;
        JSValue ab = JS_GetTypedArrayBuffer(ctx, argv[0], &off, &tlen, &bpe);
        if (JS_IsException(ab)) return JS_NewInt32(ctx, 0);
        p = JS_GetArrayBuffer(ctx, &total, ab);
        JS_FreeValue(ctx, ab);
        if (!p) return JS_NewInt32(ctx, 0);
        p += off;
        len = tlen;
    }
    return JS_NewUint32(ctx, audio_decode_async(p, len));
}

typedef struct { JSContext *ctx; JSValue arr; uint32_t n; } poll_ctx;
static void poll_cb(void *c, uint32_t id, void *buffer) {
    poll_ctx *pc = c;
    JSContext *ctx = pc->ctx;
    JSValue e = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, e, 0, JS_NewUint32(ctx, id));
    if (buffer) {
        int ch, rate;
        double frames;
        audio_buffer_info(buffer, &ch, &rate, &frames);
        JSValue o = JS_NewObjectClass(ctx, data_class);
        JS_SetOpaque(o, buffer);
        JS_SetPropertyUint32(ctx, e, 1, o);
        JS_SetPropertyUint32(ctx, e, 2, JS_NewInt32(ctx, ch));
        JS_SetPropertyUint32(ctx, e, 3, JS_NewInt32(ctx, rate));
        JS_SetPropertyUint32(ctx, e, 4, JS_NewFloat64(ctx, frames));
    } else {
        JS_SetPropertyUint32(ctx, e, 1, JS_NULL);
    }
    JS_SetPropertyUint32(ctx, pc->arr, pc->n++, e);
}

// audioPoll() -> [[jobId, AudioData|null, channels, rate, frames], ...]
static JSValue n_poll(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    poll_ctx pc = {ctx, JS_NewArray(ctx), 0};
    audio_decode_poll(poll_cb, &pc);
    return pc.arr;
}

// audioStart(data, when, offset, duration (-1: to the end), loop, loopStart, loopEnd, rate, gainL, gainR) -> voice id
static JSValue n_start(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    void *b = argc > 0 ? JS_GetOpaque(argv[0], data_class) : NULL;
    if (!b) return JS_NewInt32(ctx, 0);
    uint32_t id = audio_start(b, argnum(ctx, argc, argv, 1, 0), argnum(ctx, argc, argv, 2, 0), argnum(ctx, argc, argv, 3, -1),
                              argc > 4 && JS_ToBool(ctx, argv[4]) > 0, argnum(ctx, argc, argv, 5, 0), argnum(ctx, argc, argv, 6, 0),
                              argnum(ctx, argc, argv, 7, 1), (float)argnum(ctx, argc, argv, 8, 1), (float)argnum(ctx, argc, argv, 9, 1));
    return JS_NewUint32(ctx, id);
}

// audioUpdate(id, rate, gainL, gainR, loop, loopStart, loopEnd)
static JSValue n_update(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    audio_update((uint32_t)argnum(ctx, argc, argv, 0, 0), argnum(ctx, argc, argv, 1, 1), (float)argnum(ctx, argc, argv, 2, 1),
                 (float)argnum(ctx, argc, argv, 3, 1), argc > 4 && JS_ToBool(ctx, argv[4]) > 0, argnum(ctx, argc, argv, 5, 0),
                 argnum(ctx, argc, argv, 6, 0));
    return JS_UNDEFINED;
}

// audioStop(id, when)
static JSValue n_stop(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    audio_stop((uint32_t)argnum(ctx, argc, argv, 0, 0), argnum(ctx, argc, argv, 1, 0));
    return JS_UNDEFINED;
}

static JSValue n_time(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    return JS_NewFloat64(ctx, audio_time());
}

// audioEnded() -> [voice ids that finished since the last call]
static JSValue n_ended(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    uint32_t ids[64];
    int n = audio_ended(ids, 64);
    JSValue a = JS_NewArray(ctx);
    for (int i = 0; i < n; i++) JS_SetPropertyUint32(ctx, a, i, JS_NewUint32(ctx, ids[i]));
    return a;
}

// audioKept([budget bytes]) -> [kept samples bytes, M4A files bytes, dropped, brought back, WAVs
// written out]; with an argument, sets the budget first (tests/smoke)
static JSValue n_kept(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    if (argc > 0 && JS_IsNumber(argv[0])) {
        double b = 0;
        JS_ToFloat64(ctx, &b, argv[0]);
        pthread_mutex_lock(&lock);
        kept_budget = b > 0 ? (size_t)b : 0;
        pthread_mutex_unlock(&lock);
    }
    size_t pcm, files;
    int dropped, redone, written;
    audio_memory_kept(&pcm, &files, &dropped, &redone, &written);
    JSValue a = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, a, 0, JS_NewFloat64(ctx, (double)pcm));
    JS_SetPropertyUint32(ctx, a, 1, JS_NewFloat64(ctx, (double)files));
    JS_SetPropertyUint32(ctx, a, 2, JS_NewInt32(ctx, dropped));
    JS_SetPropertyUint32(ctx, a, 3, JS_NewInt32(ctx, redone));
    JS_SetPropertyUint32(ctx, a, 4, JS_NewInt32(ctx, written));
    return a;
}

void audio_register(JSContext *ctx, JSValue native) {
    if (g_cfg.no_audio) return; // js/audio.js falls back to a silent Web Audio
    JS_NewClassID(JS_GetRuntime(ctx), &data_class);
    JSClassDef def = {.class_name = "AudioData", .finalizer = data_finalizer};
    JS_NewClass(JS_GetRuntime(ctx), data_class, &def);
    static const JSCFunctionListEntry fns[] = {
        JS_CFUNC_DEF("audioDecode", 1, n_decode), JS_CFUNC_DEF("audioPoll", 0, n_poll),
        JS_CFUNC_DEF("audioStart", 10, n_start), JS_CFUNC_DEF("audioUpdate", 7, n_update),
        JS_CFUNC_DEF("audioStop", 2, n_stop), JS_CFUNC_DEF("audioTime", 0, n_time),
        JS_CFUNC_DEF("audioEnded", 0, n_ended), JS_CFUNC_DEF("audioKept", 1, n_kept),
    };
    JS_SetPropertyFunctionList(ctx, native, fns, sizeof fns / sizeof *fns);
    JS_SetPropertyStr(ctx, native, "audioOutput", JS_NewBool(ctx, output_ok));
}

void audio_init(void) {
    spill_clear();
    // The decoders keep large structures on the stack (minimp3's scratch, faad's frame state).
    pthread_t t;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    if (pthread_create(&t, &attr, decode_thread, NULL) == 0) pthread_detach(t);
    pthread_attr_destroy(&attr);
    output_ok = plat_audio_start(OUT_RATE, audio_mix);
    host_log("[audio] %s, %d Hz stereo", output_ok ? "output started" : "no audio output (sounds are mixed silently)", OUT_RATE);
}
