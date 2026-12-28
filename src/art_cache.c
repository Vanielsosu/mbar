/* art_cache.c — bounded LRU decoded artwork cache and async HTTP(S) fetcher.
 *
 * Local `file://` / absolute paths are decoded via render_image_load() into a
 * bounded LRU cairo_surface_t cache (32 entries, 16 MiB). Remote `http://` and
 * `https://` URLs are fetched via fork()+execlp("curl", ...) with no shell,
 * --proto =http,https, timeout and size caps into a bounded disk cache
 * ($XDG_CACHE_HOME/mbar/art or $HOME/.cache/mbar/art or /tmp/mbar-mpris-art,
 * max 64 files). */

#include "art_cache.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "core/bytebuf.h"
#include "core/vec.h"
#include "log.h"
#include "render.h"
#include "version.h"

extern char **environ;

#define ART_LRU_MAX_ENTRIES   32
#define ART_LRU_MAX_BYTES     (16u * 1024u * 1024u)
#define ART_NEG_MAX_ENTRIES   32
#define ART_NEG_TTL_MS        60000
#define ART_DISK_MAX_FILES    64
#define ART_MAX_FILE_BYTES    (4u * 1024u * 1024u)
#define ART_MAX_JOBS          4
#define ART_MAX_WAITERS       8
#define ART_URI_MAX           1024
#define ART_DATA_URI_MAX      (512u * 1024u)
#define ART_KEY_LEN           33
#define ART_PATH_MAX          1200

typedef struct ArtEntry {
    struct ArtEntry *prev; /* toward MRU */
    struct ArtEntry *next; /* toward LRU */
    char key[ART_KEY_LEN];
    int w, h;
    cairo_surface_t *surface;
    size_t bytes;
} ArtEntry;

typedef struct {
    char key[ART_KEY_LEN];
    long long expires_ms;
} ArtNegEntry;

typedef struct {
    void (*fn)(void *ud);
    void *ud;
} ArtWaiter;

typedef struct {
    bool active;
    char uri[ART_URI_MAX];
    char cache_path[ART_PATH_MAX];
    int fd;
    pid_t pid;
    ByteBuf buf;
    ArtWaiter waiters[ART_MAX_WAITERS];
    int nwaiters;
} ArtJob;

static struct {
    ArtEntry *head;
    ArtEntry *tail;
    int count;
    size_t bytes;
    ArtNegEntry neg[ART_NEG_MAX_ENTRIES];
    int neg_next;
    ArtJob jobs[ART_MAX_JOBS];
} g_art;

/* ------------------------------------------------------------------ */
/* Hashing, cache directory & URI helpers                              */
/* ------------------------------------------------------------------ */

static void hash_url_hex(const char *url, char out[33]) {
    uint64_t h1 = 14695981039346656037ULL;
    uint64_t h2 = 1099511628211ULL ^ 0x9e3779b97f4a7c15ULL;
    for (const unsigned char *p = (const unsigned char *)url; *p; p++) {
        h1 ^= (uint64_t)*p;
        h1 *= 1099511628211ULL;
        h2 ^= (uint64_t)*p + 0x55u;
        h2 *= 14029467366897019727ULL;
    }
    snprintf(out, 33, "%016llx%016llx",
             (unsigned long long)h1, (unsigned long long)h2);
}

static bool ensure_dir_recursive(const char *dir) {
    char tmp[ART_PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", dir);
    size_t len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0700) != 0 && errno != EEXIST) return false;
            *p = '/';
        }
    }
    return mkdir(tmp, 0700) == 0 || errno == EEXIST;
}

