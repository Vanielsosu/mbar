#include "mango_ipc.h"
#include "platform/backend.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

struct Ipc {
    int fd;
    char path[108];
};

/* ------------------------------------------------------------------ */
/* Connection                                                          */
/* ------------------------------------------------------------------ */

/* Open a fresh connection to the compositor socket. MangoWM closes the
 * connection after every one-shot reply, so each query (re)connects. */
static bool ipc_connect(Ipc *ipc) {
    if (!ipc) return false;
    if (ipc->fd >= 0) {
        close(ipc->fd);
        ipc->fd = -1;
    }
    ipc->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (ipc->fd < 0) return false;
    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    if (strlen(ipc->path) >= sizeof(addr.sun_path)) {
        close(ipc->fd);
        ipc->fd = -1;
        return false;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", ipc->path);
    if (connect(ipc->fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(ipc->fd);
        ipc->fd = -1;
        return false;
    }
    return true;
}

const char *ipc_socket_path(void) {
    static char path[200];
    const char *env = getenv("MANGO_INSTANCE_SIGNATURE");
    if (env && *env) {
        snprintf(path, sizeof(path), "%s", env);
        return path;
    }
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    if (!xdg || !*xdg) xdg = "/run/user/1000";
    path[0] = '\0';
    DIR *d = opendir(xdg);
    if (!d) return path;
    char best[200] = "";
    time_t best_t = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "mango-", 6) != 0) continue;
        size_t n = strlen(de->d_name);
        if (n < 5 || strcmp(de->d_name + n - 5, ".sock") != 0) continue;
        char full[176];
        snprintf(full, sizeof(full), "%s/%s", xdg, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (st.st_mtime >= best_t) {
            best_t = st.st_mtime;
            snprintf(best, sizeof(best), "%s", full);
        }
    }
    closedir(d);
    snprintf(path, sizeof(path), "%s", best);
    return path;
}

Ipc *ipc_new(void) {
    const char *sig = ipc_socket_path();
    if (!sig || !*sig || strlen(sig) >= sizeof(((struct sockaddr_un *)0)->sun_path))
        return NULL;
    Ipc *ipc = calloc(1, sizeof(Ipc));
    if (!ipc) return NULL;
    ipc->fd = -1;
    snprintf(ipc->path, sizeof(ipc->path), "%s", sig);
    /* Best-effort initial connect: one-shot queries and dispatch reconnect on
     * demand, so a compositor that starts later is picked up automatically. */
    ipc_connect(ipc);
    return ipc;
}

void ipc_free(Ipc *ipc) {
    if (!ipc) return;
    if (ipc->fd >= 0) close(ipc->fd);
    free(ipc);
}

/* ------------------------------------------------------------------ */
/* One-shot query                                                      */
/* ------------------------------------------------------------------ */

