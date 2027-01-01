/* notify.c — org.freedesktop.Notifications server with history. */

#include "notify.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <dbus/dbus.h>

#include "core/dbus_glue.h"
#include "icon.h"
#include "log.h"
#include "render.h"
#include "version.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define MAX_HISTORY 128
#define MAX_DROPDOWN_ITEMS 32
#define NOTIFY_ICON_MAX 96
#define SOUND_CMD_MAX_ARGS 32

#define NOTIFY_DBG(fmt, ...)                                                   \
    do {                                                                       \
        if (getenv("MBAR_DEBUG"))                                              \
            log_warn("[notify] " fmt "\n", ##__VA_ARGS__);                     \
    } while (0)

typedef struct {
    bool suppress_sound;
    char sound_file[512];
    char sound_name[128];
} SoundHints;

struct Notify {
    NotificationCfg cfg;
    Notify *self;
    DBusConnection *conn;
    char bus_name[128];
    bool owns_name;

    Notification items[MAX_HISTORY];
    int count;
    int next_id;
    long long last_sound_ms;
    bool has_played_sound;

    void (*cb)(void *ud);
    void *cb_ud;
};

/* Strip Pango/HTML-like markup from a notification body (the spec's
 * body-markup capability) and decode the common entities, so the plain-text
 * drop-down/toast renderer never shows tags literally or mis-parses '&'. */
static void strip_markup(const char *in, char *out, size_t outlen) {
    if (!out || outlen == 0) return;
    out[0] = '\0';
    if (!in) return;
    size_t o = 0;
    for (size_t i = 0; in[i] && o + 1 < outlen; ) {
        if (in[i] == '<') {
            const char *end = strchr(in + i + 1, '>');
            if (end) { i = (size_t)(end - in) + 1; continue; }
        }
        if (in[i] == '&') {
            static const struct { const char *ent; char ch; } ents[] = {
                { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' },
                { "&quot;", '"' }, { "&apos;", '\'' }, { "&#39;", '\'' },
            };
            bool matched = false;
            for (size_t k = 0; k < sizeof(ents) / sizeof(ents[0]); k++) {
                size_t n = strlen(ents[k].ent);
                if (strncmp(in + i, ents[k].ent, n) == 0) {
                    out[o++] = ents[k].ch;
                    i += n;
                    matched = true;
                    break;
                }
            }
            if (matched) continue;
        }
        out[o++] = in[i++];
    }
    out[o] = '\0';
}

static int history_limit(const Notify *n) {
    int cap = n ? n->cfg.history : 0;
    if (cap < 1) cap = 1;
    if (cap > MAX_HISTORY) cap = MAX_HISTORY;
    return cap;
}

static int dropdown_limit(const Notify *n) {
    int cap = n ? n->cfg.max_items : 0;
    if (cap < 1) cap = 1;
    if (cap > MAX_DROPDOWN_ITEMS) cap = MAX_DROPDOWN_ITEMS;
    return cap;
}

static Notify *g_notify;
/* Process-wide DND flag: survives SIGHUP reloads and notify restarts. */
static bool g_dnd;

void notify_set_global(Notify *n) { g_notify = n; }
Notify *notify_global(void) { return g_notify; }

static void notify_changed(Notify *n) {
    if (n->cb) n->cb(n->cb_ud);
}

void notify_update_cfg(Notify *n, const NotificationCfg *cfg) {
    if (!n || !cfg) return;
    n->cfg = *cfg;
}

bool notify_get_dnd(const Notify *n) {
    (void)n;
    return g_dnd;
}

void notify_set_dnd(Notify *n, bool dnd) {
    if (g_dnd == dnd) return;
    g_dnd = dnd;
    NOTIFY_DBG("DND %s", dnd ? "enabled" : "disabled");
    if (n) notify_changed(n);
}

bool notify_toggle_dnd(Notify *n) {
    bool next = !g_dnd;
    notify_set_dnd(n, next);
    return next;
}

/* ------------------------------------------------------------------ */
/* Sound selection, asset resolution, and detached playback            */
/* ------------------------------------------------------------------ */

static bool has_control_chars(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 0x20 || *p == 0x7f) return true;
    }
    return false;
}

static bool copy_choice(const char *src, char *out, size_t out_sz) {
    size_t len = strlen(src);
    if (len == 0) return false;
    if (!out) return out_sz == 0;
    if (len >= out_sz) return false;
    memcpy(out, src, len + 1);
    return true;
}

bool notify_resolve_sound_choice(const NotificationCfg *cfg, uint8_t urgency,
                                 bool suppress_sound,
                                 const char *hint_sound_file,
                                 bool dnd, char *out, size_t out_sz) {
    if (out && out_sz > 0) out[0] = '\0';
    if (!cfg || dnd) return false;
    if (cfg->respect_sound_hints && suppress_sound) return false;

    if (cfg->respect_sound_hints && hint_sound_file && hint_sound_file[0]) {
        const char *fp = hint_sound_file;
        if (strncmp(fp, "file://", 7) == 0) {
            fp += 7;
            if (strncmp(fp, "localhost/", 10) == 0) fp += 9;
        }
        if (fp[0] && !has_control_chars(fp) && copy_choice(fp, out, out_sz))
            return true;
    }

    if (urgency > 2) urgency = 2;
    const char *override = urgency == 0 ? cfg->sound_low
                         : urgency == 2 ? cfg->sound_critical
                                        : cfg->sound_normal;
    const char *choice = override[0] ? override : cfg->sound;
    if (!choice[0] || strcmp(choice, "none") == 0) return false;
    if (has_control_chars(choice)) return false;
    return copy_choice(choice, out, out_sz);
}

