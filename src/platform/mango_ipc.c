#include "mango_ipc.h"
#include "platform/backend.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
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

struct IpcWatch {
    int fd;
    char *buf;
    size_t len, cap;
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
    w->cap = 16384;
    w->buf = malloc(w->cap);
    if (!w->buf) { close(w->fd); free(w); return NULL; }
    w->len = 0;
    return w;
}

int ipc_watch_fd(IpcWatch *w) { return w ? w->fd : -1; }

void ipc_watch_free(IpcWatch *w) {
    if (!w) return;
    if (w->fd >= 0) close(w->fd);
    free(w->buf);
    free(w);
}

/* Extract every complete top-level JSON value from the buffer and hand it to
 * cb. MangoWM writes one JSON object per event; brace counting also tolerates
 * whitespace/newline separators and pretty-printed payloads. */
static void watch_process(IpcWatch *w,
                          void (*cb)(const char *json, void *ud), void *ud) {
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
        char *msg = malloc(j - i + 1);
        if (!msg) break;
        memcpy(msg, w->buf + i, j - i);
        msg[j - i] = '\0';
        cb(msg, ud);
        free(msg);
        i = j;
    }
    if (i > 0) {
        memmove(w->buf, w->buf + i, w->len - i);
        w->len -= i;
    }
}

bool ipc_watch_drain(IpcWatch *w,
                     void (*cb)(const char *json, void *ud), void *ud) {
    if (!w || w->fd < 0) return false;
    bool alive = true;
    for (;;) {
        char tmp[8192];
        ssize_t n = recv(w->fd, tmp, sizeof(tmp), 0);
        if (n > 0) {
            if (w->len + (size_t)n + 1 > w->cap) {
                size_t cap = w->cap;
                while (cap < w->len + (size_t)n + 1) cap *= 2;
                char *nb = realloc(w->buf, cap);
                if (!nb) return false;
                w->buf = nb;
                w->cap = cap;
            }
            memcpy(w->buf + w->len, tmp, (size_t)n);
            w->len += (size_t)n;
            continue;
        }
        if (n == 0) { alive = false; break; }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        alive = false;
        break;
    }
    if (w->len > 0) watch_process(w, cb, ud);
    if (w->len > (size_t)8 * 1024 * 1024) w->len = 0; /* runaway guard */
    return alive;
}

/* ------------------------------------------------------------------ */
/* Minimal JSON walker                                                 */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* Minimal JSON walker                                                 */
/* ------------------------------------------------------------------ */

/* Skip whitespace. */
static const char *js_ws(const char *p) {
    while (*p && isspace((unsigned char)*p)) p++;
    return p;
}

/* Advance past one JSON value (string, number, object or array). Always
 * returns a pointer >= p, and strictly greater than p whenever *p is not
 * NUL -- this is what keeps the callers below from spinning forever. */
static const char *js_skip(const char *p) {
    const char *start = p = js_ws(p);
    if (*p == '{' || *p == '[') {
        char open = *p;
        char close = (open == '{') ? '}' : ']';
        int depth = 0;
        while (*p) {
            if (*p == '"') {
                p++;
                while (*p && *p != '"') { if (*p == '\\' && p[1]) p++; p++; }
                if (*p) p++;
                continue;
            }
            if (*p == open) depth++;
            else if (*p == close) { depth--; p++; if (depth == 0) return p; continue; }
            p++;
        }
        return p;
    }
    if (*p == '"') {
        p++;
        while (*p && *p != '"') { if (*p == '\\' && p[1]) p++; p++; }
        if (*p) p++;
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && !isspace((unsigned char)*p)) p++;
    if (p == start && *p) p++;
    return p;
}

/* Parse a JSON string at *pp (must point at '"'). Returns malloc'd string and
 * advances *pp past the closing quote; NULL on failure (leaving *pp alone). */
static char *js_string(const char **pp) {
    const char *s = js_ws(*pp);
    if (*s != '"') return NULL;
    s++;
    size_t cap = 32, len = 0;
    char *out = malloc(cap);
    if (!out) return NULL;
    while (*s && *s != '"') {
        char c = *s;
        if (c == '\\') {
            s++;
            if (!*s) break;
            switch (*s) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            default:  c = *s;  break;
            }
        }
        if (len + 1 >= cap) {
            cap *= 2;
            char *n = realloc(out, cap);
            if (!n) { free(out); return NULL; }
            out = n;
        }
        out[len++] = c;
        s++;
    }
    out[len] = '\0';
    if (*s == '"') s++;
    *pp = s;
    return out;
}