bool ipc_query(Ipc *ipc, const char *cmd, char **out) {
    if (!ipc || !out) return false;
    *out = NULL;
    /* One connection per query: the compositor closes its side after each
     * reply, so reuse would fail with EPIPE. */
    if (!ipc_connect(ipc)) return false;
    char buf[2048];
    snprintf(buf, sizeof(buf), "%s\n", cmd);
    if (send(ipc->fd, buf, strlen(buf), MSG_NOSIGNAL) < 0) {
        close(ipc->fd);
        ipc->fd = -1;
        return false;
    }

    /* read until EOF */
    size_t cap = 4096, len = 0;
    char *resp = malloc(cap);
    if (!resp) {
        close(ipc->fd);
        ipc->fd = -1;
        return false;
    }
    char tmp[4096];
    while (1) {
        ssize_t n = recv(ipc->fd, tmp, sizeof(tmp), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        if (len + (size_t)n + 1 > cap) {
            cap *= 2;
            char *nr = realloc(resp, cap);
            if (!nr) {
                free(resp);
                close(ipc->fd);
                ipc->fd = -1;
                return false;
            }
            resp = nr;
        }
        memcpy(resp + len, tmp, (size_t)n);
        len += (size_t)n;
    }
    resp[len] = '\0';
    close(ipc->fd);
    ipc->fd = -1;
    *out = resp;
    return true;
}

bool ipc_dispatch(Ipc *ipc, const char *func_and_args) {
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "dispatch %s", func_and_args);
    char *resp = NULL;
    if (!ipc_query(ipc, cmd, &resp)) return false;
    bool ok = (strstr(resp, "\"success\":true") != NULL);
    free(resp);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Watch stream                                                        */
/* ------------------------------------------------------------------ */

bool ipc_watch(Ipc *ipc, const char *stream,
               void (*cb)(const char *json, void *userdata), void *userdata) {
    if (!ipc) return false;
    if (ipc->fd < 0 && !ipc_connect(ipc)) return false;
    char buf[512];
    snprintf(buf, sizeof(buf), "%s\n", stream);
    if (send(ipc->fd, buf, strlen(buf), MSG_NOSIGNAL) < 0) return false;

    /* read lines until EOF or error */
    size_t cap = 8192, len = 0;
    char *acc = malloc(cap);
    if (!acc) return false;
    char tmp[4096];
    while (1) {
        ssize_t n = recv(ipc->fd, tmp, sizeof(tmp), 0);
        if (n <= 0) break;
        if (len + (size_t)n + 1 > cap) {
            cap *= 2;
            char *na = realloc(acc, cap);
            if (!na) { free(acc); return false; }
            acc = na;
        }
        memcpy(acc + len, tmp, (size_t)n);
        len += (size_t)n;
        acc[len] = '\0';
        /* process complete lines */
        char *start = acc;
        char *nl;
        while ((nl = strchr(start, '\n')) != NULL) {
            *nl = '\0';
            if (strlen(start) > 0) cb(start, userdata);
            start = nl + 1;
        }
        /* move remainder to front */
        size_t rem = len - (size_t)(start - acc);
        memmove(acc, start, rem);
        len = rem;
        acc[len] = '\0';
    }
    free(acc);
    return true;
}

/* ------------------------------------------------------------------ */
/* Non-blocking watch stream                                           */
/* ------------------------------------------------------------------ */

#define WATCH_BUF_INIT_CAP   16384u
#define WATCH_BUF_SHRINK_CAP 65536u
#define WATCH_BUF_MAX_LEN    ((size_t)8 * 1024 * 1024)

struct IpcWatch {
    int fd;
    char *buf;
    size_t len, cap;
    bool in_process;
    bool pending_free;
};

IpcWatch *ipc_watch_new(const char *stream) {
    const char *path = ipc_socket_path();
    if (!path || !*path) return NULL;
    IpcWatch *w = calloc(1, sizeof(*w));
    if (!w) return NULL;
    w->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (w->fd < 0) { free(w); return NULL; }
    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(addr.sun_path)) {
        close(w->fd);
        free(w);
        return NULL;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(w->fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(w->fd);
        free(w);
        return NULL;
    }
    int fl = fcntl(w->fd, F_GETFL, 0);
    if (fl >= 0) fcntl(w->fd, F_SETFL, fl | O_NONBLOCK);
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "%s\n", stream);
    if (send(w->fd, cmd, strlen(cmd), MSG_NOSIGNAL) < 0) {
        close(w->fd);
        free(w);
        return NULL;
    }
    w->cap = WATCH_BUF_INIT_CAP;
    w->buf = malloc(w->cap);
    if (!w->buf) { close(w->fd); free(w); return NULL; }
    w->len = 0;
    w->buf[0] = '\0';
    return w;
}

int ipc_watch_fd(IpcWatch *w) { return w ? w->fd : -1; }

void ipc_watch_free(IpcWatch *w) {
    if (!w) return;
    if (w->fd >= 0) {
        close(w->fd);
        w->fd = -1;
    }
    if (w->in_process) {
        w->pending_free = true;
        return;
    }
    free(w->buf);
    free(w);
}