static bool is_sound_preset(const char *s) {
    static const char *const presets[] = {
        "default", "pop", "chime", "bell", "alert"
    };
    if (!s) return false;
    for (size_t i = 0; i < sizeof(presets) / sizeof(presets[0]); i++) {
        if (strcmp(s, presets[i]) == 0) return true;
    }
    return false;
}

static bool is_regular_readable_file(const char *path) {
    struct stat st;
    return path && path[0] &&
           stat(path, &st) == 0 &&
           S_ISREG(st.st_mode) &&
           access(path, R_OK) == 0;
}

static void str_push(char **p, char *end, const char *s) {
    while (s && *s && *p < end) *(*p)++ = *s++;
}

static bool try_preset_path(char *out, size_t out_sz, const char *base,
                            const char *subdir, const char *preset) {
    if (!base || !base[0] || !preset || !preset[0] || !out || out_sz == 0)
        return false;
    size_t blen = strlen(base);
    size_t slen = (subdir && subdir[0]) ? strlen(subdir) : 0;
    size_t need = blen + (base[blen - 1] == '/' ? 0 : 1) +
                  (slen ? slen + (subdir[slen - 1] == '/' ? 0 : 1) : 0) +
                  strlen(preset) + 4;
    if (need >= out_sz) {
        out[0] = '\0';
        return false;
    }
    char *p = out;
    char *end = out + out_sz - 1;
    str_push(&p, end, base);
    if (p > out && p[-1] != '/') str_push(&p, end, "/");
    if (slen) {
        str_push(&p, end, subdir);
        if (p[-1] != '/') str_push(&p, end, "/");
    }
    str_push(&p, end, preset);
    str_push(&p, end, ".wav");
    *p = '\0';
    if (is_regular_readable_file(out)) return true;
    out[0] = '\0';
    return false;
}

static bool expand_home_path(const char *in, char *out, size_t out_sz) {
    if (!out || out_sz == 0) return false;
    out[0] = '\0';
    if (!in || !in[0]) return false;
    if (in[0] == '~' && (in[1] == '/' || in[1] == '\0')) {
        const char *home = getenv("HOME");
        if (!home || !home[0]) return false;
        size_t hlen = strlen(home);
        size_t rlen = strlen(in + 1);
        if (hlen + rlen >= out_sz) return false;
        memcpy(out, home, hlen);
        memcpy(out + hlen, in + 1, rlen + 1);
        return true;
    }
    size_t len = strlen(in);
    if (len >= out_sz) return false;
    memcpy(out, in, len + 1);
    return true;
}

static bool resolve_sound_asset(const char *spec, char *out, size_t out_sz) {
    if (!spec || !spec[0] || !out || out_sz == 0) return false;
    out[0] = '\0';

    if (is_sound_preset(spec)) {
        const char *xdg_data = getenv("XDG_DATA_HOME");
        const char *home = getenv("HOME");

        if (xdg_data && xdg_data[0]) {
            if (try_preset_path(out, out_sz, xdg_data, "mbar/sounds", spec))
                return true;
        } else if (home && home[0]) {
            if (try_preset_path(out, out_sz, home, ".local/share/mbar/sounds",
                                spec))
                return true;
        }
        if (home && home[0] &&
            try_preset_path(out, out_sz, home, ".config/mbar/sounds", spec))
            return true;
        if (try_preset_path(out, out_sz, "/usr/local/share/mbar/sounds", "",
                            spec))
            return true;
        if (try_preset_path(out, out_sz, "/usr/share/mbar/sounds", "", spec))
            return true;

        char exe[PATH_MAX];
        ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        if (len > 0) {
            exe[len] = '\0';
            char *slash = strrchr(exe, '/');
            if (slash) {
                if (slash == exe) exe[1] = '\0';
                else *slash = '\0';
                if (try_preset_path(out, out_sz, exe, "sounds", spec))
                    return true;
            }
        }
        return false;
    }

    if (spec[0] != '/' && strncmp(spec, "~/", 2) != 0 &&
        strncmp(spec, "./", 2) != 0 && strncmp(spec, "../", 3) != 0)
        return false;

    if (!expand_home_path(spec, out, out_sz)) return false;
    if (is_regular_readable_file(out)) return true;
    out[0] = '\0';
    return false;
}

static bool is_ascii_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' ||
           c == '\r' || c == '\v' || c == '\f';
}

/* Split `cmdbuf` on ASCII whitespace into at most `max_args` tokens,
 * replacing exact "%s" tokens with `sound_path` (or appending `sound_path`
 * when no "%s" token appeared). `argv` must have room for max_args + 2 slots. */
