// SPDX-License-Identifier: AGPL-3.0-only
// HTTP for fetch/XHR and the module loader, on libcurl.
//
// Requests run on a network thread (CPU core 1 on the Vita): it reads files of the offline game and
// runs curl's multi interface (connections, TLS, decompression). Disk-cache reads and writes run on a
// cache thread next to it, so the memory card's slow file opens never hold up transfers; a cache miss
// goes on to the network thread. The main thread only creates requests and, once per frame, hands
// finished ones to JS. A request belongs to these threads from submission until it comes back on the
// done queue.
// Responses for versioned static files (hashed /assets/ chunks, or URLs carrying ?t=/?v= cache
// busters from the game's manifest) are cached on disk, which is what makes later boots fast.
// The page itself, the manifest and all API calls always go to the network.

#include <math.h>
#include <pthread.h>
#include <sys/time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include <utime.h>

#include <curl/curl.h>
#include "miniz.h"
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include "host.h"

#ifdef __vita__
#include <psp2/kernel/rng.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/sysmodule.h>
// CA bundle for HTTPS (curl's cacert.pem, shipped in the vpk). OpenSSL on the Vita can't open it by
// path, so it is read here and handed to curl from memory.
#define CA_FILE "app0:cacert.pem"
#endif

// The CA bundle is parsed once into a shared OpenSSL certificate store that every connection uses.
// (Handing curl the bundle per request makes it re-parse ~150 certificates for each new connection,
// which on the Vita is slow and fails under the game's many parallel downloads.)
static X509_STORE *ca_store;

static X509_STORE *load_ca_store(const char *data, size_t len) {
    X509_STORE *store = X509_STORE_new();
    BIO *bio = BIO_new_mem_buf(data, (int)len);
    int n = 0, bad = 0;
    for (;;) {
        X509 *cert = PEM_read_bio_X509(bio, NULL, NULL, NULL);
        if (cert) {
            if (X509_STORE_add_cert(store, cert)) n++;
            X509_free(cert);
            continue;
        }
        unsigned long e = ERR_peek_last_error();
        if (ERR_GET_LIB(e) == ERR_LIB_PEM && ERR_GET_REASON(e) == PEM_R_NO_START_LINE) break; // end of file
        // One unreadable certificate must not end the whole bundle: log it and skip to the next.
        char msg[256];
        ERR_error_string_n(e, msg, sizeof msg);
        if (bad++ < 5) host_log("[net] skipping a CA certificate: %s", msg);
        ERR_clear_error();
        if (BIO_eof(bio) || bad > 200) break;
    }
    ERR_clear_error();
    BIO_free(bio);
    host_log("[net] %d CA certificates loaded (%d skipped)", n, bad);
    return store;
}

#ifdef __vita__
// OpenSSL finds no OS entropy source on the Vita ("Insufficient randomness" on every TLS
// connection), so all of its random numbers come from the kernel's hardware RNG instead.
static int vita_rand_bytes(unsigned char *buf, int num) {
    while (num > 0) {
        int n = num > 64 ? 64 : num; // the kernel call returns at most 64 bytes
        if (sceKernelGetRandomNumber(buf, n) < 0) return 0;
        buf += n;
        num -= n;
    }
    return 1;
}
static int vita_rand_seed(const void *buf, int num) { return 1; }
static int vita_rand_add(const void *buf, int num, double randomness) { return 1; }
static int vita_rand_status(void) { return 1; }
static RAND_METHOD vita_rand = {vita_rand_seed, vita_rand_bytes, NULL, vita_rand_add, vita_rand_bytes, vita_rand_status};
#endif

// Fills buf with cryptographically secure random bytes (also used for JS crypto.getRandomValues).
bool host_random_bytes(void *buf, size_t n) {
#ifdef __vita__
    return vita_rand_bytes(buf, (int)n);
#else
    return RAND_bytes(buf, (int)n) == 1;
#endif
}

static CURLcode ssl_ctx_cb(CURL *curl, void *sslctx, void *userptr) {
    X509_STORE_up_ref(ca_store);
    SSL_CTX_set_cert_store((SSL_CTX *)sslctx, ca_store);
    return CURLE_OK;
}

// <data>/http-cache/<2 hex>/<14 hex> from a hash of the URL (the disk cache). exFAT finds a name by scanning its
// folder: with every entry in one folder (the old <data>/http/, thousands of files) each open on the
// Vita's memory card took 20-120 ms (0.50 logs). 256 folders keep each one small.
#define CACHE_DIR "http-cache"
#define LEGACY_CACHE_DIR "http"

// Cloudflare in front of pokerogue.net rejects requests that don't look like a browser.
#define USER_AGENT "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/140.0 Safari/537.36"

typedef struct buf {
    char *data;
    size_t len, cap;
} buf;

// Appends to a growing buffer. Returns false (buffer unchanged) if memory runs out.
static bool buf_add(buf *b, const void *p, size_t n) {
    if (b->len + n + 1 > b->cap) {
        // Grow by 1.5x rather than 2x: big responses are sized up front from Content-Length anyway.
        size_t cap = b->len + n + 1 + (b->len + n) / 2;
        char *d = realloc(b->data, cap);
        if (!d) return false;
        b->data = d;
        b->cap = cap;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = 0;
    return true;
}

// Size a response buffer exactly once the server announces Content-Length (avoids repeated
// reallocations of multi-megabyte downloads, e.g. the game's 5 MB font).
static void buf_reserve(buf *b, size_t total) {
    if (total + 1 <= b->cap) return;
    char *d = realloc(b->data, total + 1);
    if (d) {
        b->data = d;
        b->cap = total + 1;
    }
}

typedef struct req {
    char errbuf[CURL_ERROR_SIZE];
    int id;
    CURL *easy;
    struct curl_slist *headers;
    buf body, resp_headers;
    char *upload;
    char url[4096];
    bool cacheable;
    JSValue callback;
    // Served from disk cache: delivered on the next poll without touching the network.
    int local_status; // local mode: 200 or 404 (delivered like a cache hit)
    bool from_cache;
    bool local;            // offline game file
    bool cache_checked;    // the cache thread found no copy: download it
    bool cache_store;      // the cache thread writes the downloaded body, then hands it back
    // Set by the network thread before the request comes back:
    long status;
    const char *error;     // curl's static error string, or NULL
    char *final_url;       // after redirects (malloc), or NULL
    bool aborted;          // set by the main thread (under qlock): no callback
    struct req *next;      // main thread's list of live requests
    struct req *qnext;     // submit / in-flight / done queues
} req;

static CURLM *multi;
static void net_thread_start(void);
static void cache_thread_start(void);
static req *reqs;
// Queues between the main thread and the network thread.
static pthread_mutex_t qlock = PTHREAD_MUTEX_INITIALIZER;
static req *submit_q, *submit_tail, *done_q, *done_tail;
static int next_id = 1;
static int n_done, n_cache_hits;
static unsigned long long n_bytes;
static char origin[256];

// The page's origin ("https://pokerogue.net"): sent as Origin/Referer like a browser would (the
// API's firewall blocks requests without them) and used to decide what goes in the disk cache.
void net_set_origin(const char *page_url) {
    const char *p = strstr(page_url, "://");
    p = p ? strchr(p + 3, '/') : NULL;
    snprintf(origin, sizeof origin, "%.*s", (int)(p ? p - page_url : (long)strlen(page_url)), page_url);
}

// A proxy for every request ("" = none): config.txt proxy=, else the console's Wi-Fi setting
// (Settings > Network > Wi-Fi > the network > Advanced > Proxy Server), which the system browser
// uses but our own sockets don't. For networks that only let a proxy out (2026-12-05: the owner on
// an in-flight network that couldn't reach pokerogue.net). HTTPS goes through it with CONNECT, so
// the TLS connection is still with the site itself.
static char proxy[300];

static void find_proxy(void) {
    const char *from = "config.txt";
    if (g_cfg.proxy && strcmp(g_cfg.proxy, "off")) {
        snprintf(proxy, sizeof proxy, "%s", g_cfg.proxy);
    }
#ifdef __vita__
    else if (!g_cfg.proxy) {
        SceNetCtlInfo mode, server, port;
        int rc = sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_HTTP_PROXY_CONFIG, &mode);
        if (rc >= 0 && mode.http_proxy_config && sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_HTTP_PROXY_SERVER, &server) >= 0 &&
            server.http_proxy_server[0] && sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_HTTP_PROXY_PORT, &port) >= 0) {
            snprintf(proxy, sizeof proxy, "http://%s:%u", server.http_proxy_server, port.http_proxy_port);
            from = "the console's Wi-Fi settings";
        } else if (rc < 0) {
            host_log("[net] no proxy setting to read (0x%08x: not connected yet?)", rc);
        }
    }