static bool art_cache_dir(char *out, size_t outlen) {
    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0] == '/') {
        snprintf(out, outlen, "%s/mbar/art", xdg);
    } else if (home && home[0] == '/') {
        snprintf(out, outlen, "%s/.cache/mbar/art", home);
    } else {
        snprintf(out, outlen, "/tmp/mbar-mpris-art");
    }
    return ensure_dir_recursive(out);
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool decode_file_uri(const char *uri, char *out, size_t outlen) {
    const char *src = uri;
    if (strncmp(uri, "file://localhost/", 17) == 0) {
        src = uri + 16; /* keep leading '/' */
    } else if (strncmp(uri, "file://", 7) == 0) {
        src = uri + 7;
        if (src[0] != '/') return false;
    } else if (uri[0] != '/') {
        return false;
    }
    size_t o = 0;
    for (const char *p = src; *p && o + 1 < outlen; p++) {
        if (*p == '%' && p[1] && p[2]) {
            int hi = hex_val(p[1]);
            int lo = hex_val(p[2]);
            if (hi >= 0 && lo >= 0) {
                unsigned char ch = (unsigned char)((hi << 4) | lo);
                if (ch == 0) return false;
                out[o++] = (char)ch;
                p += 2;
                continue;
            }
        }
        out[o++] = *p;
    }
    out[o] = '\0';
    return o > 0 && out[0] == '/';
}

static bool is_http_uri(const char *uri) {
    return strncmp(uri, "http://", 7) == 0 ||
           strncmp(uri, "https://", 8) == 0;
}

static bool is_data_image_uri(const char *uri) {
    return strncasecmp(uri, "data:image/", 11) == 0;
}

static int b64_val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

/* Decode a `data:image/<type>;base64,<payload>` URI into a newly malloc'd
 * buffer. Returns true on success (caller frees *out_buf). */
static bool decode_data_image_uri(const char *uri,
                                  unsigned char **out_buf, size_t *out_len) {
    if (!uri || !out_buf || !out_len) return false;
    *out_buf = NULL;
    *out_len = 0;
    if (!is_data_image_uri(uri)) return false;

    const char *comma = strchr(uri, ',');
    if (!comma || (size_t)(comma - uri) > 128) return false;
    /* Header before ',' must end with ";base64" (case-insensitive). */
    if ((size_t)(comma - uri) < 11 + 7 ||
        strncasecmp(comma - 7, ";base64", 7) != 0) {
        return false;
    }

    const char *p = comma + 1;
    size_t in_len = strlen(p);
    if (in_len == 0) return false;
    size_t max_out = (in_len / 4 + 1) * 3;
    if (max_out > ART_MAX_FILE_BYTES) return false;

    unsigned char *buf = malloc(max_out ? max_out : 1);
    if (!buf) return false;

    size_t o = 0;
    unsigned int accum = 0;
    int bits = 0;
    bool saw_pad = false;
    for (; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        if (c == '=') {
            saw_pad = true;
            continue;
        }
        if (saw_pad) {
            free(buf);
            return false;
        }
        int v = b64_val(c);
        if (v < 0) {
            free(buf);
            return false;
        }
        accum = (accum << 6) | (unsigned int)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o >= max_out) {
                free(buf);
                return false;
            }
            buf[o++] = (unsigned char)((accum >> bits) & 0xFFu);
        }
    }
    if (o == 0) {
        free(buf);
        return false;
    }
    *out_buf = buf;
    *out_len = o;
    return true;
}

static bool regular_file_exists(const char *path) {
    struct stat st;
    return path && path[0] && stat(path, &st) == 0 &&
           S_ISREG(st.st_mode) && st.st_size > 0;
}

/* ------------------------------------------------------------------ */
/* Disk cache pruning                                                  */
/* ------------------------------------------------------------------ */

typedef struct {
    char path[ART_PATH_MAX];
    time_t mtime;
} DiskFile;

static int disk_file_cmp(const void *a, const void *b) {
    const DiskFile *fa = a, *fb = b;
    if (fa->mtime < fb->mtime) return -1;
    if (fa->mtime > fb->mtime) return 1;
    return 0;
}

static void prune_disk_cache(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    DiskFile *files = NULL;
    int n = 0, cap = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (strstr(de->d_name, ".tmp.") != NULL) continue;
        char full[ART_PATH_MAX];
        int wr = snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
        if (wr < 0 || (size_t)wr >= sizeof(full)) continue;
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (!VEC_GROW(files, cap, n + 1, 64)) break;
        snprintf(files[n].path, sizeof(files[n].path), "%s", full);
        files[n].mtime = st.st_mtime;
        n++;
    }
    closedir(d);
    if (n > ART_DISK_MAX_FILES) {
        qsort(files, (size_t)n, sizeof(*files), disk_file_cmp);
        for (int i = 0; i < n - ART_DISK_MAX_FILES; i++)
            unlink(files[i].path);
    }
    free(files);
}

