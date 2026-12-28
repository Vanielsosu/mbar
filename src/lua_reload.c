/* lua_reload.c — Reactor-driven inotify hot-reload watcher for Lua modules.
 *
 * Watches the resolved Lua module directory and its immediate non-hidden
 * subdirectories for `.lua` file updates (`IN_CLOSE_WRITE | IN_MOVED_TO`).
 * Changes are coalesced across a 150 ms one-shot Reactor debounce timer and
 * delivered as either targeted module names or `NULL` (reload all) when a
 * shared helper (`_*.lua` or a `_`-prefixed subdir) changes.
 */
#if !defined(_POSIX_C_SOURCE) && !defined(_GNU_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "lua_reload.h"

#include <dirent.h>
#include <errno.h>
#include <stdalign.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/vec.h"
#include "log.h"

#define LUA_RELOAD_DEBOUNCE_MS 150
#define LUA_RELOAD_DIR_MAX     1024

typedef struct {
    int   wd;
    char *subdir; /* heap-allocated "<subdir>" name */
} ReloadWatch;

struct LuaReloader {
    Reactor     *reactor;
    LuaReloadFn  cb;
    void        *ud;

    char         dir[LUA_RELOAD_DIR_MAX];
    int          ifd;
    int          root_wd;

    ReloadWatch *watches;
    int          nwatches;
    int          watches_cap;

    char       **pending;
    int          npending;
    int          pending_cap;
    bool         pending_all;

    int          debounce_timer;
    bool         in_callback;
    bool         destroyed;
};

/* ------------------------------------------------------------------ */
/* Path & filename helpers                                             */
/* ------------------------------------------------------------------ */

static void expand_tilde(char *dst, size_t n, const char *src) {
    const char *home = getenv("HOME");
    if (src[0] == '~' && (src[1] == '\0' || src[1] == '/')) {
        if (home && home[0]) snprintf(dst, n, "%s%s", home, src + 1);
        else                 snprintf(dst, n, "%s", src + 1);
    } else {
        snprintf(dst, n, "%s", src);
    }
}

static void strip_trailing_slashes(char *path) {
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/')
        path[--len] = '\0';
}

static bool dir_exists(const char *dir) {
    if (!dir || !dir[0]) return false;
    struct stat st;
    return stat(dir, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Resolve the directory to watch, matching config.c / lua_widget.c:
 * - non-empty `lua_dir`: expand leading `~/` via `$HOME`
 * - NULL/empty: `$XDG_CONFIG_HOME/mbar/widgets` or `$HOME/.config/mbar/widgets`,
 *   falling back to `./modules` (and `/usr/share/mbar/modules`) when the
 *   user config dir does not exist. */
static void resolve_lua_dir(const char *lua_dir, char *out, size_t outsz) {
    if (!out || outsz == 0) return;
    out[0] = '\0';

    if (lua_dir && lua_dir[0]) {
        expand_tilde(out, outsz, lua_dir);
        strip_trailing_slashes(out);
        return;
    }

    char cfg_dir[LUA_RELOAD_DIR_MAX] = "";
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0])
        snprintf(cfg_dir, sizeof(cfg_dir), "%s/mbar/widgets", xdg);
    else if (home && home[0])
        snprintf(cfg_dir, sizeof(cfg_dir), "%s/.config/mbar/widgets", home);
    strip_trailing_slashes(cfg_dir);

    if (cfg_dir[0] && dir_exists(cfg_dir)) {
        snprintf(out, outsz, "%s", cfg_dir);
        return;
    }
    if (dir_exists("modules")) {
        snprintf(out, outsz, "%s", "modules");
        return;
    }
    if (dir_exists("/usr/share/mbar/modules")) {
        snprintf(out, outsz, "%s", "/usr/share/mbar/modules");
        return;
    }
    if (cfg_dir[0])
        snprintf(out, outsz, "%s", cfg_dir);
}

/* True if `name` (length `len`) is a non-hidden `.lua` filename. */
static bool is_valid_lua_filename(const char *name, size_t len) {
    if (!name || len <= 4) return false;
    if (name[0] == '.') return false;
    return memcmp(name + len - 4, ".lua", 4) == 0;
}