#endif
    if (proxy[0]) {
        // The address only: a user:password@ part stays out of the log (and the uploaded copy).
        const char *at = strrchr(proxy, '@'), *scheme = strstr(proxy, "://");
        host_log("[net] proxy from %s: %.*s%s", from, scheme ? (int)(scheme + 3 - proxy) : 0, proxy, at ? at + 1 : scheme ? scheme + 3 : proxy);
    }
}

// Whether the console has a network connection (Wi-Fi joined and an address given). Without one a
// request doesn't fail at once on the Vita: name lookups wait for their timeouts, with the screen
// as it was. Elsewhere: true (the request's own error tells).
bool net_connected(void) {
#ifdef __vita__
    int state = 0;
    if (sceNetCtlInetGetState(&state) < 0) return true; // can't tell: let the request try
    return state == SCE_NETCTL_STATE_CONNECTED;
#else
    return true;
#endif
}

void net_init(void) {
#ifdef __vita__
    sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
    static char net_mem[1024 * 1024];
    SceNetInitParam np = {.memory = net_mem, .size = sizeof net_mem, .flags = 0};
    int rc = sceNetInit(&np);
    if (rc < 0) host_log("[net] sceNetInit: 0x%08x", rc);
    rc = sceNetCtlInit();
    if (rc < 0) host_log("[net] sceNetCtlInit: 0x%08x", rc);
#endif
#ifdef __vita__
    RAND_set_rand_method(&vita_rand);
#endif
    curl_global_init(CURL_GLOBAL_DEFAULT);
    find_proxy();
    multi = curl_multi_init();
    net_set_origin(g_cfg.base_url);
    // PKR_CA_FILE (Linux) tests the same in-memory path the Vita uses.
    const char *ca = getenv("PKR_CA_FILE");
#ifdef CA_FILE
    if (!ca) ca = CA_FILE;
#endif
    if (ca) {
        FILE *f = fopen(ca, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            char *data = malloc(n);
            size_t got = fread(data, 1, n, f);
            fclose(f);
            ca_store = load_ca_store(data, got);
            free(data);
            time_t now = time(NULL);
            host_log("[net] CA bundle %s: %lu KB; system clock (UTC): %s", ca, (unsigned long)(got / 1024),
                     asctime(gmtime(&now)));
        } else {
            host_log("[net] cannot open CA bundle %s; HTTPS will fail", ca);
        }
    }
    // Like browsers: at most 6 connections per host; extra requests wait and reuse them.
    curl_multi_setopt(multi, CURLMOPT_MAX_HOST_CONNECTIONS, 6L);
    curl_multi_setopt(multi, CURLMOPT_MAX_TOTAL_CONNECTIONS, 8L);
    curl_multi_setopt(multi, CURLMOPT_PIPELINING, CURLPIPE_MULTIPLEX);
    char dir[512];
    snprintf(dir, sizeof dir, "%s/" CACHE_DIR, g_cfg.data_dir);
    mkdir(dir, 0777);
    net_thread_start();
    cache_thread_start();
}

void net_shutdown(void) {
    // The network thread still uses the multi handle; the process is about to end anyway.
}

// ---------------------------------------------------------------- disk cache

static bool is_cacheable(const char *method, const char *url) {
    if (strcmp(method, "GET")) return false;
    size_t olen = strlen(origin);
    if (strncmp(url, origin, olen)) return false;
    const char *path = url + olen;
    // /fonts/ (7 MB, downloaded on every start before this) is served with "max-age=315360000": a
    // browser keeps it. Old entries are refetched, see cache_read_raw.
    return !strncmp(path, "/assets/", 8) || !strncmp(path, "/fonts/", 7) || strstr(path, "?t=") || strstr(path, "&t=") ||
           strstr(path, "?v=");
}

// Cleaning (cache_clean_step): each game release adds newly named chunks and assets, and nothing
// asked for the old ones again, so they would stay on the memory card for good. A cached file read
// again is marked as used (its modification time set to now, at most once a week per file: a
// metadata change, no data written); once a week a pass deletes what wasn't used for two months.
#define CACHE_TOUCH_AGE (7 * 24 * 3600)
#define CACHE_MAX_AGE (60 * 24 * 3600)

// Cached files without a version in the URL or name (the fonts) are refetched after a month, in
// case the site replaces one in place.
static bool cache_unversioned(const char *url) {
    const char *p = strstr(url, "/fonts/");
    return p && !strchr(p, '?');
}

// Each entry's path: <data>/http-cache/<2 hex>/<14 hex> (see CACHE_DIR).
static void cache_path(const char *url, char *out, size_t n) {
    uint64_t h = 1469598103934665603ULL; // FNV-1a
    for (const char *p = url; *p; p++) h = (h ^ (uint8_t)*p) * 1099511628211ULL;
    snprintf(out, n, "%s/" CACHE_DIR "/%02x/%014llx", g_cfg.data_dir, (unsigned)(h >> 56),
             (unsigned long long)(h & 0xffffffffffffffULL));
}

// Read time of the disk cache, for the [perf] line (written by whichever thread reads, polled by
// the main thread: approximate is fine for a diagnostic).
static volatile double stat_cache_ms, stat_cache_mb;
static volatile int stat_cache_n;
static volatile double stat_wire_mb;

static char *cache_read_raw(const char *url, size_t *len);

static char *cache_read(const char *url, size_t *len) {
    double t0 = host_now_ms();
    char *d = cache_read_raw(url, len);
    if (d) {
        stat_cache_ms += host_now_ms() - t0;
        stat_cache_mb += *len / 1048576.0;
        stat_cache_n++;
    }
    return d;
}

// An entry starts with CACHE_MAGIC, the body's length and its Adler-32 (little-endian): a copy
// damaged on the memory card would otherwise be served for as long as the game asks for it (code
// that doesn't compile, an image that doesn't decode, at every start). One that doesn't match is
// deleted and downloaded again. Entries written before 1.1.4 have no header and are served as
// they are.
#define CACHE_MAGIC "PKRCACH1"
#define CACHE_HEADER 16