/* Shrink an over-grown watch buffer back to 64 KiB once completely drained. */
static void watch_maybe_shrink(IpcWatch *w) {
    if (w->len == 0 && w->cap > WATCH_BUF_SHRINK_CAP) {
        char *nb = realloc(w->buf, WATCH_BUF_SHRINK_CAP);
        if (nb) {
            w->buf = nb;
            w->cap = WATCH_BUF_SHRINK_CAP;
        }
    }
}

/* Extract every complete top-level JSON value from the buffer and hand it to
 * cb in-place (zero-copy NUL termination). MangoWM writes one JSON object per
 * event; brace counting also tolerates whitespace/newline separators and
 * pretty-printed payloads. */
static void watch_process(IpcWatch *w,
                          void (*cb)(const char *json, void *ud), void *ud) {
    if (w->in_process) return;
    w->in_process = true;

    size_t i = 0;
    while (i < w->len) {
        while (i < w->len && isspace((unsigned char)w->buf[i])) i++;
        if (i >= w->len) break;
        char first = w->buf[i];
        if (first != '{' && first != '[') {
            /* Unexpected byte: drop it rather than stalling the stream. */
            i++;
            continue;
        }
        size_t j = i;
        int depth = 0;
        bool instr = false, esc = false;
        for (; j < w->len; j++) {
            char ch = w->buf[j];
            if (instr) {
                if (esc) esc = false;
                else if (ch == '\\') esc = true;
                else if (ch == '"') instr = false;
                continue;
            }
            if (ch == '"') instr = true;
            else if (ch == '{' || ch == '[') depth++;
            else if (ch == '}' || ch == ']') {
                depth--;
                if (depth <= 0) { j++; break; }
            }
        }
        if (j > w->len || (j == w->len && depth > 0)) break; /* incomplete */

        /* Buffer always keeps >= 1 spare byte at w->buf[w->len]. */
        char saved = w->buf[j];
        w->buf[j] = '\0';
        if (cb) cb(w->buf + i, ud);
        if (w->pending_free) {
            w->in_process = false;
            return;
        }
        w->buf[j] = saved;
        i = j;
    }

    if (i > 0) {
        size_t rem = w->len - i;
        if (rem > 0) memmove(w->buf, w->buf + i, rem);
        w->len = rem;
        w->buf[w->len] = '\0';
    }
    watch_maybe_shrink(w);
    w->in_process = false;
}

bool ipc_watch_drain(IpcWatch *w,
                     void (*cb)(const char *json, void *ud), void *ud) {
    if (!w || w->fd < 0) return false;
    if (w->in_process) return true;
    bool alive = true;
    for (;;) {
        char tmp[8192];
        ssize_t n = recv(w->fd, tmp, sizeof(tmp), 0);
        if (n > 0) {
            size_t need = w->len + (size_t)n + 1;
            if (need > w->cap) {
                size_t cap = w->cap;
                while (cap < need) {
                    if (cap > SIZE_MAX / 2) return false;
                    cap *= 2;
                }
                char *nb = realloc(w->buf, cap);
                if (!nb) return false;
                w->buf = nb;
                w->cap = cap;
            }
            memcpy(w->buf + w->len, tmp, (size_t)n);
            w->len += (size_t)n;
            w->buf[w->len] = '\0';
            if (w->len > WATCH_BUF_MAX_LEN) break;
            continue;
        }
        if (n == 0) { alive = false; break; }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        alive = false;
        break;
    }
    if (w->len > 0) watch_process(w, cb, ud);
    if (w->pending_free) {
        free(w->buf);
        free(w);
        return false;
    }
    if (w->len > WATCH_BUF_MAX_LEN) { /* runaway guard */
        w->len = 0;
        w->buf[0] = '\0';
        watch_maybe_shrink(w);
    }
    return alive;
}

/* ------------------------------------------------------------------ */
/* Single-pass zero-allocation JSON scanner                            */
/* ------------------------------------------------------------------ */

#define JS_MAX_DEPTH 64
#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

typedef struct {
    const char *ptr;
    size_t len;
} JsKey;