/* ------------------------------------------------------------------ */
/* Pending queue & debounce timer                                      */
/* ------------------------------------------------------------------ */

static void clear_pending(LuaReloader *lr) {
    for (int i = 0; i < lr->npending; i++)
        free(lr->pending[i]);
    free(lr->pending);
    lr->pending = NULL;
    lr->npending = 0;
    lr->pending_cap = 0;
    lr->pending_all = false;
}

static void cancel_debounce(LuaReloader *lr) {
    if (lr->debounce_timer > 0 && lr->reactor) {
        reactor_cancel_timer(lr->reactor, lr->debounce_timer);
        lr->debounce_timer = 0;
    }
}

static void on_debounce_timer(void *ud, int timer_id) {
    LuaReloader *lr = ud;
    if (!lr) return;
    if (lr->debounce_timer == timer_id)
        lr->debounce_timer = 0;

    bool reload_all = lr->pending_all;
    lr->pending_all = false;

    char **mods = lr->pending;
    int nmods = lr->npending;
    lr->pending = NULL;
    lr->npending = 0;
    lr->pending_cap = 0;

    if (!lr->cb) {
        for (int i = 0; i < nmods; i++) free(mods[i]);
        free(mods);
        return;
    }

    lr->in_callback = true;
    if (reload_all) {
        for (int i = 0; i < nmods; i++) free(mods[i]);
        free(mods);
        lr->cb(lr->ud, NULL);
    } else {
        for (int i = 0; i < nmods; i++) {
            if (!lr->destroyed)
                lr->cb(lr->ud, mods[i]);
            free(mods[i]);
        }
        free(mods);
    }
    lr->in_callback = false;

    if (lr->destroyed)
        free(lr);
}

static void schedule_debounce(LuaReloader *lr) {
    if (!lr || !lr->reactor) return;
    cancel_debounce(lr);
    lr->debounce_timer = reactor_add_timer(lr->reactor, LUA_RELOAD_DEBOUNCE_MS,
                                           false, on_debounce_timer, lr);
    if (lr->debounce_timer <= 0) {
        log_warn("lua_reload: failed to schedule debounce timer\n");
        lr->debounce_timer = 0;
    }
}

static void queue_all(LuaReloader *lr) {
    lr->pending_all = true;
    schedule_debounce(lr);
}

static void queue_module(LuaReloader *lr, const char *mod, size_t modlen) {
    if (!lr || !mod || modlen == 0) return;
    if (mod[0] == '_') {
        queue_all(lr);
        return;
    }
    if (lr->pending_all) {
        schedule_debounce(lr);
        return;
    }
    for (int i = 0; i < lr->npending; i++) {
        if (strlen(lr->pending[i]) == modlen &&
            memcmp(lr->pending[i], mod, modlen) == 0) {
            schedule_debounce(lr);
            return;
        }
    }
    char *copy = malloc(modlen + 1);
    if (!copy) {
        queue_all(lr);
        return;
    }
    memcpy(copy, mod, modlen);
    copy[modlen] = '\0';
    if (!VEC_GROW(lr->pending, lr->pending_cap, lr->npending + 1, 8)) {
        free(copy);
        queue_all(lr);
        return;
    }
    lr->pending[lr->npending++] = copy;
    schedule_debounce(lr);
}

/* ------------------------------------------------------------------ */
/* Watch table management                                              */
/* ------------------------------------------------------------------ */

static void free_watches_table(LuaReloader *lr) {
    for (int i = 0; i < lr->nwatches; i++)
        free(lr->watches[i].subdir);
    free(lr->watches);
    lr->watches = NULL;
    lr->nwatches = 0;
    lr->watches_cap = 0;
}

static const char *find_watch_subdir(const LuaReloader *lr, int wd) {
    for (int i = 0; i < lr->nwatches; i++) {
        if (lr->watches[i].wd == wd)
            return lr->watches[i].subdir;
    }
    return NULL;
}

static void remove_watch_by_wd(LuaReloader *lr, int wd) {
    for (int i = 0; i < lr->nwatches; i++) {
        if (lr->watches[i].wd == wd) {
            free(lr->watches[i].subdir);
            lr->watches[i] = lr->watches[lr->nwatches - 1];
            lr->nwatches--;
            return;
        }
    }
}