static uint32_t le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static char *cache_read_raw(const char *url, size_t *len) {
    char path[600];
    cache_path(url, path, sizeof path);
    if (cache_unversioned(url)) {
        struct stat st;
        if (stat(path, &st) == 0 && time(NULL) - st.st_mtime > 30 * 24 * 3600) return NULL;
    }
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    struct stat fs;
    // (not the unversioned files: their age says when to fetch them again)
    bool touch = !cache_unversioned(url) && fstat(fileno(f), &fs) == 0 && time(NULL) - fs.st_mtime > CACHE_TOUCH_AGE;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char head[CACHE_HEADER];
    bool checked = n >= CACHE_HEADER && fread(head, 1, sizeof head, f) == sizeof head && !memcmp(head, CACHE_MAGIC, 8);
    if (checked) n -= CACHE_HEADER;
    else fseek(f, 0, SEEK_SET);
    char *d = n >= 0 ? malloc(n + 1) : NULL;
    bool damaged = false;
    if (!d || fread(d, 1, n, f) != (size_t)n) {
        free(d);
        d = NULL;
    } else if (checked && (le32(head + 8) != (uint32_t)n || le32(head + 12) != (uint32_t)mz_adler32(MZ_ADLER32_INIT, (const unsigned char *)d, n))) {
        free(d);
        d = NULL;
        damaged = true;
    } else {
        d[n] = 0;
        *len = n;
    }
    fclose(f);
    if (damaged) {
        host_log("[net] the disk cache's copy of %s is damaged; deleted, downloading it again", url);
        remove(path);
    }
    if (d && touch) utime(path, NULL);
    return d;
}

static void cache_write(const char *url, const char *data, size_t len) {
    char path[600], tmp[620];
    cache_path(url, path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) { // the entry's folder doesn't exist yet
        char dir[600];
        snprintf(dir, sizeof dir, "%.*s", (int)(strrchr(path, '/') - path), path);
        mkdir(dir, 0777);
        if (!(f = fopen(tmp, "wb"))) return;
    }
    unsigned char head[CACHE_HEADER];
    uint32_t sum = (uint32_t)mz_adler32(MZ_ADLER32_INIT, (const unsigned char *)data, len);
    memcpy(head, CACHE_MAGIC, 8);
    for (int i = 0; i < 4; i++) head[8 + i] = (unsigned char)(len >> (8 * i)), head[12 + i] = (unsigned char)(sum >> (8 * i));
    bool ok = fwrite(head, 1, sizeof head, f) == sizeof head && fwrite(data, 1, len, f) == len;
    if (fclose(f) == 0 && ok && rename(tmp, path) == 0) return;
    remove(tmp);
}

bool net_cache_forget(const char *url) {
    if (net_is_local(url) || !is_cacheable("GET", url)) return false;
    char path[600];
    cache_path(url, path, sizeof path);
    return remove(path) == 0;
}

// ---------------------------------------------------------------- curl helpers

static size_t on_write(char *p, size_t size, size_t n, void *ud) {
    buf *b = ud;
    if (!buf_add(b, p, size * n)) {
        host_log("[net] out of memory while downloading (%lu KB so far)", (unsigned long)(b->len / 1024));
        return 0; // aborts this transfer with CURLE_WRITE_ERROR
    }
    return size * n;
}

// Body writer for async requests: reserves the full size on the first chunk when it's known.
static size_t on_write_body(char *p, size_t size, size_t n, void *ud) {
    struct req *r = ud;
    if (r->body.len == 0) {
        curl_off_t total = -1;
        curl_easy_getinfo(r->easy, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &total);
        if (total > 0) buf_reserve(&r->body, (size_t)total);
    }
    return on_write(p, size, n, &r->body);
}

static bool same_origin(const char *url) {
    size_t olen = strlen(origin);
    return !strncmp(url, origin, olen) && (url[olen] == '/' || url[olen] == '?' || !url[olen]);
}

// Browsers send Origin with cross-origin and non-GET requests only. Same-origin GETs must not carry
// it: Cloudflare keeps a separate cached copy of pokerogue.net for requests with an Origin header,
// and that copy was a months-old build of the game (whose saves the server then rejects as older
// than the account's last save).
static struct curl_slist *default_headers(struct curl_slist *h, const char *method, const char *url,
                                          bool has_origin, bool has_referer) {
    char line[512];
    bool simple_get = !strcmp(method, "GET") || !strcmp(method, "HEAD");
    if (!has_origin && !(simple_get && same_origin(url))) {
        snprintf(line, sizeof line, "Origin: %s", origin);
        h = curl_slist_append(h, line);
    }
    if (!has_referer) {
        snprintf(line, sizeof line, "Referer: %s/", origin);
        h = curl_slist_append(h, line);
    }
    return h;
}

// Browsers percent-encode spaces and other unsafe bytes in URLs; curl rejects them raw.
static void encode_url(const char *in, char *out, size_t n) {
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 4 < n; p++) {
        if (*p <= 0x20 || *p >= 0x7F || strchr("\"<>\\^`{|}", *p)) {
            out[o++] = '%';
            out[o++] = hex[*p >> 4];
            out[o++] = hex[*p & 15];
        } else {
            out[o++] = (char)*p;
        }
    }
    out[o] = 0;
}

// nettrace=1 in config.txt: log the headers of requests to the game's API (not assets), with
// cookie and authorization values shortened.
static int trace_cb(CURL *h, curl_infotype type, char *data, size_t size, void *ud) {
    (void)h, (void)ud;
    if (type != CURLINFO_HEADER_OUT) return 0;
    static char block[4096];
    size_t n = size < sizeof block - 1 ? size : sizeof block - 1;
    memcpy(block, data, n);
    block[n] = 0;
    if (strstr(block, "/assets/") || strstr(block, "/images/") || strstr(block, "/audio/")) return 0;
    char *save = NULL;
    for (char *l = strtok_r(block, "\r\n", &save); l; l = strtok_r(NULL, "\r\n", &save)) {
        char *colon = strchr(l, ':');
        if (colon && (!strncasecmp(l, "cookie", 6) || !strncasecmp(l, "authorization", 13)) && strlen(colon) > 12)
            strcpy(colon + 10, "...");
        host_log("[nettrace] %s", l);
    }
    return 0;
}

static void apply_common_opts(CURL *e) {
    if (proxy[0]) curl_easy_setopt(e, CURLOPT_PROXY, proxy);
    if (g_cfg.net_trace) {
        curl_easy_setopt(e, CURLOPT_DEBUGFUNCTION, trace_cb);
        curl_easy_setopt(e, CURLOPT_VERBOSE, 1L);
    }
    curl_easy_setopt(e, CURLOPT_USERAGENT, USER_AGENT);
    curl_easy_setopt(e, CURLOPT_FOLLOWLOCATION, 1L);
    // gzip only: zstd (which Cloudflare prefers) needs megabytes of buffer per download, too much for
    // the Vita with many parallel requests.
    curl_easy_setopt(e, CURLOPT_ACCEPT_ENCODING, "gzip, deflate");
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(e, CURLOPT_TIMEOUT, 120L);
    if (ca_store) {
        curl_easy_setopt(e, CURLOPT_CAINFO, NULL);
        curl_easy_setopt(e, CURLOPT_CAPATH, NULL);
        curl_easy_setopt(e, CURLOPT_SSL_CTX_FUNCTION, ssl_ctx_cb);
    }
}

static CURL *make_easy(const char *raw_url) {
    char url[8192];
    encode_url(raw_url, url, sizeof url);
    CURL *e = curl_easy_init();
    curl_easy_setopt(e, CURLOPT_URL, url);
    apply_common_opts(e);
    return e;
}

// Module downloads reuse one easy handle, so they share a single connection (a new TLS handshake
// per chunk is slow on the Vita).
static CURL *sync_easy;