static inline bool js_key_eq(JsKey k, const char *lit, size_t lit_len) {
    return k.len == lit_len && memcmp(k.ptr, lit, lit_len) == 0;
}

static inline const char *js_ws(const char *p) {
    while (*p && isspace((unsigned char)*p)) p++;
    return p;
}

static inline bool js_is_delim(char c) {
    return c == '\0' || c == ',' || c == '}' || c == ']' ||
           isspace((unsigned char)c);
}

static int js_hex4(const char *s) {
    int v = 0;
    for (int i = 0; i < 4; i++) {
        unsigned char c = (unsigned char)s[i];
        int d = (c >= '0' && c <= '9') ? (c - '0')
              : (c >= 'a' && c <= 'f') ? (c - 'a' + 10)
              : (c >= 'A' && c <= 'F') ? (c - 'A' + 10) : -1;
        if (d < 0) return -1;
        v = (v << 4) | d;
    }
    return v;
}

static size_t js_utf8_encode(unsigned int cp, char out[4]) {
    if (cp == 0 || cp > 0x10FFFFu) return 0;
    if (cp < 0x80u)    { out[0] = (char)cp; return 1; }
    if (cp < 0x800u)   { out[0] = (char)(0xC0u | (cp >> 6));
                         out[1] = (char)(0x80u | (cp & 0x3Fu)); return 2; }
    if (cp < 0x10000u) { out[0] = (char)(0xE0u | (cp >> 12));
                         out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
                         out[2] = (char)(0x80u | (cp & 0x3Fu)); return 3; }
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

static const char *js_skip_str(const char *p) {
    if (*p != '"') return p;
    for (p++; *p && *p != '"'; p++)
        if (*p == '\\' && p[1]) p++;
    return *p == '"' ? p + 1 : p;
}

static const char *js_skip_prim(const char *p) {
    while (*p && !js_is_delim(*p)) p++;
    return p;
}

/* Skip any JSON value in O(length) with zero heap allocations and a strict
 * nesting depth cap (JS_MAX_DEPTH) to guard against deeply nested payloads. */
static const char *js_skip_val(const char *p, int base_depth) {
    p = js_ws(p);
    if (*p == '"') return js_skip_str(p);
    if (*p != '{' && *p != '[') return js_skip_prim(p);
    char stack[JS_MAX_DEPTH];
    int sp = 0, max_sp = JS_MAX_DEPTH - base_depth;
    if (max_sp <= 0) return p + strlen(p);
    while (*p) {
        if (*p == '"') { p = js_skip_str(p); continue; }
        if (*p == '{' || *p == '[') {
            if (sp >= max_sp) return p + strlen(p);
            stack[sp++] = (*p++ == '{') ? '}' : ']';
            continue;
        }
        if (*p == '}' || *p == ']') {
            if (sp == 0 || stack[sp - 1] != *p) return p + strlen(p);
            p++;
            if (--sp == 0) return p;
            continue;
        }
        p++;
    }
    return p;
}

/* Decode a JSON string literal at *pp ('"') directly into dst[0..dst_cap-1].
 * Handles all JSON escapes including \uXXXX and UTF-16 surrogate pairs. */
static bool js_read_str(const char **pp, char *dst, size_t dst_cap,
                        size_t *out_len, bool *truncated) {
    const char *s = *pp;
    if (*s != '"') return false;
    s++;
    size_t len = 0;
    bool trunc = false;
    while (*s && *s != '"') {
        char buf[4];
        size_t n = 1;
        if (*s == '\\') {
            s++;
            if (!*s) break;
            switch (*s++) {
            case 'b': buf[0] = '\b'; break;
            case 'f': buf[0] = '\f'; break;
            case 'n': buf[0] = '\n'; break;
            case 'r': buf[0] = '\r'; break;
            case 't': buf[0] = '\t'; break;
            case 'u': {
                int hi = js_hex4(s);
                if (hi < 0) { buf[0] = 'u'; break; }
                s += 4;
                unsigned int cp = (unsigned int)hi;
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    int lo = (s[0] == '\\' && s[1] == 'u') ? js_hex4(s + 2) : -1;
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000u + (((cp - 0xD800u) << 10) |
                                         ((unsigned int)lo - 0xDC00u));
                        s += 6;
                    } else cp = 0xFFFDu;
                } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                    cp = 0xFFFDu;
                }
                n = js_utf8_encode(cp, buf);
                break;
            }
            default: buf[0] = s[-1]; break;
            }
        } else {
            buf[0] = *s++;
        }
        if (n > 0 && dst && dst_cap > 0) {
            if (!trunc && len + n < dst_cap) { memcpy(dst + len, buf, n); len += n; }
            else trunc = true;
        }
    }
    if (*s != '"') {
        if (dst && dst_cap > 0) dst[0] = '\0';
        *pp = s;
        return false;
    }
    if (dst && dst_cap > 0) dst[len] = '\0';
    if (out_len) *out_len = len;
    if (truncated) *truncated = trunc;
    *pp = s + 1;
    return true;
}