static int build_sound_cmd_argv(char *cmdbuf, char *sound_path,
                                char **argv, int max_args) {
    int argc = 0;
    bool replaced = false;
    char *p = cmdbuf;
    while (*p && argc < max_args) {
        while (*p && is_ascii_space((unsigned char)*p)) p++;
        if (!*p) break;
        char *tok = p;
        while (*p && !is_ascii_space((unsigned char)*p)) p++;
        if (*p) *p++ = '\0';
        if (strcmp(tok, "%s") == 0) {
            argv[argc++] = sound_path;
            replaced = true;
        } else {
            argv[argc++] = tok;
        }
    }
    if (argc == 0) return 0;
    if (!replaced) argv[argc++] = sound_path;
    argv[argc] = NULL;
    return argc;
}

static bool spawn_sound_player(const NotificationCfg *cfg, const char *path) {
    char pathbuf[PATH_MAX];
    size_t plen = strlen(path);
    if (plen == 0 || plen >= sizeof(pathbuf)) return false;
    memcpy(pathbuf, path, plen + 1);

    bool use_custom = cfg->sound_cmd[0] != '\0';
    char cmdbuf[MAX_STRING];
    char *custom_argv[SOUND_CMD_MAX_ARGS + 2];
    if (use_custom) {
        snprintf(cmdbuf, sizeof(cmdbuf), "%s", cfg->sound_cmd);
        if (build_sound_cmd_argv(cmdbuf, pathbuf, custom_argv,
                                 SOUND_CMD_MAX_ARGS) <= 0) {
            NOTIFY_DBG("sound skipped: empty sound_cmd");
            return false;
        }
    }

    int vol = cfg->sound_volume;
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    char pw_vol[16];
    char pa_vol[16];
    snprintf(pw_vol, sizeof(pw_vol), "0.%02d", vol);
    snprintf(pa_vol, sizeof(pa_vol), "%u",
             ((unsigned)vol * 65536u + 50u) / 100u);

    char *pw_argv[6];
    char *pa_argv[6];
    char *ap_argv[5];
    int n = 0;
    pw_argv[n++] = "pw-play";
    if (vol < 100) {
        pw_argv[n++] = "--volume";
        pw_argv[n++] = pw_vol;
    }
    pw_argv[n++] = "--";
    pw_argv[n++] = pathbuf;
    pw_argv[n] = NULL;

    n = 0;
    pa_argv[n++] = "paplay";
    if (vol < 100) {
        pa_argv[n++] = "--volume";
        pa_argv[n++] = pa_vol;
    }
    pa_argv[n++] = "--";
    pa_argv[n++] = pathbuf;
    pa_argv[n] = NULL;

    ap_argv[0] = "aplay";
    ap_argv[1] = "-q";
    ap_argv[2] = "--";
    ap_argv[3] = pathbuf;
    ap_argv[4] = NULL;

    pid_t pid = fork();
    if (pid < 0) {
        NOTIFY_DBG("sound fork failed: %s", strerror(errno));
        return false;
    }
    if (pid == 0) {
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGUSR1, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        setsid();

        int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (devnull >= 0) {
            if (devnull != STDIN_FILENO) dup2(devnull, STDIN_FILENO);
            if (devnull != STDOUT_FILENO) dup2(devnull, STDOUT_FILENO);
            if (devnull != STDERR_FILENO) dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
            else (void)fcntl(devnull, F_SETFD, 0);
        }

        if (use_custom) {
            execvp(custom_argv[0], custom_argv);
            _exit(127);
        }
        execvp("pw-play", pw_argv);
        if (errno != ENOENT) _exit(127);
        execvp("paplay", pa_argv);
        if (errno != ENOENT) _exit(127);
        execvp("aplay", ap_argv);
        _exit(127);
    }
    return true;
}

static void notify_maybe_play_sound(Notify *n, const Notification *nt,
                                    const SoundHints *sh) {
    char choice[512];
    bool play = notify_resolve_sound_choice(&n->cfg, (uint8_t)nt->urgency,
                                            sh->suppress_sound, sh->sound_file,
                                            g_dnd, choice, sizeof(choice));
    if (!play) {
        if (g_dnd)
            NOTIFY_DBG("sound suppressed: DND active");
        else if (n->cfg.respect_sound_hints && sh->suppress_sound)
            NOTIFY_DBG("sound suppressed: suppress-sound hint");
        else
            NOTIFY_DBG("sound suppressed: disabled");
        return;
    }

    if (n->cfg.sound_cooldown_ms > 0 && n->has_played_sound) {
        long long elapsed = nt->time_ms - n->last_sound_ms;
        if (elapsed >= 0 && elapsed < (long long)n->cfg.sound_cooldown_ms) {
            NOTIFY_DBG("sound suppressed: cooldown (%lldms < %dms)",
                       elapsed, n->cfg.sound_cooldown_ms);
            return;
        }
    }

    if (n->cfg.sound_volume <= 0 && !n->cfg.sound_cmd[0]) {
        NOTIFY_DBG("sound suppressed: volume is 0");
        return;
    }

    char resolved[PATH_MAX];
    if (!resolve_sound_asset(choice, resolved, sizeof(resolved))) {
        NOTIFY_DBG("sound asset not found for '%s' (sound-name hint='%s')",
                   choice, sh->sound_name);
        return;
    }

    if (spawn_sound_player(&n->cfg, resolved)) {
        n->last_sound_ms = nt->time_ms;
        n->has_played_sound = true;
        NOTIFY_DBG("playing sound '%s' (urgency=%d vol=%d)",
                   resolved, nt->urgency, n->cfg.sound_volume);
    }
}