// ---------------------------------------------------------------- file downloads
// Downloads url to path (resuming a partial file left by an earlier attempt). progress() is called
// regularly; returning false cancels. Returns true when the file is complete.

typedef struct {
    FILE *f;
    bool (*progress)(long long done, long long total, void *ud);
    void (*data)(const void *p, size_t n, void *ud);
    void *ud;
    long long base;
    bool write_error;
} dl_state;

static size_t dl_write(char *p, size_t size, size_t n, void *ud) {
    dl_state *d = ud;
    size_t len = size * n;
    if (fwrite(p, 1, len, d->f) != len) {
        d->write_error = true;
        return 0;
    }
    if (d->data) d->data(p, len, d->ud);
    return len;
}

static int dl_progress(void *ud, curl_off_t total, curl_off_t now, curl_off_t ut, curl_off_t un) {
    (void)ut, (void)un;
    dl_state *d = ud;
    return d->progress(d->base + now, total ? d->base + total : 0, d->ud) ? 0 : 1;
}

bool net_download_file(const char *url, const char *path, bool (*progress)(long long, long long, void *),
                       void (*data)(const void *, size_t, void *), void *ud, char *err, size_t errn) {
    struct stat st;
    long long have = stat(path, &st) == 0 ? (long long)st.st_size : 0;
    dl_state d = {.f = fopen(path, have ? "ab" : "wb"), .progress = progress, .data = data, .ud = ud, .base = have};
    if (!d.f) {
        snprintf(err, errn, "can't write %s", path);
        return false;
    }
    CURL *e = curl_easy_init();
    char errbuf[CURL_ERROR_SIZE] = "";
    curl_easy_setopt(e, CURLOPT_URL, url);
    apply_common_opts(e);
    curl_easy_setopt(e, CURLOPT_TIMEOUT, 0L);           // a big file takes a while
    curl_easy_setopt(e, CURLOPT_LOW_SPEED_LIMIT, 1L);   // but give up if it stalls for a minute
    curl_easy_setopt(e, CURLOPT_LOW_SPEED_TIME, 60L);
    curl_easy_setopt(e, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, dl_write);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, &d);
    curl_easy_setopt(e, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(e, CURLOPT_XFERINFOFUNCTION, dl_progress);
    curl_easy_setopt(e, CURLOPT_XFERINFODATA, &d);
    if (have) curl_easy_setopt(e, CURLOPT_RESUME_FROM_LARGE, (curl_off_t)have);
    CURLcode rc = curl_easy_perform(e);
    long status = 0;
    curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(e);
    bool closed_ok = fclose(d.f) == 0;
    if (rc == CURLE_OK && (status == 200 || status == 206) && closed_ok && !d.write_error) return true;
    if (status == 416) return true; // range not satisfiable: the file was already complete
    if (d.write_error || !closed_ok) snprintf(err, errn, "writing to the memory card failed (full?)");
    else if (rc == CURLE_ABORTED_BY_CALLBACK) snprintf(err, errn, "cancelled");
    else if (rc != CURLE_OK) snprintf(err, errn, "%s", errbuf[0] ? errbuf : curl_easy_strerror(rc));
    else snprintf(err, errn, "HTTP %ld", status);
    return false;
}

// ---------------------------------------------------------------- local mode
// local=<dir> in config.txt: the game is served from a folder (a downloaded offline build) under
// the made-up origin https://offline.invalid instead of from the network.

bool net_is_local(const char *url) {
    size_t n = strlen(LOCAL_ORIGIN);
    return g_cfg.local_dir && !strncmp(url, LOCAL_ORIGIN, n) && (url[n] == 0 || url[n] == '/');
}

// The offline game can also be a zip (as downloaded): files are read straight out of it. Unpacking
// its 34,000 files took hours on the Vita's memory card.
static mz_zip_archive local_zip;
static int local_zip_state; // 0 not opened, 1 open, -1 failed

static bool local_is_zip(void) {
    size_t n = strlen(g_cfg.local_dir);
    return n > 4 && !strcmp(g_cfg.local_dir + n - 4, ".zip");
}

static pthread_mutex_t zip_lock = PTHREAD_MUTEX_INITIALIZER; // network thread + module loader
static char *zip_read_locked(const char *name, size_t *len);
static char *zip_read(const char *name, size_t *len) {
    pthread_mutex_lock(&zip_lock);
    char *d = zip_read_locked(name, len);
    pthread_mutex_unlock(&zip_lock);
    return d;
}
static char *zip_read_locked(const char *name, size_t *len) {
    if (local_zip_state == 0) {
        memset(&local_zip, 0, sizeof local_zip);
        local_zip_state = mz_zip_reader_init_file(&local_zip, g_cfg.local_dir, 0) ? 1 : -1;
        if (local_zip_state < 0) host_log("[local] can't open %s as a zip", g_cfg.local_dir);
        else host_log("[local] %s: %u files", g_cfg.local_dir, (unsigned)mz_zip_reader_get_num_files(&local_zip));
    }
    if (local_zip_state < 0) return NULL;
    int idx = mz_zip_reader_locate_file(&local_zip, name, NULL, 0);
    if (idx < 0) return NULL;
    size_t size = 0;
    char *d = mz_zip_reader_extract_to_heap(&local_zip, (mz_uint)idx, &size, 0);
    if (!d) {
        host_log("[local] can't read %s from the zip (out of memory?)", name);
        return NULL;
    }
    char *t = realloc(d, size + 1); // callers get a NUL-terminated buffer
    if (!t) {
        free(d);
        return NULL;
    }
    t[size] = 0;
    *len = size;
    return t;
}

static char *local_read(const char *url, size_t *len) {
    const char *p = url + strlen(LOCAL_ORIGIN);
    while (*p == '/') p++;
    char rel[1024];
    size_t o = 0;
    for (; *p && *p != '?' && *p != '#' && o < sizeof rel - 1; p++) {
        if (*p == '%' && p[1] && p[2]) {
            char hex[3] = {p[1], p[2], 0};
            rel[o++] = (char)strtol(hex, NULL, 16);
            p += 2;
        } else {
            rel[o++] = *p;
        }
    }
    rel[o] = 0;
    if (strstr(rel, "..")) return NULL;
    if (local_is_zip()) return zip_read(rel[0] ? rel : "index.html", len);
    char path[1600];
    snprintf(path, sizeof path, "%s/%s", g_cfg.local_dir, rel[0] ? rel : "index.html");
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *d = malloc(sz > 0 ? (size_t)sz + 1 : 1);
    if (d && sz > 0 && fread(d, 1, (size_t)sz, f) != (size_t)sz) {
        free(d);
        d = NULL;
    }
    fclose(f);
    if (d) d[sz > 0 ? sz : 0] = 0, *len = sz > 0 ? (size_t)sz : 0;
    return d;
}

// A plain GET with its own connection, safe to call from another thread (net_get_sync shares one
// handle with the main thread). No cache, no page Origin. Returns the body (NUL-terminated) or NULL.
char *net_get_threadsafe(const char *url, size_t *len, long *status) {
    CURL *e = make_easy(url);
    if (!e) return NULL;
    buf b = {0};
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_write);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, &b);
    curl_easy_setopt(e, CURLOPT_TIMEOUT, 30L);
    CURLcode rc = curl_easy_perform(e);
    *status = 0;
    if (rc == CURLE_OK) curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, status);
    curl_easy_cleanup(e);
    if (rc != CURLE_OK || !buf_add(&b, "", 1)) {
        free(b.data);
        return NULL;
    }
    *len = b.len - 1;
    return b.data;
}