/* Advance to next element/member inside `[...]` or `{...}` (`close` is ']'/'}'). */
static bool js_sep(const char **pp, bool *first, char close) {
    const char *p = js_ws(*pp);
    if (*p == close) { *pp = p + 1; return false; }
    if (!*first) {
        if (*p != ',') { *pp = p; return false; }
        p = js_ws(p + 1);
        if (*p == close) { *pp = p + 1; return false; }
    }
    *first = false;
    *pp = p;
    return *p != '\0';
}

/* Scan next "key" : value in a JSON object; zero-copy for unescaped keys. */
static bool js_obj_next(const char **pp, bool *first, JsKey *key,
                        char *kbuf, size_t kcap) {
    if (!js_sep(pp, first, '}')) return false;
    const char *p = *pp;
    if (*p != '"') return false;
    const char *start = ++p;
    while (*p && *p != '"' && *p != '\\') p++;
    if (*p == '"') {
        key->ptr = start;
        key->len = (size_t)(p - start);
        p++;
    } else if (*p == '\\') {
        const char *s = start - 1;
        size_t len = 0;
        bool trunc = false;
        if (!js_read_str(&s, kbuf, kcap, &len, &trunc)) { *pp = s; return false; }
        key->ptr = trunc ? "" : kbuf;
        key->len = trunc ? (size_t)-1 : len;
        p = s;
    } else {
        *pp = p;
        return false;
    }
    p = js_ws(p);
    if (*p != ':') { *pp = p; return false; }
    *pp = js_ws(p + 1);
    return true;
}

/* Find a single top-level key in a JSON object in one zero-allocation pass. */
static const char *js_find_key(const char *json, const char *target) {
    if (!json) return NULL;
    const char *p = js_ws(json);
    if (*p != '{') return NULL;
    p++;
    size_t len = strlen(target);
    bool first = true;
    JsKey k;
    char kbuf[64];
    while (js_obj_next(&p, &first, &k, kbuf, sizeof(kbuf))) {
        if (js_key_eq(k, target, len)) return p;
        p = js_skip_val(p, 1);
    }
    return NULL;
}

/* Single-pass typed value parsers: each always consumes the value at *pp. */
static bool js_parse_bool(const char **pp, int depth) {
    const char *p = js_ws(*pp);
    if (strncmp(p, "true", 4) == 0 && js_is_delim(p[4]))  { *pp = p + 4; return true; }
    if (strncmp(p, "false", 5) == 0 && js_is_delim(p[5])) { *pp = p + 5; return false; }
    *pp = js_skip_val(p, depth);
    return false;
}

static int js_parse_num(const char **pp, bool round, int depth) {
    const char *p = js_ws(*pp);
    if (*p != '-' && (*p < '0' || *p > '9')) { *pp = js_skip_val(p, depth); return 0; }
    char *end = NULL;
    if (!round) {
        long v = strtol(p, &end, 10);
        *pp = js_skip_prim(end);
        return (int)v;
    }
    double d = strtod(p, &end);
    *pp = js_skip_prim(end);
    return (d >= (double)INT_MIN && d <= (double)INT_MAX - 1.0) ? (int)(d + 0.5) : 0;
}