/* Find the top-level member "key" in the object at obj ('{').
 * Returns a pointer to its value (leading whitespace skipped), or NULL. */
static const char *js_get(const char *obj, const char *key) {
    if (!obj) return NULL;
    const char *p = js_ws(obj);
    if (*p != '{') return NULL;
    p++;
    for (;;) {
        p = js_ws(p);
        if (!*p || *p == '}') return NULL;
        if (*p == ',') { p++; continue; }
        if (*p != '"') { p = js_skip(p); continue; }
        char *k = js_string(&p);
        if (!k) return NULL;
        bool match = (strcmp(k, key) == 0);
        free(k);
        p = js_ws(p);
        if (*p != ':') { p = js_skip(p); continue; }
        p = js_ws(p + 1);
        if (match) return p;
        p = js_skip(p);
    }
}

/* Iterate the elements of an array. *cursor must point just after '['.
 * Returns the next element start, or NULL once the array is exhausted. */
static const char *js_next_elem(const char **cursor) {
    const char *p = js_ws(*cursor);
    if (*p == ',') p = js_ws(p + 1);
    if (!*p || *p == ']') { *cursor = p; return NULL; }
    *cursor = p;
    return p;
}

/* Typed member getters, all operating on an object pointer. */
static bool js_bool(const char *obj, const char *key) {
    const char *v = js_get(obj, key);
    return v && strncmp(v, "true", 4) == 0;
}

static int js_int(const char *obj, const char *key) {
    const char *v = js_get(obj, key);
    return v ? (int)strtol(v, NULL, 10) : 0;
}

static int js_int_round(const char *obj, const char *key) {
    const char *v = js_get(obj, key);
    return v ? (int)(strtod(v, NULL) + 0.5) : 0;
}

static void js_str(const char *obj, const char *key, char *dst, size_t n) {
    if (!dst || n == 0) return;
    dst[0] = '\0';
    const char *p = js_get(obj, key);
    if (!p) return;
    char *s = js_string(&p);
    if (!s) return;
    snprintf(dst, n, "%s", s);
    free(s);
}

/* Parse a "tags":[{...}] array into IpcTag slots. */
static void js_tags(const char *obj, IpcTag *out, int *count) {
    *count = 0;
    const char *tags = js_get(obj, "tags");
    if (!tags) return;
    tags = js_ws(tags);
    if (*tags != '[') return;
    const char *cur = tags + 1, *el;
    while ((el = js_next_elem(&cur))) {
        if (*el != '{') { cur = js_skip(el); continue; }
        if (*count < 32) {
            IpcTag *t = &out[(*count)++];
            memset(t, 0, sizeof(*t));
            t->index = js_int(el, "index");
            t->is_active = js_bool(el, "is_active");
            t->is_urgent = js_bool(el, "is_urgent");
            js_str(el, "layout", t->layout, sizeof(t->layout));
            t->client_count = js_int(el, "client_count");
        }
        cur = js_skip(el);
    }
}

/* Parse an "active_tags":[1,2] array of numbers. */
static void js_active_tags(const char *obj, int *out, int *count) {
    *count = 0;
    const char *at = js_get(obj, "active_tags");
    if (!at) return;
    at = js_ws(at);
    if (*at != '[') return;
    const char *cur = at + 1, *el;
    while ((el = js_next_elem(&cur))) {
        if (*el == '{') { cur = js_skip(el); continue; }
        if (*count < 32) out[(*count)++] = (int)strtol(el, NULL, 10);
        cur = js_skip(el);
    }
}

/* Grow a dynamic output array (doubling from 8) so parse helpers never
 * truncate at a fixed element cap. */
static bool grow_output(void **ptr, int *cap, int need, size_t elem_size) {
    if (need <= *cap) return true;
    int nc = *cap ? *cap : 8;
    while (nc < need) nc *= 2;
    void *np = realloc(*ptr, (size_t)nc * elem_size);
    if (!np) return false;
    *ptr = np;
    *cap = nc;
    return true;
}

/* ------------------------------------------------------------------ */
/* Parse monitors                                                      */
/* ------------------------------------------------------------------ */