// POSTs body to url with extra header lines (NULL-terminated list); returns the HTTP status, or 0
// if the request failed (err gets curl's message).
long net_post_threadsafe(const char *url, const char *const *headers, const void *body, size_t len, char *err, size_t errn) {
    CURL *e = make_easy(url);
    if (!e) return 0;
    struct curl_slist *h = NULL;
    for (int i = 0; headers && headers[i]; i++) h = curl_slist_append(h, headers[i]);
    buf b = {0};
    char errbuf[CURL_ERROR_SIZE] = "";
    curl_easy_setopt(e, CURLOPT_HTTPHEADER, h);
    curl_easy_setopt(e, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(e, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)len);
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_write);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, &b);
    curl_easy_setopt(e, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt(e, CURLOPT_TIMEOUT, 120L);
    CURLcode rc = curl_easy_perform(e);
    long status = 0;
    if (rc == CURLE_OK) curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, &status);
    else snprintf(err, errn, "%s", errbuf[0] ? errbuf : curl_easy_strerror(rc));
    curl_slist_free_all(h);
    curl_easy_cleanup(e);
    free(b.data);
    return status;
}

char *net_get_sync(const char *url, size_t *len, long *status) {
    if (net_is_local(url)) {
        char *d = local_read(url, len);
        *status = d ? 200 : 404;
        return d;
    }
    if (is_cacheable("GET", url)) {
        char *d = cache_read(url, len);
        if (d) {
            *status = 200;
            return d;
        }
    }
    if (!sync_easy) sync_easy = curl_easy_init();
    else curl_easy_reset(sync_easy);
    CURL *e = sync_easy;
    char enc[8192];
    encode_url(url, enc, sizeof enc);
    curl_easy_setopt(e, CURLOPT_URL, enc);
    apply_common_opts(e);
    buf b = {0};
    static char errbuf[CURL_ERROR_SIZE];
    errbuf[0] = 0;
    curl_easy_setopt(e, CURLOPT_ERRORBUFFER, errbuf);
    struct curl_slist *h = default_headers(NULL, "GET", url, false, false);
    curl_easy_setopt(e, CURLOPT_HTTPHEADER, h);
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_write);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, &b);
    // Retry transient failures (DNS hiccups, dropped Wi-Fi): game code is essential.
    CURLcode rc = CURLE_OK;
    for (int attempt = 0; attempt < 3; attempt++) {
        if (attempt) {
            host_log("[net] retrying %s", url);
            b.len = 0;
        }
        rc = curl_easy_perform(e);
        if (rc == CURLE_OK || rc == CURLE_WRITE_ERROR) break;
    }
    *status = 0;
    if (rc == CURLE_OK) curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, status);
    else host_log("[net] GET %s failed: %s (%s)", url, curl_easy_strerror(rc), errbuf);
    curl_slist_free_all(h);
    if (rc != CURLE_OK) {
        free(b.data);
        return NULL;
    }
    if (!b.data && !buf_add(&b, "", 0)) return NULL;
    if (*status == 200 && is_cacheable("GET", url)) cache_write(url, b.data, b.len);
    *len = b.len;
    return b.data;
}

// ---------------------------------------------------------------- network thread

// A request that took long, and where its time went (network thread). On a slow network the game
// waits on single requests: in log196 (busy hotel Wi-Fi) the egg gacha's save upload took ~50 s and
// a 3 MB song held a wave's start; these lines tell the network's speed from our side.
#define SLOW_REQUEST_S 5
static void log_slow(req *r) {
    CURL *e = r->easy;
    curl_off_t total = 0, connect = 0, tls = 0, pre = 0, first = 0, up = 0, down = 0, sent = -1, queued = -1;
    curl_easy_getinfo(e, CURLINFO_TOTAL_TIME_T, &total);
    if (total < (curl_off_t)SLOW_REQUEST_S * 1000000) return;
    curl_easy_getinfo(e, CURLINFO_CONNECT_TIME_T, &connect);
    curl_easy_getinfo(e, CURLINFO_APPCONNECT_TIME_T, &tls);
    curl_easy_getinfo(e, CURLINFO_PRETRANSFER_TIME_T, &pre);
    curl_easy_getinfo(e, CURLINFO_STARTTRANSFER_TIME_T, &first);
    curl_easy_getinfo(e, CURLINFO_SIZE_UPLOAD_T, &up);
    curl_easy_getinfo(e, CURLINFO_SIZE_DOWNLOAD_T, &down);
#if LIBCURL_VERSION_NUM >= 0x080a00
    curl_easy_getinfo(e, CURLINFO_POSTTRANSFER_TIME_T, &sent);
#endif
#if LIBCURL_VERSION_NUM >= 0x080600
    curl_easy_getinfo(e, CURLINFO_QUEUE_TIME_T, &queued);
#endif
    long conns = 0, ver = 0;
    curl_easy_getinfo(e, CURLINFO_NUM_CONNECTS, &conns);
    curl_easy_getinfo(e, CURLINFO_HTTP_VERSION, &ver);
    char *method = NULL;
    curl_easy_getinfo(e, CURLINFO_EFFECTIVE_METHOD, &method);
    // no query: it can hold a session id, and the cache-busting ?t= tells nothing
    int ulen = (int)strcspn(r->url, "?");
    double s = total / 1e6, body_s = (total - first) / 1e6;
    char extra[96] = "";
    if (queued >= 0) snprintf(extra, sizeof extra, "queued %.1f s, ", queued / 1e6);
    char upload[96] = "";
    if (up > 0 && sent > pre)
        snprintf(upload, sizeof upload, "sent %.0f KB in %.1f s (%.0f KB/s), ", up / 1024.0, (sent - pre) / 1e6,
                 up / 1024.0 / ((sent - pre) / 1e6));
    else if (up > 0)
        snprintf(upload, sizeof upload, "sent %.0f KB, ", up / 1024.0);
    char conn[96];
    if (conns && tls > 0) snprintf(conn, sizeof conn, "new connection (connected at %.1f s, TLS done at %.1f s)", connect / 1e6, tls / 1e6);
    else if (conns) snprintf(conn, sizeof conn, "new connection (connected at %.1f s)", connect / 1e6);
    else snprintf(conn, sizeof conn, "reused connection");
    host_log("[net] slow: %s %.*s: %.1f s | %s%sfirst byte at %.1f s, then %.0f KB in %.1f s (%.0f KB/s) | %s, HTTP/%s",
             method ? method : "?", ulen, r->url, s, extra, upload, first / 1e6, down / 1024.0, body_s,
             body_s > 0.05 ? down / 1024.0 / body_s : 0, conn,
             ver == CURL_HTTP_VERSION_2_0 ? "2" : ver == CURL_HTTP_VERSION_3 ? "3" : "1.1");
}

static void submit(req *r) {
    pthread_mutex_lock(&qlock);
    r->qnext = NULL;
    if (submit_tail) submit_tail->qnext = r;
    else submit_q = r;
    submit_tail = r;
    pthread_mutex_unlock(&qlock);
    curl_multi_wakeup(multi);
}

static void finish(req *r) { // network or cache thread: hand back to the main thread
    if (r->easy) {
        curl_multi_remove_handle(multi, r->easy);
        curl_easy_cleanup(r->easy);
        r->easy = NULL;
    }
    pthread_mutex_lock(&qlock);
    r->qnext = NULL;
    if (done_tail) done_tail->qnext = r;
    else done_q = r;
    done_tail = r;
    pthread_mutex_unlock(&qlock);
}