static bool js_parse_str(const char **pp, char *dst, size_t dst_cap, int depth) {
    const char *p = js_ws(*pp);
    if (*p != '"') {
        if (dst && dst_cap > 0) dst[0] = '\0';
        *pp = js_skip_val(p, depth);
        return false;
    }
    bool ok = js_read_str(&p, dst, dst_cap, NULL, NULL);
    *pp = p;
    return ok;
}

/* Declarative field descriptors for single-pass struct decoding. */
typedef enum { JS_INT, JS_ROUND, JS_BOOL, JS_STR, JS_INT_ARR, JS_TAG_ARR } JsType;

typedef struct {
    const char *name;
    uint8_t nlen, type;
    uint16_t off, extra; /* dst sizeof for JS_STR; count offset for arrays */
} JsField;

#define JF_INT(S, f)          { #f, sizeof(#f) - 1, JS_INT,     (uint16_t)offsetof(S, f), 0 }
#define JF_ROUND(S, f)        { #f, sizeof(#f) - 1, JS_ROUND,   (uint16_t)offsetof(S, f), 0 }
#define JF_BOOL(S, f)         { #f, sizeof(#f) - 1, JS_BOOL,    (uint16_t)offsetof(S, f), 0 }
#define JF_STR(S, f)          { #f, sizeof(#f) - 1, JS_STR,     (uint16_t)offsetof(S, f), (uint16_t)sizeof(((S *)0)->f) }
#define JF_STR_K(S, k, f)     { k,  sizeof(k) - 1,  JS_STR,     (uint16_t)offsetof(S, f), (uint16_t)sizeof(((S *)0)->f) }
#define JF_IARR(S, k, f, c)   { k,  sizeof(k) - 1,  JS_INT_ARR, (uint16_t)offsetof(S, f), (uint16_t)offsetof(S, c) }
#define JF_TARR(S, k, f, c)   { k,  sizeof(k) - 1,  JS_TAG_ARR, (uint16_t)offsetof(S, f), (uint16_t)offsetof(S, c) }

static const JsField js_tag_fields[] = {
    JF_INT(IpcTag, index),       JF_BOOL(IpcTag, is_active),
    JF_BOOL(IpcTag, is_urgent),  JF_STR(IpcTag, layout),
    JF_INT(IpcTag, client_count),
};

static const JsField js_monitor_fields[] = {
    JF_STR(IpcMonitor, name),    JF_BOOL(IpcMonitor, active),
    JF_INT(IpcMonitor, x),       JF_INT(IpcMonitor, y),
    JF_INT(IpcMonitor, width),   JF_INT(IpcMonitor, height),
    JF_ROUND(IpcMonitor, scale), JF_INT(IpcMonitor, tag_num),
    JF_INT(IpcMonitor, hide_clients),
    JF_STR(IpcMonitor, layout_symbol),
    JF_TARR(IpcMonitor, "tags", tags, tag_count),
    JF_IARR(IpcMonitor, "active_tags", active_tags, active_tag_count),
};

static const JsField js_client_fields[] = {
    JF_INT(IpcClient, id),            JF_INT(IpcClient, pid),
    JF_STR(IpcClient, title),         JF_STR(IpcClient, appid),
    JF_STR_K(IpcClient, "identifier", foreign_id),
    JF_STR(IpcClient, monitor),       JF_IARR(IpcClient, "tags", tags, tag_count),
    JF_INT(IpcClient, x),             JF_INT(IpcClient, y),
    JF_INT(IpcClient, width),         JF_INT(IpcClient, height),
    JF_BOOL(IpcClient, is_focused),   JF_BOOL(IpcClient, is_visible),
    JF_BOOL(IpcClient, is_urgent),    JF_BOOL(IpcClient, is_floating),
    JF_BOOL(IpcClient, is_fullscreen), JF_BOOL(IpcClient, is_minimized),
};