static void add_subdir_watch(LuaReloader *lr, const char *subdir) {
    if (!lr || lr->ifd < 0 || !subdir || !subdir[0] || subdir[0] == '.')
        return;

    for (int i = 0; i < lr->nwatches; i++) {
        if (strcmp(lr->watches[i].subdir, subdir) == 0)
            return;
    }

    char path[LUA_RELOAD_DIR_MAX + 256];
    int n = snprintf(path, sizeof(path), "%s/%s", lr->dir, subdir);
    if (n < 0 || (size_t)n >= sizeof(path)) return;

    if (!dir_exists(path)) return;

    int wd = inotify_add_watch(lr->ifd, path, IN_CLOSE_WRITE | IN_MOVED_TO);
    if (wd < 0) {
        log_info("lua_reload: cannot watch subdir '%s': %s\n",
                 path, strerror(errno));
        return;
    }

    /* If another entry already maps this wd (e.g. symlink to same inode), keep it. */
    if (wd == lr->root_wd || find_watch_subdir(lr, wd) != NULL)
        return;

    char *dup = strdup(subdir);
    if (!dup) {
        inotify_rm_watch(lr->ifd, wd);
        return;
    }
    if (!VEC_GROW(lr->watches, lr->watches_cap, lr->nwatches + 1, 8)) {
        free(dup);
        inotify_rm_watch(lr->ifd, wd);
        return;
    }
    lr->watches[lr->nwatches].wd = wd;
    lr->watches[lr->nwatches].subdir = dup;
    lr->nwatches++;
}

static void scan_subdirs(LuaReloader *lr) {
    DIR *d = opendir(lr->dir);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '\0' || ent->d_name[0] == '.') continue;
        add_subdir_watch(lr, ent->d_name);
    }
    closedir(d);
}

static void stop_watches(LuaReloader *lr) {
    if (lr->ifd >= 0) {
        if (lr->reactor)
            reactor_del_fd(lr->reactor, lr->ifd);
        close(lr->ifd);
        lr->ifd = -1;
    }
    lr->root_wd = -1;
    free_watches_table(lr);
}

static void on_inotify_event(void *ud, int fd, EventMask events);

static void start_watches(LuaReloader *lr) {
    if (!lr || !lr->dir[0]) return;
    if (!dir_exists(lr->dir)) {
        log_info("lua_reload: dir '%s' does not exist; watcher idle\n", lr->dir);
        return;
    }

    int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (ifd < 0) {
        log_warn("lua_reload: inotify_init1 failed: %s\n", strerror(errno));
        return;
    }

    uint32_t root_mask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE |
                         IN_DELETE_SELF | IN_MOVE_SELF;
    int rwd = inotify_add_watch(ifd, lr->dir, root_mask);
    if (rwd < 0) {
        log_info("lua_reload: cannot watch '%s': %s\n", lr->dir, strerror(errno));
        close(ifd);
        return;
    }

    if (!reactor_add_fd(lr->reactor, ifd, EV_READ, on_inotify_event, lr)) {
        log_warn("lua_reload: failed to register inotify fd on reactor\n");
        close(ifd);
        return;
    }

    lr->ifd = ifd;
    lr->root_wd = rwd;
    scan_subdirs(lr);
    log_info("lua_reload: watching '%s' (+%d subdirs)\n", lr->dir, lr->nwatches);
}

/* ------------------------------------------------------------------ */
/* Reactor fd callback                                                 */
/* ------------------------------------------------------------------ */