static bool is_aborted(req *r) {
    pthread_mutex_lock(&qlock);
    bool a = r->aborted;
    pthread_mutex_unlock(&qlock);
    return a;
}

// ---------------------------------------------------------------- cache thread

static pthread_mutex_t cache_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cache_cond = PTHREAD_COND_INITIALIZER;
static req *cache_q, *cache_tail;

static void cache_push(req *r) {
    pthread_mutex_lock(&cache_lock);
    r->qnext = NULL;
    if (cache_tail) cache_tail->qnext = r;
    else cache_q = r;
    cache_tail = r;
    pthread_cond_signal(&cache_cond);
    pthread_mutex_unlock(&cache_lock);
}

static void cache_job(req *r) {
    if (r->cache_store) { // a finished download: keep a copy, then deliver it
        if (!is_aborted(r)) cache_write(r->url, r->body.data, r->body.len);
        finish(r);
        return;
    }
    size_t len = 0;
    char *d = is_aborted(r) ? NULL : cache_read(r->url, &len);
    if (d || is_aborted(r)) {
        r->body.data = d;
        r->body.len = r->body.cap = d ? len : 0;
        r->from_cache = d != NULL;
        curl_easy_cleanup(r->easy); // never added to the multi handle
        r->easy = NULL;
        finish(r);
    } else {
        r->cache_checked = true;
        submit(r);
    }
}

// The old one-folder cache (<data>/http/) is deleted one file at a time while the cache thread has
// nothing else to do, starting a minute after launch so it stays out of the start-up's reads. A
// delete in that big folder is slow (0.52: other file opens waited ~50-100 ms behind them), so each
// one is timed and the next waits four times as long: at most ~20% of the memory card's time. Its
// entries are downloaded again as the game asks for them.
static DIR *legacy;
static char legacy_dir[512];
static double legacy_next;  // host_now_ms() when the next file may be deleted
static int legacy_count;
static double legacy_ms;    // time spent deleting

static void legacy_step(void) {
    double t0 = host_now_ms();
    if (t0 < legacy_next) return;
    struct dirent *e;
    do e = readdir(legacy);
    while (e && e->d_name[0] == '.');
    if (!e) {
        closedir(legacy);
        legacy = NULL;
        rmdir(legacy_dir);
        host_log("[net] old disk cache folder %s removed (%d files here, %.0f ms each)", legacy_dir, legacy_count,
                 legacy_count ? legacy_ms / legacy_count : 0);
        return;
    }
    char path[800];
    snprintf(path, sizeof path, "%s/%s", legacy_dir, e->d_name);
    remove(path);
    double took = host_now_ms() - t0;
    legacy_ms += took;
    if (++legacy_count % 500 == 0)
        host_log("[net] old disk cache: %d files deleted so far, %.0f ms each", legacy_count, legacy_ms / legacy_count);
    legacy_next = host_now_ms() + (took * 4 > 100 ? took * 4 : 100);
}

// The weekly pass over the cache (see CACHE_MAX_AGE), paced like legacy_step: one of the 256
// folders at a time while the cache thread is idle, from two minutes after launch, each step
// followed by a pause four times as long. <data>/http-cache/cleaned marks the last complete pass.
static int clean_dir = -1; // folder of the next step, -1 when no pass is running
static double clean_next;
static int clean_files, clean_deleted;
static double clean_mb, clean_kept_mb, clean_ms;

static void cache_clean_start(void) {
    char mark[600];
    snprintf(mark, sizeof mark, "%s/" CACHE_DIR "/cleaned", g_cfg.data_dir);
    struct stat st;
    if (stat(mark, &st) == 0 && time(NULL) - st.st_mtime < 7 * 24 * 3600) return;
    clean_dir = 0;
    clean_next = host_now_ms() + 120000;
}

static void cache_clean_step(void) {
    double t0 = host_now_ms();
    if (t0 < clean_next) return;
    char dir[600], path[700];
    snprintf(dir, sizeof dir, "%s/" CACHE_DIR "/%02x", g_cfg.data_dir, clean_dir);
    DIR *d = opendir(dir);
    time_t now = time(NULL);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st) != 0) continue;
        clean_files++;
        // a .tmp is a write that never finished
        bool tmp = strstr(e->d_name, ".tmp") != NULL;
        if (now - st.st_mtime > (tmp ? 24 * 3600 : CACHE_MAX_AGE) && remove(path) == 0)
            clean_deleted++, clean_mb += st.st_size / 1048576.0;
        else
            clean_kept_mb += st.st_size / 1048576.0;
    }
    if (d) closedir(d);
    double took = host_now_ms() - t0;
    clean_ms += took;
    clean_next = host_now_ms() + (took * 4 > 100 ? took * 4 : 100);
    if (++clean_dir < 256) return;
    clean_dir = -1;
    snprintf(path, sizeof path, "%s/" CACHE_DIR "/cleaned", g_cfg.data_dir);
    FILE *f = fopen(path, "w");
    if (f) fclose(f);
    host_log("[net] disk cache cleaned: %d of %d files deleted (%.1f MB) as unused for %d days, %.0f MB kept, in %.0f ms",
             clean_deleted, clean_files, clean_mb, CACHE_MAX_AGE / (24 * 3600), clean_kept_mb, clean_ms);
}

static void *cache_thread(void *arg) {
    (void)arg;
    plat_thread_setup("pkr_cache", 1, -5); // below the network thread, above image decoding
    snprintf(legacy_dir, sizeof legacy_dir, "%s/" LEGACY_CACHE_DIR, g_cfg.data_dir);
    legacy = opendir(legacy_dir);
    legacy_next = host_now_ms() + 60000;
    cache_clean_start();
    for (;;) {
        pthread_mutex_lock(&cache_lock);
        bool idle_work = legacy || clean_dir >= 0;
        if (!cache_q && idle_work) { // idle: wake when the next old file may go
            double wait = (legacy ? legacy_next : clean_next) - host_now_ms();
            if (wait < 1) wait = 1;
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            long long ns = ts.tv_nsec + (long long)(wait * 1e6);
            ts.tv_sec += (time_t)(ns / 1000000000LL);
            ts.tv_nsec = (long)(ns % 1000000000LL);
            pthread_cond_timedwait(&cache_cond, &cache_lock, &ts);
        }
        while (!cache_q && !legacy && clean_dir < 0) pthread_cond_wait(&cache_cond, &cache_lock);
        req *r = cache_q;
        if (r) {
            cache_q = r->qnext;
            if (!cache_q) cache_tail = NULL;
        }
        pthread_mutex_unlock(&cache_lock);
        if (r) cache_job(r);
        else if (legacy) legacy_step();
        else cache_clean_step();
    }
    return NULL;
}

static void cache_thread_start(void) {
    pthread_t t;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    if (pthread_create(&t, &attr, cache_thread, NULL) == 0) pthread_detach(t);
    else host_log("[net] could not start the cache thread");
    pthread_attr_destroy(&attr);
}