static const JsField js_all_tags_fields[] = {
    JF_STR_K(IpcMonitor, "monitor", name),
    JF_TARR(IpcMonitor, "tags", tags, tag_count),
};

/* Parse a JSON object '{...}' into struct `obj` in a single linear pass. */
static void js_parse_obj(const char **pp, void *obj, const JsField *fields,
                         size_t nfields, int depth) {
    if (depth >= JS_MAX_DEPTH) { *pp += strlen(*pp); return; }
    char *base = obj;
    const char *p = *pp + 1;
    bool first = true;
    JsKey k;
    char kbuf[64];
    while (js_obj_next(&p, &first, &k, kbuf, sizeof(kbuf))) {
        const JsField *f = NULL;
        for (size_t i = 0; i < nfields; i++)
            if (js_key_eq(k, fields[i].name, fields[i].nlen)) { f = &fields[i]; break; }
        if (!f) { p = js_skip_val(p, depth + 1); continue; }
        void *dst = base + f->off;
        switch ((JsType)f->type) {
        case JS_INT:   *(int *)dst  = js_parse_num(&p, false, depth + 1); break;
        case JS_ROUND: *(int *)dst  = js_parse_num(&p, true,  depth + 1); break;
        case JS_BOOL:  *(bool *)dst = js_parse_bool(&p, depth + 1); break;
        case JS_STR:   js_parse_str(&p, dst, f->extra, depth + 1); break;
        case JS_INT_ARR:
        case JS_TAG_ARR: {
            int *cnt = (int *)(base + f->extra);
            *cnt = 0;
            const char *q = js_ws(p);
            if (*q != '[') { p = js_skip_val(q, depth + 1); break; }
            q++;
            bool af = true;
            while (js_sep(&q, &af, ']')) {
                if (f->type == JS_INT_ARR) {
                    if (*q == '{' || *q == '[') { q = js_skip_val(q, depth + 2); continue; }
                    int v = js_parse_num(&q, false, depth + 2);
                    if (*cnt < 32) ((int *)dst)[(*cnt)++] = v;
                } else if (*q == '{' && *cnt < 32) {
                    IpcTag *t = &((IpcTag *)dst)[(*cnt)++];
                    memset(t, 0, sizeof(*t));
                    js_parse_obj(&q, t, js_tag_fields, ARRAY_LEN(js_tag_fields), depth + 2);
                } else {
                    q = js_skip_val(q, depth + 2);
                }
            }
            p = q;
            break;
        }
        }
    }
    *pp = p;
}