/* ------------------------------------------------------------------ */
/* In-memory LRU + negative cache                                      */
/* ------------------------------------------------------------------ */

static void lru_unlink(ArtEntry *e) {
    if (e->prev) e->prev->next = e->next;
    else if (g_art.head == e) g_art.head = e->next;
    if (e->next) e->next->prev = e->prev;
    else if (g_art.tail == e) g_art.tail = e->prev;
    e->prev = e->next = NULL;
}

static void lru_push_front(ArtEntry *e) {
    e->prev = NULL;
    e->next = g_art.head;
    if (g_art.head) g_art.head->prev = e;
    else g_art.tail = e;
    g_art.head = e;
}

static void lru_free_entry(ArtEntry *e) {
    lru_unlink(e);
    if (e->surface) cairo_surface_destroy(e->surface);
    if (g_art.bytes >= e->bytes) g_art.bytes -= e->bytes;
    else g_art.bytes = 0;
    if (g_art.count > 0) g_art.count--;
    free(e);
}

static ArtEntry *lru_find(const char *key, int w, int h) {
    for (ArtEntry *e = g_art.head; e; e = e->next) {
        if (e->w == w && e->h == h && strcmp(e->key, key) == 0)
            return e;
    }
    return NULL;
}

static void lru_put(const char *key, int w, int h, cairo_surface_t *surf) {
    if (!surf || cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) return;
    int stride = cairo_image_surface_get_stride(surf);
    int sh = cairo_image_surface_get_height(surf);
    if (stride <= 0 || sh <= 0) return;
    size_t bytes = (size_t)stride * (size_t)sh;
    if (bytes > ART_LRU_MAX_BYTES) return;

    ArtEntry *e = lru_find(key, w, h);
    if (e) {
        lru_unlink(e);
        if (g_art.bytes >= e->bytes) g_art.bytes -= e->bytes;
        cairo_surface_destroy(e->surface);
        e->surface = cairo_surface_reference(surf);
        e->bytes = bytes;
        g_art.bytes += bytes;
        lru_push_front(e);
    } else {
        e = calloc(1, sizeof(*e));
        if (!e) return;
        snprintf(e->key, sizeof(e->key), "%s", key);
        e->w = w;
        e->h = h;
        e->surface = cairo_surface_reference(surf);
        e->bytes = bytes;
        lru_push_front(e);
        g_art.count++;
        g_art.bytes += bytes;
    }
    while (g_art.tail &&
           (g_art.count > ART_LRU_MAX_ENTRIES || g_art.bytes > ART_LRU_MAX_BYTES)) {
        lru_free_entry(g_art.tail);
    }
}

static bool neg_is_hit(const char *key, long long now_ms) {
    for (int i = 0; i < ART_NEG_MAX_ENTRIES; i++) {
        if (g_art.neg[i].key[0] &&
            strcmp(g_art.neg[i].key, key) == 0 &&
            now_ms < g_art.neg[i].expires_ms) {
            return true;
        }
    }
    return false;
}

static void neg_put(const char *key, long long now_ms) {
    int idx = -1;
    for (int i = 0; i < ART_NEG_MAX_ENTRIES; i++) {
        if (g_art.neg[i].key[0] && strcmp(g_art.neg[i].key, key) == 0) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        idx = g_art.neg_next;
        g_art.neg_next = (g_art.neg_next + 1) % ART_NEG_MAX_ENTRIES;
    }
    snprintf(g_art.neg[idx].key, sizeof(g_art.neg[idx].key), "%s", key);
    g_art.neg[idx].expires_ms = now_ms + ART_NEG_TTL_MS;
}

/* ------------------------------------------------------------------ */
/* Async curl download jobs                                            */
/* ------------------------------------------------------------------ */