static void handle_inotify_record(LuaReloader *lr,
                                  const struct inotify_event *ev,
                                  const char *name, size_t namelen,
                                  bool *root_gone) {
    if (ev->mask & IN_Q_OVERFLOW) {
        queue_all(lr);
        return;
    }

    if (ev->mask & IN_IGNORED) {
        if (ev->wd == lr->root_wd) lr->root_wd = -1;
        else                       remove_watch_by_wd(lr, ev->wd);
        return;
    }

    if (ev->wd == lr->root_wd) {
        if (ev->mask & (IN_DELETE_SELF | IN_MOVE_SELF)) {
            *root_gone = true;
            return;
        }
        if ((ev->mask & IN_ISDIR) && (ev->mask & (IN_CREATE | IN_MOVED_TO))) {
            if (namelen > 0 && name[0] != '.') {
                char sub[256];
                if (namelen < sizeof(sub)) {
                    memcpy(sub, name, namelen);
                    sub[namelen] = '\0';
                    add_subdir_watch(lr, sub);
                }
            }
            return;
        }
        if (!(ev->mask & IN_ISDIR) && (ev->mask & (IN_CLOSE_WRITE | IN_MOVED_TO))) {
            if (is_valid_lua_filename(name, namelen))
                queue_module(lr, name, namelen - 4);
        }
        return;
    }

    const char *subdir = find_watch_subdir(lr, ev->wd);
    if (!subdir) return;

    if (!(ev->mask & IN_ISDIR) && (ev->mask & (IN_CLOSE_WRITE | IN_MOVED_TO))) {
        if (is_valid_lua_filename(name, namelen))
            queue_module(lr, subdir, strlen(subdir));
    }
}

static void on_inotify_event(void *ud, int fd, EventMask events) {
    LuaReloader *lr = ud;
    if (!lr || fd != lr->ifd) return;

    if (events & (EV_ERR | EV_HUP)) {
        log_warn("lua_reload: inotify fd error/hup; stopping watcher\n");
        stop_watches(lr);
        return;
    }
    if (!(events & EV_READ)) return;

    alignas(struct inotify_event) unsigned char buf[4096];
    bool root_gone = false;

    for (;;) {
        ssize_t n = read(lr->ifd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) continue;
            log_warn("lua_reload: read failed: %s\n", strerror(errno));
            break;
        }
        if (n == 0) break;

        size_t pos = 0;
        while (pos + sizeof(struct inotify_event) <= (size_t)n) {
            struct inotify_event ev;
            memcpy(&ev, buf + pos, sizeof(ev));
            size_t step = sizeof(ev) + (size_t)ev.len;
            if (step > (size_t)n - pos) break;

            const char *name = "";
            size_t namelen = 0;
            if (ev.len > 0) {
                name = (const char *)(buf + pos + sizeof(ev));
                namelen = strnlen(name, ev.len);
            }
            handle_inotify_record(lr, &ev, name, namelen, &root_gone);
            pos += step;
        }
    }

    if (root_gone) {
        log_info("lua_reload: watched dir '%s' was moved or deleted\n", lr->dir);
        stop_watches(lr);
        /* If a replacement directory already exists at the same path, re-arm. */
        if (dir_exists(lr->dir)) {
            start_watches(lr);
            queue_all(lr);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

LuaReloader *lua_reload_create(Reactor *r, const char *lua_dir,
                               LuaReloadFn cb, void *ud) {
    if (!r) return NULL;
    LuaReloader *lr = calloc(1, sizeof(*lr));
    if (!lr) return NULL;

    lr->reactor = r;
    lr->cb = cb;
    lr->ud = ud;
    lr->ifd = -1;
    lr->root_wd = -1;

    resolve_lua_dir(lua_dir, lr->dir, sizeof(lr->dir));
    start_watches(lr);
    return lr;
}

void lua_reload_set_dir(LuaReloader *lr, const char *lua_dir) {
    if (!lr || lr->destroyed) return;

    char resolved[LUA_RELOAD_DIR_MAX];
    resolve_lua_dir(lua_dir, resolved, sizeof(resolved));

    if (strcmp(resolved, lr->dir) == 0) {
        if (lr->root_wd >= 0 || !dir_exists(resolved))
            return;
    }

    stop_watches(lr);
    cancel_debounce(lr);
    clear_pending(lr);
    memcpy(lr->dir, resolved, sizeof(lr->dir));
    start_watches(lr);
}

void lua_reload_destroy(LuaReloader *lr) {
    if (!lr) return;
    cancel_debounce(lr);
    stop_watches(lr);
    clear_pending(lr);
    lr->cb = NULL;
    lr->ud = NULL;
    if (lr->in_callback) {
        lr->destroyed = true;
        return;
    }
    free(lr);
}