static int find_id(Notify *n, int id) {
    for (int i = 0; i < n->count; i++)
        if (n->items[i].id == id) return i;
    return -1;
}

static void free_icon_data(Notification *nt) {
    if (nt->icon_data) {
        cairo_surface_destroy(nt->icon_data);
        nt->icon_data = NULL;
    }
    nt->icon_w = nt->icon_h = 0;
}

static void remove_at(Notify *n, int idx) {
    free_icon_data(&n->items[idx]);
    if (idx < n->count - 1) {
        size_t tail = (size_t)(n->count - idx - 1);
        memmove(&n->items[idx], &n->items[idx + 1], sizeof(n->items[0]) * tail);
    }
    n->count--;
    memset(&n->items[n->count], 0, sizeof(n->items[0]));
}

static void emit_closed(Notify *n, int id, uint32_t reason) {
    if (!n->conn) return;
    DBusMessage *sig = dbus_message_new_signal("/org/freedesktop/Notifications",
            "org.freedesktop.Notifications", "NotificationClosed");
    if (!sig) return;
    dbus_uint32_t uid = (dbus_uint32_t)id;
    dbus_uint32_t ureason = (dbus_uint32_t)reason;
    dbus_message_append_args(sig, DBUS_TYPE_UINT32, &uid,
                             DBUS_TYPE_UINT32, &ureason, DBUS_TYPE_INVALID);
    dbus_send_and_unref(n->conn, sig);
}

static unsigned clamp_u8(double v, unsigned hi) {
    if (v <= 0.0) return 0;
    unsigned u = (unsigned)(v + 0.5);
    return u > hi ? hi : u;
}

/* Convert raw D-Bus image-data bytes (3-channel RGB or 4-channel RGBA,
 * arbitrary rowstride) directly into a premultiplied Cairo ARGB32 surface,
 * area-downscaling to at most NOTIFY_ICON_MAX x NOTIFY_ICON_MAX while
 * preserving aspect ratio (never upscaling). */