static void job_add_waiter(ArtJob *j, void (*on_ready)(void *ud), void *ud) {
    if (!on_ready) return;
    for (int i = 0; i < j->nwaiters; i++) {
        if (j->waiters[i].fn == on_ready && j->waiters[i].ud == ud) return;
    }
    if (j->nwaiters < ART_MAX_WAITERS) {
        j->waiters[j->nwaiters].fn = on_ready;
        j->waiters[j->nwaiters].ud = ud;
        j->nwaiters++;
    }
}

static void job_close(ArtJob *j, bool kill_child) {
    if (j->fd >= 0) {
        close(j->fd);
        j->fd = -1;
    }
    if (j->pid > 0) {
        if (kill_child) kill(j->pid, SIGTERM);
        j->pid = -1;
    }
    bytebuf_free(&j->buf);
    j->active = false;
    j->uri[0] = '\0';
    j->cache_path[0] = '\0';
    j->nwaiters = 0;
}

static void start_download(const char *uri, const char *cache_path,
                           void (*on_ready)(void *ud), void *ud) {
    /* Deduplicate against an already running job for this URL. */
    for (int i = 0; i < ART_MAX_JOBS; i++) {
        if (g_art.jobs[i].active && strcmp(g_art.jobs[i].uri, uri) == 0) {
            job_add_waiter(&g_art.jobs[i], on_ready, ud);
            return;
        }
    }
    int slot = -1;
    for (int i = 0; i < ART_MAX_JOBS; i++) {
        if (!g_art.jobs[i].active) { slot = i; break; }
    }
    if (slot < 0) return;

    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) return;

    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    if (posix_spawn_file_actions_init(&fa) != 0) {
        close(pfd[0]);
        close(pfd[1]);
        return;
    }
    if (posix_spawnattr_init(&attr) != 0) {
        posix_spawn_file_actions_destroy(&fa);
        close(pfd[0]);
        close(pfd[1]);
        return;
    }

    posix_spawn_file_actions_addclose(&fa, pfd[0]);
    if (pfd[1] != STDOUT_FILENO) {
        posix_spawn_file_actions_adddup2(&fa, pfd[1], STDOUT_FILENO);
        posix_spawn_file_actions_addclose(&fa, pfd[1]);
    }
    posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    sigset_t empty, dfl;
    sigemptyset(&empty);
    sigemptyset(&dfl);
    sigaddset(&dfl, SIGCHLD);
    sigaddset(&dfl, SIGINT);
    sigaddset(&dfl, SIGTERM);
    sigaddset(&dfl, SIGHUP);
    sigaddset(&dfl, SIGUSR1);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    posix_spawnattr_setsigmask(&attr, &empty);
    posix_spawnattr_setsigdefault(&attr, &dfl);

    char *const argv[] = {
        "curl", "-sfL",
        "-A", "mbar/" MBAR_VERSION,
        "--proto", "=http,https",
        "--proto-redir", "=http,https",
        "--max-time", "8",
        "--max-filesize", "4194304",
        "--", (char *)uri, NULL
    };

    pid_t pid = -1;
    int rc = posix_spawnp(&pid, "curl", &fa, &attr, argv, environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        char neg_key[ART_KEY_LEN];
        hash_url_hex(uri, neg_key);
        neg_put(neg_key, render_now_ms());
        log_warn("art_cache: posix_spawnp(curl) failed for %s: %s\n",
                 uri, strerror(rc));
        close(pfd[0]);
        close(pfd[1]);
        return;
    }
    close(pfd[1]);
    int flags = fcntl(pfd[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pfd[0], F_SETFL, flags | O_NONBLOCK);

    ArtJob *j = &g_art.jobs[slot];
    memset(j, 0, sizeof(*j));
    j->active = true;
    j->fd = pfd[0];
    j->pid = pid;
    bytebuf_init(&j->buf);
    snprintf(j->uri, sizeof(j->uri), "%s", uri);
    snprintf(j->cache_path, sizeof(j->cache_path), "%s", cache_path);
    job_add_waiter(j, on_ready, ud);
}