static bool js_parse_obj_array(const char *json, const char *root_key,
                               void **buf, int *count, int *cap,
                               size_t elem_size, const JsField *fields,
                               size_t nfields) {
    if (!json || !count || !cap) return false;
    const char *p = js_find_key(json, root_key);
    if (!p || *p != '[') return false;
    p++;
    bool first = true;
    while (js_sep(&p, &first, ']')) {
        if (*p != '{') { p = js_skip_val(p, 2); continue; }
        if (*count + 1 > *cap) {
            int nc = *cap ? *cap : 8;
            while (nc < *count + 1) nc = (nc > INT_MAX / 2) ? (*count + 1) : (nc * 2);
            void *np = realloc(*buf, (size_t)nc * elem_size);
            if (!np) { p = js_skip_val(p, 2); continue; }
            *buf = np;
            *cap = nc;
        }
        char *slot = (char *)(*buf) + (size_t)(*count) * elem_size;
        memset(slot, 0, elem_size);
        js_parse_obj(&p, slot, fields, nfields, 2);
        (*count)++;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Public JSON parsers                                                 */
/* ------------------------------------------------------------------ */

bool ipc_parse_monitors(const char *json, IpcMonitor **out, int *count, int *cap) {
    if (count) *count = 0;
    if (!out) return false;
    void *buf = *out;
    bool ok = js_parse_obj_array(json, "monitors", &buf, count, cap,
                                 sizeof(**out), js_monitor_fields,
                                 ARRAY_LEN(js_monitor_fields));
    *out = buf;
    return ok;
}

bool ipc_parse_clients(const char *json, IpcClient **out, int *count, int *cap) {
    if (count) *count = 0;
    if (!out) return false;
    void *buf = *out;
    bool ok = js_parse_obj_array(json, "clients", &buf, count, cap,
                                 sizeof(**out), js_client_fields,
                                 ARRAY_LEN(js_client_fields));
    *out = buf;
    return ok;
}

bool ipc_parse_keyboardlayout(const char *json, char *out, size_t outlen) {
    if (!out || outlen == 0) return false;
    out[0] = '\0';
    if (!json) return false;
    const char *p = js_find_key(json, "layout");
    return p && js_parse_str(&p, out, outlen, 1) && out[0] != '\0';
}

bool ipc_parse_tags(const char *json, IpcMonitor **out, int *count, int *cap) {
    if (count) *count = 0;
    if (!out) return false;
    void *buf = *out;
    bool ok = js_parse_obj_array(json, "all_tags", &buf, count, cap,
                                 sizeof(**out), js_all_tags_fields,
                                 ARRAY_LEN(js_all_tags_fields));
    *out = buf;
    return ok;
}


/* ------------------------------------------------------------------ */
/* Compositor backend implementation                                   */
/* ------------------------------------------------------------------ */

static bool mango_query(void *ctx, const char *cmd, char **out) {
    return ipc_query((Ipc *)ctx, cmd, out);
}

static bool mango_dispatch(void *ctx, const char *cmd) {
    return ipc_dispatch((Ipc *)ctx, cmd);
}

static void *mango_watch_open(void *ctx, const char *stream) {
    (void)ctx;
    return ipc_watch_new(stream);
}

static int mango_watch_fd(void *watch) {
    return ipc_watch_fd((IpcWatch *)watch);
}

static bool mango_watch_drain(void *watch,
                              void (*cb)(const char *json, void *ud),
                              void *ud) {
    return ipc_watch_drain((IpcWatch *)watch, cb, ud);
}

static void mango_watch_close(void *watch) {
    ipc_watch_free((IpcWatch *)watch);
}

static bool mango_parse_monitors(const char *json, IpcMonitor **out,
                                 int *count, int *cap) {
    return ipc_parse_monitors(json, out, count, cap);
}

static bool mango_parse_clients(const char *json, IpcClient **out, int *count,
                                int *cap) {
    return ipc_parse_clients(json, out, count, cap);
}

static bool mango_parse_keyboardlayout(const char *json, char *out,
                                       size_t outlen) {
    return ipc_parse_keyboardlayout(json, out, outlen);
}

static void mango_close(void *ctx) {
    ipc_free((Ipc *)ctx);
}

static const CompositorBackendOps mango_ops = {
    .name = "mango",
    .open = NULL,
    .close = mango_close,
    .query = mango_query,
    .dispatch = mango_dispatch,
    .watch_open = mango_watch_open,
    .watch_fd = mango_watch_fd,
    .watch_drain = mango_watch_drain,
    .watch_close = mango_watch_close,
    .parse_monitors = mango_parse_monitors,
    .parse_clients = mango_parse_clients,
    .parse_keyboardlayout = mango_parse_keyboardlayout,
};

CompositorBackend *mango_backend_create(char *err, size_t errlen) {
    Ipc *ipc = ipc_new();
    if (!ipc) {
        if (err && errlen)
            snprintf(err, errlen, "MangoWM IPC socket not available");
        return NULL;
    }
    CompositorBackend *b = calloc(1, sizeof(*b));
    if (!b) {
        ipc_free(ipc);
        if (err && errlen) snprintf(err, errlen, "out of memory");
        return NULL;
    }
    b->ops = &mango_ops;
    b->ctx = ipc;
    return b;
}

void compositor_backend_destroy(CompositorBackend *backend) {
    if (!backend) return;
    if (backend->ops && backend->ops->close) backend->ops->close(backend->ctx);
    free(backend);
}