static void *net_thread(void *arg) {
    (void)arg;
    plat_thread_setup("pkr_net", 1, -10); // core 1: the audio decoder works on core 2
    req *inflight = NULL; // transfers in the multi handle
    for (;;) {
        pthread_mutex_lock(&qlock);
        req *jobs = submit_q;
        submit_q = submit_tail = NULL;
        pthread_mutex_unlock(&qlock);
        for (req *r = jobs, *next; r; r = next) {
            next = r->qnext;
            if (is_aborted(r)) {
                finish(r);
            } else if (r->local) {
                size_t len = 0;
                char *d = local_read(r->url, &len);
                r->local_status = d ? 200 : 404;
                r->body.data = d;
                r->body.len = r->body.cap = d ? len : 0;
                r->from_cache = true;
                finish(r);
            } else if (r->cacheable && !r->cache_checked) {
                cache_push(r); // comes back through submit() if there is no copy
            } else {
                curl_multi_add_handle(multi, r->easy);
                r->qnext = inflight;
                inflight = r;
            }
        }
        int running = 0;
        curl_multi_perform(multi, &running);
        CURLMsg *m;
        int left;
        while ((m = curl_multi_info_read(multi, &left))) {
            if (m->msg != CURLMSG_DONE) continue;
            req *r;
            curl_easy_getinfo(m->easy_handle, CURLINFO_PRIVATE, (char **)&r);
            char *fu = NULL;
            r->status = 0;
            curl_easy_getinfo(r->easy, CURLINFO_RESPONSE_CODE, &r->status);
            curl_easy_getinfo(r->easy, CURLINFO_EFFECTIVE_URL, &fu);
            r->error = m->data.result == CURLE_OK ? NULL : curl_easy_strerror(m->data.result);
            log_slow(r);
            if (r->error) {
                host_log("[net] %s failed: %s (%s)", r->url, r->error, r->errbuf);
                r->status = 0;
            }
            if (fu) r->final_url = strdup(fu);
            for (req **pp = &inflight; *pp; pp = &(*pp)->qnext)
                if (*pp == r) {
                    *pp = r->qnext;
                    break;
                }
            if (!r->error && r->status == 200 && r->cacheable && r->body.data && !is_aborted(r)) {
                curl_multi_remove_handle(multi, r->easy);
                curl_easy_cleanup(r->easy);
                r->easy = NULL;
                r->cache_store = true;
                cache_push(r); // written to the disk cache, then handed back
            } else {
                finish(r);
            }
        }
        // Aborted transfers stop now.
        for (req **pp = &inflight; *pp;) {
            req *r = *pp;
            if (is_aborted(r)) {
                *pp = r->qnext;
                finish(r);
            } else {
                pp = &r->qnext;
            }
        }
        // Sleep until a socket is ready, a request is submitted (curl_multi_wakeup) or a timer runs.
        curl_multi_poll(multi, NULL, 0, inflight ? 100 : 1000, NULL);
    }
    return NULL;
}

static void net_thread_start(void) {
    pthread_t t;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024); // TLS, inflate, zip reads
    if (pthread_create(&t, &attr, net_thread, NULL) == 0) pthread_detach(t);
    else host_log("[net] could not start the network thread");
    pthread_attr_destroy(&attr);
}

// ---------------------------------------------------------------- JS API

// http(method, url, headers: [k, v, ...], body: string|ArrayBuffer|TypedArray|null, callback) -> id
// callback(status, headersText, ArrayBuffer body, error|null, finalURL)
static JSValue n_http(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    const char *method = JS_ToCString(ctx, argv[0]);
    const char *url = JS_ToCString(ctx, argv[1]);
    if (!method || !url) {
        JS_FreeCString(ctx, method);
        JS_FreeCString(ctx, url);
        return JS_EXCEPTION;
    }
    req *r = calloc(1, sizeof *r);
    r->id = next_id++;
    snprintf(r->url, sizeof r->url, "%s", url);
    r->callback = JS_DupValue(ctx, argv[4]);
    r->cacheable = is_cacheable(method, url);
    r->next = reqs;
    reqs = r;

    if (net_is_local(url)) { // read by the network thread
        r->local = true;
        r->cacheable = false;
        submit(r);
        JS_FreeCString(ctx, method);
        JS_FreeCString(ctx, url);
        return JS_NewInt32(ctx, r->id);
    }

    // The network thread tries the disk cache first (cacheable GETs) and only then the network.
    CURL *e = r->easy = make_easy(url);
    curl_easy_setopt(e, CURLOPT_ERRORBUFFER, r->errbuf);
    bool has_origin = false, has_referer = false;
    uint32_t nh = 0;
    JSValue lenv = JS_GetPropertyStr(ctx, argv[2], "length");
    JS_ToUint32(ctx, &nh, lenv);
    JS_FreeValue(ctx, lenv);
    for (uint32_t i = 0; i + 1 < nh; i += 2) {
        JSValue kv = JS_GetPropertyUint32(ctx, argv[2], i), vv = JS_GetPropertyUint32(ctx, argv[2], i + 1);
        const char *k = JS_ToCString(ctx, kv), *v = JS_ToCString(ctx, vv);
        if (k && v) {
            char line[8192];
            snprintf(line, sizeof line, "%s: %s", k, v);
            r->headers = curl_slist_append(r->headers, line);
            if (!strcasecmp(k, "origin")) has_origin = true;
            if (!strcasecmp(k, "referer")) has_referer = true;
        }
        JS_FreeCString(ctx, k);
        JS_FreeCString(ctx, v);
        JS_FreeValue(ctx, kv);
        JS_FreeValue(ctx, vv);
    }
    r->headers = default_headers(r->headers, method, url, has_origin, has_referer);
    curl_easy_setopt(e, CURLOPT_HTTPHEADER, r->headers);
    curl_easy_setopt(e, CURLOPT_CUSTOMREQUEST, method);
    if (!strcmp(method, "HEAD")) curl_easy_setopt(e, CURLOPT_NOBODY, 1L);

    if (!JS_IsNull(argv[3]) && !JS_IsUndefined(argv[3])) {
        size_t blen = 0;
        const uint8_t *bp = NULL;
        const char *str = NULL;
        size_t off, tlen, bpe;
        if (JS_IsString(argv[3])) {
            str = JS_ToCStringLen(ctx, &blen, argv[3]);
            bp = (const uint8_t *)str;
        } else if ((bp = JS_GetArrayBuffer(ctx, &blen, argv[3])) == NULL) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            JSValue ab = JS_GetTypedArrayBuffer(ctx, argv[3], &off, &tlen, &bpe);
            if (!JS_IsException(ab)) {
                size_t total;
                uint8_t *p = JS_GetArrayBuffer(ctx, &total, ab);
                if (p) {
                    bp = p + off;
                    blen = tlen;
                }
                JS_FreeValue(ctx, ab);
            } else {
                JS_FreeValue(ctx, JS_GetException(ctx));
            }
        }
        if (bp) {
            r->upload = malloc(blen + 1);
            memcpy(r->upload, bp, blen);
            curl_easy_setopt(e, CURLOPT_POSTFIELDSIZE, (long)blen);
            curl_easy_setopt(e, CURLOPT_POSTFIELDS, r->upload);
        }
        JS_FreeCString(ctx, str);
    }
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_write_body);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, r);
    curl_easy_setopt(e, CURLOPT_HEADERFUNCTION, on_write);
    curl_easy_setopt(e, CURLOPT_HEADERDATA, &r->resp_headers);
    curl_easy_setopt(e, CURLOPT_PRIVATE, r);
    submit(r);
    JS_FreeCString(ctx, method);
    JS_FreeCString(ctx, url);
    return JS_NewInt32(ctx, r->id);
}

// ArrayBuffer storage callback: size 0 frees, otherwise (re)allocates.
static void *ab_realloc(JSRuntime *rt, void *opaque, void *ptr, size_t size) {
    if (!size) {
        free(ptr);
        return NULL;
    }
    return realloc(ptr, size);
}