static cairo_surface_t *decode_icon_data(const unsigned char *data,
                                         int w, int h, int rs, int ch,
                                         bool use_alpha) {
    int tw = w, th = h;
    if (w > NOTIFY_ICON_MAX || h > NOTIFY_ICON_MAX) {
        if (w >= h) {
            tw = NOTIFY_ICON_MAX;
            th = (int)(((long long)h * NOTIFY_ICON_MAX + w / 2) / w);
        } else {
            th = NOTIFY_ICON_MAX;
            tw = (int)(((long long)w * NOTIFY_ICON_MAX + h / 2) / h);
        }
        if (tw < 1) tw = 1;
        if (th < 1) th = 1;
        if (tw > NOTIFY_ICON_MAX) tw = NOTIFY_ICON_MAX;
        if (th > NOTIFY_ICON_MAX) th = NOTIFY_ICON_MAX;
    }

    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, tw, th);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(s);
        return NULL;
    }

    unsigned char *dst = cairo_image_surface_get_data(s);
    int dstride = cairo_image_surface_get_stride(s);

    if (tw == w && th == h) {
        for (int y = 0; y < h; y++) {
            const unsigned char *srow = data + (size_t)y * (size_t)rs;
            uint32_t *drow = (uint32_t *)(dst + (size_t)y * (size_t)dstride);
            for (int x = 0; x < w; x++) {
                const unsigned char *p = srow + (size_t)x * (size_t)ch;
                unsigned r = p[0];
                unsigned g = p[1];
                unsigned b = p[2];
                unsigned a = use_alpha ? p[3] : 255u;
                if (a != 255u) {
                    r = (r * a + 127u) / 255u;
                    g = (g * a + 127u) / 255u;
                    b = (b * a + 127u) / 255u;
                }
                drow[x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        }
        cairo_surface_mark_dirty(s);
        return s;
    }

    /* Area-averaging box filter directly from the D-Bus byte array into the
     * bounded thumbnail in premultiplied color space (avoids allocating a
     * full-resolution intermediate buffer or Cairo surface). */
    for (int dy = 0; dy < th; dy++) {
        double fy0 = (double)dy * (double)h / (double)th;
        double fy1 = (dy + 1 == th) ? (double)h
                                    : (double)(dy + 1) * (double)h / (double)th;
        int iy0 = (int)fy0;
        int iy1 = (int)fy1;
        if (iy1 >= h) iy1 = h - 1;
        if ((double)iy1 >= fy1 && iy1 > iy0) iy1--;
        double yspan = fy1 - fy0;

        uint32_t *drow = (uint32_t *)(dst + (size_t)dy * (size_t)dstride);

        for (int dx = 0; dx < tw; dx++) {
            double fx0 = (double)dx * (double)w / (double)tw;
            double fx1 = (dx + 1 == tw) ? (double)w
                                        : (double)(dx + 1) * (double)w / (double)tw;
            int ix0 = (int)fx0;
            int ix1 = (int)fx1;
            if (ix1 >= w) ix1 = w - 1;
            if ((double)ix1 >= fx1 && ix1 > ix0) ix1--;
            double area = (fx1 - fx0) * yspan;

            double acc_r = 0.0, acc_g = 0.0, acc_b = 0.0, acc_a = 0.0;
            double w_left = (ix0 == ix1) ? (fx1 - fx0)
                                         : (double)(ix0 + 1) - fx0;
            double w_right = (ix0 == ix1) ? 0.0
                                          : fx1 - (double)ix1;

            for (int sy = iy0; sy <= iy1; sy++) {
                double wy;
                if (iy0 == iy1)     wy = yspan;
                else if (sy == iy0) wy = (double)(iy0 + 1) - fy0;
                else if (sy == iy1) wy = fy1 - (double)iy1;
                else                wy = 1.0;

                const unsigned char *srow = data + (size_t)sy * (size_t)rs;
                const unsigned char *pl = srow + (size_t)ix0 * (size_t)ch;

                if (use_alpha) {
                    unsigned al = pl[3];
                    double rr = w_left * (double)(pl[0] * al);
                    double rg = w_left * (double)(pl[1] * al);
                    double rb = w_left * (double)(pl[2] * al);
                    double ra = w_left * (double)al;

                    if (ix1 > ix0) {
                        uint32_t mr = 0, mg = 0, mb = 0, ma = 0;
                        for (int sx = ix0 + 1; sx < ix1; sx++) {
                            const unsigned char *p = srow + (size_t)sx * (size_t)ch;
                            unsigned a = p[3];
                            mr += p[0] * a;
                            mg += p[1] * a;
                            mb += p[2] * a;
                            ma += a;
                        }
                        const unsigned char *pr = srow + (size_t)ix1 * (size_t)ch;
                        unsigned ar = pr[3];
                        rr += (double)mr + w_right * (double)(pr[0] * ar);
                        rg += (double)mg + w_right * (double)(pr[1] * ar);
                        rb += (double)mb + w_right * (double)(pr[2] * ar);
                        ra += (double)ma + w_right * (double)ar;
                    }
                    acc_r += wy * rr;
                    acc_g += wy * rg;
                    acc_b += wy * rb;
                    acc_a += wy * ra;
                } else {
                    double rr = w_left * (double)pl[0];
                    double rg = w_left * (double)pl[1];
                    double rb = w_left * (double)pl[2];

                    if (ix1 > ix0) {
                        uint32_t mr = 0, mg = 0, mb = 0;
                        for (int sx = ix0 + 1; sx < ix1; sx++) {
                            const unsigned char *p = srow + (size_t)sx * (size_t)ch;
                            mr += p[0];
                            mg += p[1];
                            mb += p[2];
                        }
                        const unsigned char *pr = srow + (size_t)ix1 * (size_t)ch;
                        rr += (double)mr + w_right * (double)pr[0];
                        rg += (double)mg + w_right * (double)pr[1];
                        rb += (double)mb + w_right * (double)pr[2];
                    }
                    acc_r += wy * rr;
                    acc_g += wy * rg;
                    acc_b += wy * rb;
                }
            }

            if (use_alpha) {
                unsigned a = clamp_u8(acc_a / area, 255u);
                double inv = 1.0 / (area * 255.0);
                unsigned r = clamp_u8(acc_r * inv, a);
                unsigned g = clamp_u8(acc_g * inv, a);
                unsigned b = clamp_u8(acc_b * inv, a);
                drow[dx] = (a << 24) | (r << 16) | (g << 8) | b;
            } else {
                double inv = 1.0 / area;
                unsigned r = clamp_u8(acc_r * inv, 255u);
                unsigned g = clamp_u8(acc_g * inv, 255u);
                unsigned b = clamp_u8(acc_b * inv, 255u);
                drow[dx] = (255u << 24) | (r << 16) | (g << 8) | b;
            }
        }
    }

    cairo_surface_mark_dirty(s);
    return s;
}

cairo_surface_t *notify_notification_icon(Notify *n, const Notification *nt) {
    (void)n;
    if (!nt) return NULL;
    if (nt->icon_data) return nt->icon_data;
    if (nt->icon[0])
        return icon_lookup(nt->icon, 24);
    return NULL;
}

static bool parse_hints(Notify *n, DBusMessageIter *iter, Notification *nt,
                        SoundHints *sh) {
    DBusMessageIter arr, val;
    if (!dbus_iter_enter_array(iter, &arr)) return false;
    bool have_image_data = false;
    const char *key = NULL;
    while (dbus_iter_next_dict_entry(&arr, &key, &val)) {
        uint8_t u = 1;
        bool b = false;
        const char *p = NULL;
        DBusMessageIter var;
        if (!strcmp(key, "urgency") && dbus_iter_get_variant_byte(&val, &u)) {
            nt->urgency = u > 2 ? 2 : (int)u;
        } else if (sh && n->cfg.respect_sound_hints &&
                   !strcmp(key, "suppress-sound") &&
                   dbus_iter_get_variant_bool(&val, &b)) {
            sh->suppress_sound = b;
        } else if (sh && n->cfg.respect_sound_hints &&
                   !strcmp(key, "sound-file") &&
                   dbus_iter_get_variant_str(&val, &p)) {
            snprintf(sh->sound_file, sizeof(sh->sound_file), "%s", p);
        } else if (sh && n->cfg.respect_sound_hints &&
                   !strcmp(key, "sound-name") &&
                   dbus_iter_get_variant_str(&val, &p)) {
            snprintf(sh->sound_name, sizeof(sh->sound_name), "%s", p);
        } else if ((!strcmp(key, "image-path") || !strcmp(key, "image_path")) &&
                   dbus_iter_get_variant_str(&val, &p)) {
            snprintf(nt->icon, sizeof(nt->icon), "%s", p);
        } else if ((!strcmp(key, "image-data") ||
                    (!strcmp(key, "icon_data") && !have_image_data)) &&
                   dbus_iter_unwrap_variant(&val, &var) &&
                   dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_STRUCT) {
            DBusMessageIter st;
            dbus_message_iter_recurse(&var, &st);
            dbus_int32_t w = 0, h = 0, stride = 0;
            dbus_bool_t has_alpha = 0;
            dbus_int32_t bits = 0, channels = 0;
            int idx = 0;
            while (dbus_message_iter_get_arg_type(&st) != DBUS_TYPE_INVALID) {
                int t = dbus_message_iter_get_arg_type(&st);
                if (idx == 0 && t == DBUS_TYPE_INT32) dbus_message_iter_get_basic(&st, &w);
                else if (idx == 1 && t == DBUS_TYPE_INT32) dbus_message_iter_get_basic(&st, &h);
                else if (idx == 2 && t == DBUS_TYPE_INT32) dbus_message_iter_get_basic(&st, &stride);
                else if (idx == 3 && t == DBUS_TYPE_BOOLEAN) dbus_message_iter_get_basic(&st, &has_alpha);
                else if (idx == 4 && t == DBUS_TYPE_INT32) dbus_message_iter_get_basic(&st, &bits);
                else if (idx == 5 && t == DBUS_TYPE_INT32) dbus_message_iter_get_basic(&st, &channels);
                else if (idx == 6 && t == DBUS_TYPE_ARRAY &&
                         dbus_message_iter_get_element_type(&st) == DBUS_TYPE_BYTE) {
                    DBusMessageIter bytes;
                    dbus_message_iter_recurse(&st, &bytes);
                    int len = 0;
                    const unsigned char *data = NULL;
                    dbus_message_iter_get_fixed_array(&bytes, &data, &len);
                    int ch = (channels == 3 || channels == 4) ? channels : (has_alpha ? 4 : 3);
                    if (w > 0 && h > 0 && w <= 4096 && h <= 4096 &&
                        (bits == 0 || bits == 8) && data && len > 0) {
                        int min_row = w * ch;
                        int rs = (stride >= min_row) ? stride : min_row;
                        uint64_t need = (uint64_t)(h - 1) * (uint64_t)rs +
                                        (uint64_t)min_row;
                        if ((uint64_t)len >= need) {
                            cairo_surface_t *s = decode_icon_data(
                                data, w, h, rs, ch, ch == 4 && has_alpha);
                            if (s) {
                                free_icon_data(nt);
                                nt->icon_data = s;
                                nt->icon_w = cairo_image_surface_get_width(s);
                                nt->icon_h = cairo_image_surface_get_height(s);
                                if (!strcmp(key, "image-data"))
                                    have_image_data = true;
                            }
                        }
                    }
                }
                idx++;
                dbus_message_iter_next(&st);
            }
        }
    }
    return true;
}

static DBusHandlerResult handle_notify(Notify *n, DBusMessage *msg) {
    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications",
                                    "Notify")) {
        DBusMessageIter it;
        if (!dbus_message_iter_init(msg, &it)) return DBUS_HANDLER_RESULT_HANDLED;
        const char *app = "", *icon = "", *summary = "", *body = "";
        dbus_uint32_t replaces = 0;
        dbus_int32_t expire = -1;
        DBusMessageIter hints_iter;
        bool have_hints = false;

        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING)
            dbus_message_iter_get_basic(&it, &app);
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UINT32)
            dbus_message_iter_get_basic(&it, &replaces);
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING)
            dbus_message_iter_get_basic(&it, &icon);
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING)
            dbus_message_iter_get_basic(&it, &summary);
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING)
            dbus_message_iter_get_basic(&it, &body);
        dbus_message_iter_next(&it);
        /* arg 5: actions (as), unused */
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
            hints_iter = it;
            have_hints = true;
        }
        dbus_message_iter_next(&it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_INT32)
            dbus_message_iter_get_basic(&it, &expire);

        Notification nt;
        memset(&nt, 0, sizeof(nt));
        snprintf(nt.app_name, sizeof(nt.app_name), "%s", app);
        snprintf(nt.icon, sizeof(nt.icon), "%s", icon);
        snprintf(nt.summary, sizeof(nt.summary), "%s", summary);
        strip_markup(body, nt.body, sizeof(nt.body));
        nt.urgency = 1;
        nt.time_ms = render_now_ms();

        SoundHints sh;
        memset(&sh, 0, sizeof(sh));
        if (have_hints)
            parse_hints(n, &hints_iter, &nt, &sh);

        int idx = -1;
        bool replaced = false;
        if (replaces) {
            idx = find_id(n, (int)replaces);
            if (idx >= 0) {
                free_icon_data(&n->items[idx]);
                replaced = true;
            }
        }
        if (idx < 0) {
            while (n->count >= history_limit(n))
                remove_at(n, 0);
            idx = n->count++;
        }
        nt.id = replaced ? (int)replaces : n->next_id++;
        if (expire < 0) expire = 5000;
        nt.expire_at = expire ? nt.time_ms + expire : 0;
        nt.popup = true;
        nt.popup_until = expire ? nt.time_ms + expire : 0;
        n->items[idx] = nt;

        dbus_uint32_t id = (dbus_uint32_t)nt.id;
        DBusMessage *reply = dbus_message_new_method_return(msg);
        if (reply) {
            dbus_message_append_args(reply, DBUS_TYPE_UINT32, &id, DBUS_TYPE_INVALID);
            dbus_send_and_unref(n->conn, reply);
        }
        if (replaces == 0) {
            notify_maybe_play_sound(n, &nt, &sh);
        } else {
            NOTIFY_DBG("sound skipped: replaces=%u", (unsigned)replaces);
        }
        notify_changed(n);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications",
                                    "CloseNotification")) {
        dbus_uint32_t id = 0;
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_UINT32, &id,
                                  DBUS_TYPE_INVALID)) {
            int idx = find_id(n, (int)id);
            if (idx >= 0) {
                remove_at(n, idx);
                emit_closed(n, (int)id, 2);
                notify_changed(n);
            }
        }
        dbus_send_empty_reply(n->conn, msg);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications",
                                    "GetCapabilities")) {
        DBusMessage *reply = dbus_message_new_method_return(msg);
        if (reply) {
            DBusMessageIter it, arr;
            dbus_message_iter_init_append(reply, &it);
            dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &arr);
            const char *caps[] = {
                "body", "body-markup", "icon-static", "persistence", "sound"
            };
            for (size_t i = 0; i < sizeof(caps) / sizeof(caps[0]); i++)
                dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &caps[i]);
            dbus_message_iter_close_container(&it, &arr);
            dbus_send_and_unref(n->conn, reply);
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (dbus_message_is_method_call(msg, "org.freedesktop.Notifications",
                                    "GetServerInformation")) {
        DBusMessage *reply = dbus_message_new_method_return(msg);
        if (reply) {
            const char *name = "mbar";
            const char *vendor = "mangowm";
            const char *version = MBAR_VERSION;
            const char *spec = "1.2";
            dbus_message_append_args(reply, DBUS_TYPE_STRING, &name,
                                     DBUS_TYPE_STRING, &vendor,
                                     DBUS_TYPE_STRING, &version,
                                     DBUS_TYPE_STRING, &spec, DBUS_TYPE_INVALID);
            dbus_send_and_unref(n->conn, reply);
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static DBusHandlerResult notify_filter(DBusConnection *conn, DBusMessage *msg,
                                       void *ud) {
    (void)conn;
    Notify *n = ud;
    return handle_notify(n, msg);
}

Notify *notify_init(const NotificationCfg *cfg, char *err, size_t errlen) {
    Notify *n = calloc(1, sizeof(*n));
    if (!n) return NULL;
    n->cfg = *cfg;
    n->next_id = 1;
    n->count = 0;
    if (err && errlen) err[0] = '\0';

    if (!cfg->enabled) {
        if (err && errlen)
            snprintf(err, errlen, "notifications disabled in config");
        free(n);
        return NULL;
    }

    DBusError derr;
    dbus_error_init(&derr);
    n->conn = dbus_bus_get_private(DBUS_BUS_SESSION, &derr);
    if (!n->conn) {
        if (err && errlen) snprintf(err, errlen, "cannot connect to session bus");
        dbus_error_free(&derr);
        free(n);
        return NULL;
    }
    dbus_connection_set_exit_on_disconnect(n->conn, false);

    const char *path = "/org/freedesktop/Notifications";
    int req = dbus_bus_request_name(n->conn, "org.freedesktop.Notifications",
                                    DBUS_NAME_FLAG_DO_NOT_QUEUE, &derr);
    if (dbus_error_is_set(&derr) ||
        (req != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER &&
         req != DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER)) {
        if (err && errlen)
            snprintf(err, errlen,
                     "another notification daemon owns the bus name");
        dbus_error_free(&derr);
        dbus_connection_close(n->conn);
        dbus_connection_unref(n->conn);
        n->conn = NULL;
        free(n);
        return NULL;
    }
    n->owns_name = true;

    static DBusObjectPathVTable vtable = { NULL, notify_filter, NULL, NULL, NULL, NULL };
    dbus_connection_register_object_path(n->conn, path, &vtable, n);
    return n;
}

void notify_destroy(Notify *n) {
    if (!n) return;
    for (int i = 0; i < n->count; i++) free_icon_data(&n->items[i]);
    if (n->conn) {
        dbus_connection_unregister_object_path(n->conn,
                "/org/freedesktop/Notifications");
        if (n->owns_name)
            dbus_bus_release_name(n->conn, "org.freedesktop.Notifications", NULL);
        dbus_connection_close(n->conn);
        dbus_connection_unref(n->conn);
    }
    free(n);
}

struct DBusConnection *notify_connection(Notify *n) {
    return n ? n->conn : NULL;
}

int notify_fd(Notify *n) {
    int fd = -1;
    if (n && n->conn) dbus_connection_get_unix_fd(n->conn, &fd);
    return fd;
}

void notify_dispatch(Notify *n) {
    if (!n || !n->conn) return;
    /* Non-blocking pump. Outgoing replies are flushed by the D-Bus writable
     * watches attached through dbus_glue; avoid dbus_connection_flush() here
     * because it blocks on a stuck peer. */
    dbus_connection_read_write_dispatch(n->conn, 0);
}

long long notify_next_deadline(Notify *n) {
    long long best = 0;
    if (!n) return 0;
    for (int i = 0; i < n->count; i++) {
        if (!n->items[i].popup) continue;
        long long e = n->items[i].popup_until;
        if (e && (!best || e < best)) best = e;
    }
    return best;
}

static int find_by_id(Notify *n, int id) {
    return find_id(n, id);
}

void notify_tick(Notify *n, long long now_ms) {
    if (!n) return;
    bool changed = false;
    /* Notifications stay in history; only the transient toast state expires. */
    for (int i = n->count - 1; i >= 0; i--) {
        if (n->items[i].popup && n->items[i].popup_until &&
                now_ms >= n->items[i].popup_until) {
            int id = n->items[i].id;
            n->items[i].popup = false;
            emit_closed(n, id, 1);
            changed = true;
        }
    }
    if (changed) notify_changed(n);
}

void notify_set_callback(Notify *n, void (*cb)(void *ud), void *ud) {
    if (!n) return;
    n->cb = cb;
    n->cb_ud = ud;
}

int notify_count(Notify *n) { return n ? n->count : 0; }

int notify_history_limit(Notify *n) { return history_limit(n); }

int notify_max_items(Notify *n) { return dropdown_limit(n); }

const Notification *notify_get(Notify *n, int idx) {
    if (!n || idx < 0 || idx >= n->count) return NULL;
    return &n->items[idx];
}

void notify_dismiss(Notify *n, int id) {
    if (!n) return;
    int idx = find_by_id(n, id);
    if (idx < 0) return;
    remove_at(n, idx);
    emit_closed(n, id, 2);
    notify_changed(n);
}

void notify_clear(Notify *n) {
    if (!n) return;
    while (n->count > 0) {
        int id = n->items[0].id;
        remove_at(n, 0);
        emit_closed(n, id, 2);
    }
    notify_changed(n);
}

int notify_unread(Notify *n) { return n ? n->count : 0; }

int notify_popup_count(Notify *n) {
    if (!n) return 0;
    int c = 0;
    for (int i = 0; i < n->count; i++)
        if (n->items[i].popup) c++;
    return c;
}

int notify_popup_list(Notify *n, const Notification **out, int max) {
    if (!n || !out || max <= 0) return 0;
    int filled = 0;
    for (int i = n->count - 1; i >= 0 && filled < max; i--) {
        if (!n->items[i].popup) continue;
        out[filled++] = &n->items[i];
    }
    return filled;
}

void notify_popup_hide(Notify *n, int id) {
    if (!n) return;
    int idx = find_by_id(n, id);
    if (idx < 0) return;
    if (!n->items[idx].popup) return;
    n->items[idx].popup = false;
    notify_changed(n);
}

int notify_push_local(Notify *n, const char *app_name, const char *summary,
                      const char *body, int urgency, int expire_ms) {
    if (!n) return 0;
    if (urgency < 0) urgency = 0;
    if (urgency > 2) urgency = 2;

    Notification nt;
    memset(&nt, 0, sizeof(nt));
    snprintf(nt.app_name, sizeof(nt.app_name), "%s",
             (app_name && app_name[0]) ? app_name : "mbar");
    snprintf(nt.summary, sizeof(nt.summary), "%s", summary ? summary : "");
    /* Preserve plain-text diagnostic bodies verbatim (e.g. Lua `<eof>`). */
    snprintf(nt.body, sizeof(nt.body), "%s", body ? body : "");
    nt.urgency = urgency;
    nt.time_ms = render_now_ms();

    while (n->count >= history_limit(n))
        remove_at(n, 0);
    int idx = n->count++;

    nt.id = n->next_id++;
    if (expire_ms < 0) expire_ms = 5000;
    nt.expire_at = expire_ms ? nt.time_ms + expire_ms : 0;
    nt.popup = true;
    nt.popup_until = expire_ms ? nt.time_ms + expire_ms : 0;
    n->items[idx] = nt;

    notify_changed(n);
    return nt.id;
}