bool ipc_parse_monitors(const char *json, IpcMonitor **out, int *count, int *cap) {
    if (count) *count = 0;
    if (!json || !out || !count || !cap) return false;
    const char *arr = js_get(json, "monitors");
    if (!arr) return false;
    arr = js_ws(arr);
    if (*arr != '[') return false;
    const char *cur = arr + 1, *el;
    while ((el = js_next_elem(&cur))) {
        if (*el != '{') { cur = js_skip(el); continue; }
        if (!grow_output((void **)out, cap, *count + 1, sizeof(**out))) {
            cur = js_skip(el);
            continue;
        }
        IpcMonitor *m = &(*out)[*count];
        memset(m, 0, sizeof(*m));
        js_str(el, "name", m->name, sizeof(m->name));
        m->active = js_bool(el, "active");
        m->x = js_int(el, "x");
        m->y = js_int(el, "y");
        m->width = js_int(el, "width");
        m->height = js_int(el, "height");
        m->scale = js_int_round(el, "scale");
        m->tag_num = js_int(el, "tag_num");
        m->hide_clients = js_int(el, "hide_clients");
        js_str(el, "layout_symbol", m->layout_symbol, sizeof(m->layout_symbol));
        js_tags(el, m->tags, &m->tag_count);
        js_active_tags(el, m->active_tags, &m->active_tag_count);
        (*count)++;
        cur = js_skip(el);
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Parse clients                                                       */
/* ------------------------------------------------------------------ */

bool ipc_parse_clients(const char *json, IpcClient **out, int *count, int *cap) {
    if (count) *count = 0;
    if (!json || !out || !count || !cap) return false;
    const char *arr = js_get(json, "clients");
    if (!arr) return false;
    arr = js_ws(arr);
    if (*arr != '[') return false;
    const char *cur = arr + 1, *el;
    while ((el = js_next_elem(&cur))) {
        if (*el != '{') { cur = js_skip(el); continue; }
        if (!grow_output((void **)out, cap, *count + 1, sizeof(**out))) {
            cur = js_skip(el);
            continue;
        }
        IpcClient *c = &(*out)[*count];
        memset(c, 0, sizeof(*c));
        c->id = js_int(el, "id");
        c->pid = js_int(el, "pid");
        js_str(el, "title", c->title, sizeof(c->title));
        js_str(el, "appid", c->appid, sizeof(c->appid));
        js_str(el, "monitor", c->monitor, sizeof(c->monitor));
        c->x = js_int(el, "x");
        c->y = js_int(el, "y");
        c->width = js_int(el, "width");
        c->height = js_int(el, "height");
        c->is_focused = js_bool(el, "is_focused");
        c->is_visible = js_bool(el, "is_visible");
        c->is_urgent = js_bool(el, "is_urgent");
        c->is_floating = js_bool(el, "is_floating");
        c->is_fullscreen = js_bool(el, "is_fullscreen");
        c->is_minimized = js_bool(el, "is_minimized");
        /* client tags are a plain array of tag ids */
        const char *tags = js_get(el, "tags");
        if (tags) {
            tags = js_ws(tags);
            if (*tags == '[') {
                const char *tc = tags + 1, *tel;
                while ((tel = js_next_elem(&tc))) {
                    if (*tel == '{') { tc = js_skip(tel); continue; }
                    if (c->tag_count < 32)
                        c->tags[c->tag_count++] = (int)strtol(tel, NULL, 10);
                    tc = js_skip(tel);
                }
            }
        }
        (*count)++;
        cur = js_skip(el);
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Parse keyboardlayout ({"layout":"English (US)"})                    */
/* ------------------------------------------------------------------ */

bool ipc_parse_keyboardlayout(const char *json, char *out, size_t outlen) {
    if (!out || outlen == 0) return false;
    out[0] = '\0';
    if (!json) return false;
    const char *v = js_get(json, "layout");
    if (!v) return false;
    char *s = js_string(&v);
    if (!s) return false;
    bool ok = s[0] != '\0';
    if (ok) snprintf(out, outlen, "%s", s);
    free(s);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Parse tags (all-tags response)                                      */
/* ------------------------------------------------------------------ */

bool ipc_parse_tags(const char *json, IpcMonitor **out, int *count, int *cap) {
    if (count) *count = 0;
    if (!json || !out || !count || !cap) return false;
    const char *arr = js_get(json, "all_tags");
    if (!arr) return false;
    arr = js_ws(arr);
    if (*arr != '[') return false;
    const char *cur = arr + 1, *el;
    while ((el = js_next_elem(&cur))) {
        if (*el != '{') { cur = js_skip(el); continue; }
        if (!grow_output((void **)out, cap, *count + 1, sizeof(**out))) {
            cur = js_skip(el);
            continue;
        }
        IpcMonitor *m = &(*out)[*count];
        memset(m, 0, sizeof(*m));
        js_str(el, "monitor", m->name, sizeof(m->name));
        js_tags(el, m->tags, &m->tag_count);
        (*count)++;
        cur = js_skip(el);
    }
    return true;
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