// ---------------------------------------------------------------- server time
// The console's clock can be hours off (wrong time zone setting). The game stamps saves with
// Date.now() and prefers a local save copy whose stamp is newer than the server's, so a clock that
// runs ahead could let an old local copy win over newer progress. The first response from a server
// tells the real time (its Date header); js/core.js corrects Date by the difference.
static double clock_offset_ms;
static bool clock_known;

static void note_server_date(const char *hdrs) {
    if (clock_known) return;
    const char *p = NULL;
    for (const char *q = hdrs; *q; q++)
        if (q[0] == '\n' && (q[1] == 'd' || q[1] == 'D') && !strncasecmp(q + 1, "date:", 5)) {
            p = q + 6;
            break;
        }
    if (!p) return;
    while (*p == ' ') p++;
    int d, y, H, M, S;
    char mon[4] = "";
    if (sscanf(p, "%*3s, %d %3s %d %d:%d:%d", &d, mon, &y, &H, &M, &S) != 6) return; // "Thu, 15 Oct 2026 07:21:40 GMT"
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char *f = strstr(months, mon);
    if (!f || strlen(mon) != 3) return;
    int m = (int)(f - months) / 3 + 1;
    // Days since 1970-01-01 (H. Hinnant's days_from_civil).
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    long yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy, days = era * 146097 + doe - 719468;
    double server_ms = ((double)days * 86400 + H * 3600 + M * 60 + S) * 1000.0 + 500;
    struct timeval tv;
    gettimeofday(&tv, NULL);
    double off = server_ms - (tv.tv_sec * 1000.0 + tv.tv_usec / 1000.0);
    clock_known = true;
    if (fabs(off) < 30000) return; // within the header's precision: the clock is fine
    // whole milliseconds, as Date.now() gives: PokeRogue's server rejects a save whose timestamp
    // has a fraction (log220: "cannot unmarshal number 1793852076922.301 ... of type int")
    clock_offset_ms = round(off);
    host_log("[clock] the console's clock is off by %.2f hours; the game uses the server's time", off / 3600000.0);
}

double net_clock_offset_ms(void) { return clock_offset_ms; }

static void deliver(JSContext *ctx, req *r, long status, const char *error, const char *final_url) {
    n_done++;
    n_bytes += r->body.len;
    if (!r->from_cache) stat_wire_mb += r->body.len / 1048576.0;
    if (r->body.len > 1024 * 1024)
        host_log("[net] large response: %s (%lu KB)", r->url, (unsigned long)(r->body.len / 1024));
    // Keep only the last response's headers (redirects produce several blocks).
    const char *hdrs = r->resp_headers.data ? r->resp_headers.data : "";
    if (!r->from_cache && status > 0) note_server_date(hdrs);
    const char *last = hdrs, *p = hdrs;
    while ((p = strstr(p, "\r\nHTTP/"))) last = p += 2;
    JSValue args[5];
    args[0] = JS_NewInt32(ctx, (int)status);
    args[1] = JS_NewString(ctx, last);
    if (r->body.data) {
        args[2] = JS_NewArrayBuffer(ctx, (uint8_t *)r->body.data, r->body.len, 0, ab_realloc, NULL, false);
        r->body.data = NULL;
    } else {
        args[2] = JS_NewArrayBufferCopy(ctx, (const uint8_t *)"", 0);
    }
    args[3] = error ? JS_NewString(ctx, error) : JS_NULL;
    args[4] = JS_NewString(ctx, final_url ? final_url : r->url);
    JSValue ret = JS_Call(ctx, r->callback, JS_UNDEFINED, 5, args);
    if (JS_IsException(ret)) host_report_exception(ctx);
    JS_FreeValue(ctx, ret);
    for (int i = 0; i < 5; i++) JS_FreeValue(ctx, args[i]);
}

// Main thread, for requests that came back from the network thread (or were never submitted).
static void req_free(JSContext *ctx, req *r) {
    for (req **pp = &reqs; *pp; pp = &(*pp)->next) {
        if (*pp == r) {
            *pp = r->next;
            break;
        }
    }
    if (r->easy) curl_easy_cleanup(r->easy);
    free(r->final_url);
    curl_slist_free_all(r->headers);
    free(r->body.data);
    free(r->resp_headers.data);
    free(r->upload);
    JS_FreeValue(ctx, r->callback);
    free(r);
}

// Transfers run on the network thread now; kept for the JS interrupt handler's call.
void net_pump(void) {}

// Hands finished requests to JS. Cache hits and offline-game files at most ~8 ms worth per frame:
// the game handles each response right away (decoding images among other things), and hundreds at
// once would freeze the screen. Network responses are always delivered.
void net_poll(JSContext *ctx) {
    pthread_mutex_lock(&qlock);
    req *list = done_q;
    done_q = done_tail = NULL;
    pthread_mutex_unlock(&qlock);
    double t0 = host_now_ms();
    req *keep = NULL, *keep_tail = NULL;
    for (req *r = list, *next; r; r = next) {
        next = r->qnext;
        bool aborted;
        pthread_mutex_lock(&qlock);
        aborted = r->aborted;
        pthread_mutex_unlock(&qlock);
        if (aborted) {
            req_free(ctx, r);
            continue;
        }
        if (r->from_cache && host_now_ms() - t0 > 8) { // later frame
            r->qnext = NULL;
            if (keep_tail) keep_tail->qnext = r;
            else keep = r;
            keep_tail = r;
            continue;
        }
        if (r->from_cache) {
            if (r->local_status == 404) {
                static const char not_found[] = "HTTP/1.1 404 Not Found\r\n\r\n";
                buf_add(&r->resp_headers, not_found, sizeof not_found - 1);
                deliver(ctx, r, 404, NULL, NULL);
            } else {
                static const char cached[] = "HTTP/1.1 200 OK\r\nx-runtime-cache: hit\r\n\r\n";
                buf_add(&r->resp_headers, cached, sizeof cached - 1);
                n_cache_hits++;
                deliver(ctx, r, 200, NULL, NULL);
            }
        } else {
            deliver(ctx, r, r->status, r->error, r->final_url);
        }
        req_free(ctx, r);
    }
    if (keep) { // back to the front of the queue, in order
        pthread_mutex_lock(&qlock);
        keep_tail->qnext = done_q;
        done_q = keep;
        if (!done_tail) done_tail = keep_tail;
        pthread_mutex_unlock(&qlock);
    }
}

void net_stats(char *out, size_t n) {
    int pending = 0;
    for (req *r = reqs; r; r = r->next) pending++;
    snprintf(out, n, "%d requests done (%d from cache, %.1f MB, %.1f MB over the network), %d pending | disk cache: %d reads, %.1f MB, %.0f ms",
             n_done, n_cache_hits, n_bytes / 1048576.0, stat_wire_mb, pending, stat_cache_n, stat_cache_mb, stat_cache_ms);
    stat_cache_n = 0, stat_cache_ms = stat_cache_mb = 0;
}

// The request is freed when the network thread hands it back; no callback is made.
static JSValue n_http_abort(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    int id = 0;
    JS_ToInt32(ctx, &id, argv[0]);
    for (req *r = reqs; r; r = r->next) {
        if (r->id == id) {
            pthread_mutex_lock(&qlock);
            r->aborted = true;
            pthread_mutex_unlock(&qlock);
            curl_multi_wakeup(multi);
            break;
        }
    }
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry net_funcs[] = {
    JS_CFUNC_DEF("http", 5, n_http),
    JS_CFUNC_DEF("httpAbort", 1, n_http_abort),
};

void net_register(JSContext *ctx, JSValue native) {
    JS_SetPropertyFunctionList(ctx, native, net_funcs, sizeof net_funcs / sizeof *net_funcs);
}