static bool write_all(int fd, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n > 0) {
            off += (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

static void finish_job(ArtJob *j, bool overflow) {
    bool ok = false;
    char dir[ART_PATH_MAX] = "";
    char uri_copy[ART_URI_MAX];
    snprintf(uri_copy, sizeof(uri_copy), "%s", j->uri);

    if (!overflow && j->buf.len > 0 && j->cache_path[0]) {
        char tmp_path[ART_PATH_MAX + 32];
        snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld",
                 j->cache_path, (long)getpid());
        int out_fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (out_fd >= 0) {
            bool w_ok = write_all(out_fd, bytebuf_cstr(&j->buf), j->buf.len);
            close(out_fd);
            if (w_ok && rename(tmp_path, j->cache_path) == 0) {
                /* Verify it is a decodable image before caching permanently. */
                cairo_surface_t *probe = render_image_load(
                    j->cache_path, 32, 32, RENDER_MODE_FILL);
                if (probe) {
                    cairo_surface_destroy(probe);
                    ok = true;
                    snprintf(dir, sizeof(dir), "%s", j->cache_path);
                    char *sl = strrchr(dir, '/');
                    if (sl) {
                        *sl = '\0';
                        prune_disk_cache(dir);
                    }
                } else {
                    log_warn("art_cache: failed to decode downloaded artwork for %s "
                             "(%zu bytes; missing webp-pixbuf-loader?)\n",
                             uri_copy, j->buf.len);
                    unlink(j->cache_path);
                }
            } else {
                unlink(tmp_path);
            }
        }
    } else if (overflow) {
        log_warn("art_cache: download aborted/oversized for %s\n", uri_copy);
    } else if (j->buf.len == 0) {
        log_warn("art_cache: empty download response for %s\n", uri_copy);
    }
    if (!ok) {
        char neg_key[ART_KEY_LEN];
        hash_url_hex(uri_copy, neg_key);
        neg_put(neg_key, render_now_ms());
    }

    ArtWaiter waiters[ART_MAX_WAITERS];
    int nw = j->nwaiters;
    if (nw > ART_MAX_WAITERS) nw = ART_MAX_WAITERS;
    memcpy(waiters, j->waiters, (size_t)nw * sizeof(*waiters));
    job_close(j, overflow);

    if (ok) {
        for (int i = 0; i < nw; i++) {
            if (waiters[i].fn) waiters[i].fn(waiters[i].ud);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

cairo_surface_t *art_cache_get(const char *uri, int target_w, int target_h,
                               void (*on_ready)(void *ud), void *ud) {
    if (!uri || !uri[0] || target_w <= 0 || target_h <= 0) return NULL;
    bool is_data = is_data_image_uri(uri);
    size_t uri_len = strlen(uri);
    if (is_data) {
        if (uri_len > ART_DATA_URI_MAX) {
            log_warn("art_cache: data:image URI exceeds %u-byte limit (%zu bytes)\n",
                     (unsigned)ART_DATA_URI_MAX, uri_len);
            return NULL;
        }
    } else if (uri_len >= ART_URI_MAX) {
        return NULL;
    }
    if (target_w > 512) target_w = 512;
    if (target_h > 512) target_h = 512;

    char key[ART_KEY_LEN];
    hash_url_hex(uri, key);

    ArtEntry *hit = lru_find(key, target_w, target_h);
    if (hit && hit->surface) {
        if (g_art.head != hit) {
            lru_unlink(hit);
            lru_push_front(hit);
        }
        return cairo_surface_reference(hit->surface);
    }

    long long now = render_now_ms();
    if (neg_is_hit(key, now)) return NULL;

    if (is_data) {
        unsigned char *raw = NULL;
        size_t raw_len = 0;
        if (!decode_data_image_uri(uri, &raw, &raw_len)) {
            log_warn("art_cache: invalid base64 data:image URI (%zu bytes)\n",
                     uri_len);
            neg_put(key, now);
            return NULL;
        }
        cairo_surface_t *s = render_image_load_bytes(
            raw, raw_len, target_w, target_h, RENDER_MODE_FILL);
        free(raw);
        if (!s) {
            log_warn("art_cache: failed to decode data:image payload (%zu bytes)\n",
                     raw_len);
            neg_put(key, now);
            return NULL;
        }
        lru_put(key, target_w, target_h, s);
        return s;
    }

    if (is_http_uri(uri)) {
        char dir[ART_PATH_MAX];
        if (!art_cache_dir(dir, sizeof(dir))) return NULL;
        char path[ART_PATH_MAX];
        int wr = snprintf(path, sizeof(path), "%s/%s", dir, key);
        if (wr < 0 || (size_t)wr >= sizeof(path)) return NULL;
        if (regular_file_exists(path)) {
            cairo_surface_t *s = render_image_load(path, target_w, target_h,
                                                   RENDER_MODE_FILL);
            if (s) {
                lru_put(key, target_w, target_h, s);
                return s;
            }
            log_warn("art_cache: cached file failed decode for %s; evicting\n", uri);
            unlink(path);
            neg_put(key, now);
            return NULL;
        }
        start_download(uri, path, on_ready, ud);
        return NULL;
    }

    char local[ART_PATH_MAX];
    if (!decode_file_uri(uri, local, sizeof(local))) return NULL;
    if (!regular_file_exists(local)) {
        neg_put(key, now);
        return NULL;
    }
    cairo_surface_t *s = render_image_load(local, target_w, target_h,
                                           RENDER_MODE_FILL);
    if (!s) {
        log_warn("art_cache: failed to decode local artwork %s\n", local);
        neg_put(key, now);
        return NULL;
    }
    lru_put(key, target_w, target_h, s);
    return s;
}

void art_cache_cancel_user(void *ud) {
    if (!ud) return;
    for (int i = 0; i < ART_MAX_JOBS; i++) {
        ArtJob *j = &g_art.jobs[i];
        if (!j->active) continue;
        int dst = 0;
        for (int w = 0; w < j->nwaiters; w++) {
            if (j->waiters[w].ud != ud) j->waiters[dst++] = j->waiters[w];
        }
        j->nwaiters = dst;
    }
}

int art_cache_poll_fds(struct pollfd *fds, int start, int max) {
    if (!fds || max <= 0) return 0;
    int added = 0;
    for (int i = 0; i < ART_MAX_JOBS && added < max; i++) {
        if (!g_art.jobs[i].active || g_art.jobs[i].fd < 0) continue;
        fds[start + added].fd = g_art.jobs[i].fd;
        fds[start + added].events = POLLIN;
        fds[start + added].revents = 0;
        added++;
    }
    return added;
}

bool art_cache_handle_fd(int fd, short revents) {
    if (fd < 0) return false;
    (void)revents;
    for (int i = 0; i < ART_MAX_JOBS; i++) {
        ArtJob *j = &g_art.jobs[i];
        if (!j->active || j->fd != fd) continue;
        char tmp[4096];
        bool eof = false;
        bool overflow = false;
        while (j->buf.len < ART_MAX_FILE_BYTES) {
            size_t room = ART_MAX_FILE_BYTES - j->buf.len;
            size_t want = room < sizeof(tmp) ? room : sizeof(tmp);
            ssize_t n = read(j->fd, tmp, want);
            if (n > 0) {
                if (!bytebuf_append_capped(&j->buf, tmp, (size_t)n,
                                           ART_MAX_FILE_BYTES)) {
                    overflow = true;
                    eof = true;
                    break;
                }
            } else if (n == 0) {
                eof = true;
                break;
            } else if (errno == EINTR) {
                continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            } else {
                overflow = true;
                eof = true;
                break;
            }
        }
        if (!eof && j->buf.len >= ART_MAX_FILE_BYTES) {
            overflow = true;
            eof = true;
        }
        if (eof) finish_job(j, overflow);
        return true;
    }
    return false;
}

void art_cache_shutdown(void) {
    for (int i = 0; i < ART_MAX_JOBS; i++) {
        if (g_art.jobs[i].active) job_close(&g_art.jobs[i], true);
    }
    while (g_art.head) lru_free_entry(g_art.head);
    memset(&g_art.neg, 0, sizeof(g_art.neg));
    g_art.neg_next = 0;
}
