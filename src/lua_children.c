/* lua_children.c — child-process plumbing for Lua widgets: panel.exec(),
 * panel.watch() (event-driven long-running children) and panel.exec_async()
 * (one-shot non-blocking commands), plus the poll-fd helpers used by the
 * main loop. Extracted from lua_widget.c. */

#include "log.h"
#include "lua_widget.h"
#include "lua_widget_internal.h"

#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>
#include <poll.h>
#include <unistd.h>

#include "bar.h"
#include "core/vec.h"
#include "render.h"
#include "widget.h"
#include "widgets/widget_int.h"

static bool lw_spawn_pipe(const char *cmd, bool new_pgroup,
                          int *out_fd, pid_t *out_pid, const char *what);

/* panel.exec(cmd) -> string|nil. Runs cmd through /bin/sh -c, reads stdout
 * (capped at LUA_EXEC_MAX bytes), trims trailing CR/LF, returns it as a Lua
 * string. Uses the same fork/pipe path as panel.watch() so the child does not
 * inherit the panel's blocked signal mask or SIGCHLD=SIG_IGN (popen() leaves
 * both in place and then waits in a context where waitpid() fails). */
int l_panel_exec(lua_State *ls) {
    const char *cmd = luaL_checkstring(ls, 1);
    int fd = -1;
    pid_t pid = 0;
    if (!lw_spawn_pipe(cmd, true, &fd, &pid, "exec")) {
        lua_pushnil(ls);
        return 1;
    }

    char buf[LUA_EXEC_MAX + 1];
    size_t total = 0;
    while (total < LUA_EXEC_MAX) {
        ssize_t n = read(fd, buf + total, LUA_EXEC_MAX - total);
        if (n > 0) {
            total += (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd p = { .fd = fd, .events = POLLIN };
            if (poll(&p, 1, -1) < 0 && errno != EINTR) break;
        } else {
            break; /* EOF or read error */
        }
    }
    /* Output cap reached: stop a chatty command instead of letting it run on. */
    if (total >= LUA_EXEC_MAX && pid > 0) kill(-pid, SIGTERM);
    close(fd);
    buf[total] = '\0';

    /* Trim trailing CR/LF. */
    while (total > 0 && (buf[total - 1] == '\n' || buf[total - 1] == '\r'))
        total--;
    buf[total] = '\0';

    lua_pushlstring(ls, buf, total);
    return 1;
}

/* ------------------------------------------------------------------ */
/* panel.watch(cmd, callback) — deduplicated event-driven children    */
/* ------------------------------------------------------------------ */

static void lw_shared_watch_close_child(SharedWatch *sw) {
    if (sw->fd >= 0) {
        close(sw->fd);
        sw->fd = -1;
    }
    if (sw->pid > 0) {
        kill(-sw->pid, SIGTERM);
        sw->pid = 0;
    }
    bytebuf_clear(&sw->buf);
}

static void lw_shared_watch_destroy(LuaHost *h, SharedWatch *sw) {
    if (!sw) return;
    if (h) {
        for (int i = 0; i < h->nshared_watches; i++) {
            if (h->shared_watches[i] == sw) {
                h->shared_watches[i] = h->shared_watches[h->nshared_watches - 1];
                h->shared_watches[h->nshared_watches - 1] = NULL;
                h->nshared_watches--;
                break;
            }
        }
    }
    lw_shared_watch_close_child(sw);
    bytebuf_free(&sw->buf);
    if (h && h->L) {
        for (int i = 0; i < sw->nsubs; i++) {
            if (sw->subs[i].cb_ref != LUA_NOREF)
                luaL_unref(h->L, LUA_REGISTRYINDEX, sw->subs[i].cb_ref);
        }
    }
    free(sw->subs);
    free(sw->cmd);
    free(sw);
}

static SharedWatch *lw_shared_watch_find(LuaHost *h, const char *cmd) {
    for (int i = 0; i < h->nshared_watches; i++) {
        SharedWatch *sw = h->shared_watches[i];
        if (sw && !sw->dead_pending && sw->cmd && strcmp(sw->cmd, cmd) == 0)
            return sw;
    }
    return NULL;
}

static bool lw_shared_watch_add_sub(SharedWatch *sw, LuaWidgetData *owner,
                                    int cb_ref) {
    if (!VEC_GROW(sw->subs, sw->subs_cap, sw->nsubs + 1, 4)) return false;
    sw->subs[sw->nsubs].owner = owner;
    sw->subs[sw->nsubs].cb_ref = cb_ref;
    sw->nsubs++;
    return true;
}

extern char **environ;

/* Return true if `cmd` contains any shell metacharacter, quote, escape,
 * variable/command substitution, glob, or assignment that requires `/bin/sh`. */
static bool lw_needs_shell(const char *cmd) {
    if (!cmd || !cmd[0]) return true;
    for (const char *p = cmd; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '|' || c == '&' || c == ';' || c == '<' || c == '>' ||
            c == '(' || c == ')' || c == '$' || c == '`' || c == '"' ||
            c == '\'' || c == '\\' || c == '*' || c == '?' || c == '[' ||
            c == ']' || c == '{' || c == '}' || c == '~' || c == '#' ||
            c == '=' || c == '\n' || c == '\r') {
            return true;
        }
    }
    return false;
}

/* Split a plain command (no shell metacharacters) on ASCII whitespace into a
 * NULL-terminated argv array. Returns argc (> 0) on success, 0 on failure. */
static int lw_split_simple_cmd(const char *cmd, char **buf_out,
                               char ***argv_out) {
    char *copy = strdup(cmd);
    if (!copy) return 0;

    int cap = 16, argc = 0;
    char **argv = malloc((size_t)cap * sizeof(*argv));
    if (!argv) {
        free(copy);
        return 0;
    }

    char *p = copy;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (!VEC_GROW(argv, cap, argc + 2, 16)) {
            free(argv);
            free(copy);
            return 0;
        }
        argv[argc++] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = '\0';
    }
    if (argc == 0) {
        free(argv);
        free(copy);
        return 0;
    }
    argv[argc] = NULL;
    *buf_out = copy;
    *argv_out = argv;
    return argc;
}

/* Spawn `cmd` with stdout connected to a non-blocking CLOEXEC pipe using
 * posix_spawn() (avoiding fork() page-table CoW faults). Plain commands with
 * no shell metacharacters bypass `/bin/sh -c` via posix_spawnp(). Optionally
 * places the child in its own process group so kill(-pid, ...) terminates any
 * grandchildren (e.g. pactl, playerctl, nmcli). */
static bool lw_spawn_pipe(const char *cmd, bool new_pgroup,
                          int *out_fd, pid_t *out_pid, const char *what) {
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) {
        log_warn("lua: %s: pipe2() failed: %s\n", what, strerror(errno));
        return false;
    }

    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    if (posix_spawn_file_actions_init(&fa) != 0) {
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }
    if (posix_spawnattr_init(&attr) != 0) {
        posix_spawn_file_actions_destroy(&fa);
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }

    posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addclose(&fa, pfd[0]);
    if (pfd[1] != STDOUT_FILENO) {
        posix_spawn_file_actions_adddup2(&fa, pfd[1], STDOUT_FILENO);
        posix_spawn_file_actions_addclose(&fa, pfd[1]);
    }

    sigset_t empty, dfl;
    sigemptyset(&empty);
    sigemptyset(&dfl);
    sigaddset(&dfl, SIGCHLD);
    sigaddset(&dfl, SIGINT);
    sigaddset(&dfl, SIGTERM);
    sigaddset(&dfl, SIGHUP);
    sigaddset(&dfl, SIGUSR1);

    short sflags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
    if (new_pgroup) {
        sflags |= POSIX_SPAWN_SETPGROUP;
        posix_spawnattr_setpgroup(&attr, 0);
    }
    posix_spawnattr_setflags(&attr, sflags);
    posix_spawnattr_setsigmask(&attr, &empty);
    posix_spawnattr_setsigdefault(&attr, &dfl);

    pid_t pid = -1;
    int rc = 0;
    if (!lw_needs_shell(cmd)) {
        char *argbuf = NULL;
        char **argv = NULL;
        if (lw_split_simple_cmd(cmd, &argbuf, &argv) > 0) {
            rc = posix_spawnp(&pid, argv[0], &fa, &attr, argv, environ);
            free(argv);
            free(argbuf);
            /* Fall back to /bin/sh on ENOENT/ENOEXEC so shell builtins,
             * shebang-less scripts, and missing-command EOF semantics match
             * `/bin/sh -c` identically. */
            if (rc == ENOENT || rc == ENOEXEC) {
                char *sh_argv[] = { "sh", "-c", (char *)cmd, NULL };
                rc = posix_spawn(&pid, "/bin/sh", &fa, &attr, sh_argv, environ);
            }
        } else {
            char *sh_argv[] = { "sh", "-c", (char *)cmd, NULL };
            rc = posix_spawn(&pid, "/bin/sh", &fa, &attr, sh_argv, environ);
        }
    } else {
        char *sh_argv[] = { "sh", "-c", (char *)cmd, NULL };
        rc = posix_spawn(&pid, "/bin/sh", &fa, &attr, sh_argv, environ);
    }

    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);

    if (rc != 0) {
        log_warn("lua: %s: posix_spawn() failed: %s\n", what, strerror(rc));
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }

    /* Parent: keep the read end only, non-blocking. */
    close(pfd[1]);
    int flags = fcntl(pfd[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pfd[0], F_SETFL, flags | O_NONBLOCK);
    *out_fd = pfd[0];
    *out_pid = pid;
    return true;
}

static bool lw_watch_spawn(SharedWatch *sw) {
    if (!lw_spawn_pipe(sw->cmd, true, &sw->fd, &sw->pid, "watch"))
        return false;
    bytebuf_clear(&sw->buf);
    sw->respawn_at = 0;
    return true;
}

/* panel.watch(cmd, callback) -> true | nil.
 * Runs cmd as `/bin/sh -c <cmd>` with stdout piped back, deduplicated across
 * all widgets watching the exact same `cmd` string. Every attached callback is
 * invoked with one line (string, no trailing '\n') per stdout line, and every
 * notified widget's text is refreshed after each batch of lines. The owning
 * widget comes from the closure upvalue; returns nil without one. */
int l_panel_watch(lua_State *ls) {
    const char *cmd = luaL_checkstring(ls, 1);
    luaL_checktype(ls, 2, LUA_TFUNCTION);
    LuaWidgetData *d = lw_ctx_data(ls);
    if (!d) {
        log_warn("lua: panel.watch() called without a widget module context\n");
        lua_pushnil(ls);
        return 1;
    }
    LuaHost *h = lua_host();
    SharedWatch *sw = lw_shared_watch_find(h, cmd);
    if (sw) {
        lua_pushvalue(ls, 2);
        int cb_ref = luaL_ref(ls, LUA_REGISTRYINDEX);
        if (!lw_shared_watch_add_sub(sw, d, cb_ref)) {
            luaL_unref(ls, LUA_REGISTRYINDEX, cb_ref);
            log_warn("[lua] widget '%s': panel.watch(): out of memory\n",
                     d->name);
            lua_pushnil(ls);
            return 1;
        }
        lua_pushboolean(ls, 1);
        return 1;
    }

    if (!VEC_GROW(h->shared_watches, h->shared_watches_cap,
                  h->nshared_watches + 1, 8)) {
        log_warn("[lua] widget '%s': panel.watch(): out of memory\n",
                 d->name);
        lua_pushnil(ls);
        return 1;
    }

    sw = calloc(1, sizeof(*sw));
    if (!sw) {
        log_warn("[lua] widget '%s': panel.watch(): out of memory\n", d->name);
        lua_pushnil(ls);
        return 1;
    }
    sw->fd = -1;
    bytebuf_init(&sw->buf);
    sw->cmd = strdup(cmd);
    if (!sw->cmd) {
        free(sw);
        log_warn("[lua] widget '%s': panel.watch(): out of memory\n", d->name);
        lua_pushnil(ls);
        return 1;
    }
    lua_pushvalue(ls, 2);
    int cb_ref = luaL_ref(ls, LUA_REGISTRYINDEX);
    if (!lw_shared_watch_add_sub(sw, d, cb_ref)) {
        luaL_unref(ls, LUA_REGISTRYINDEX, cb_ref);
        free(sw->cmd);
        free(sw);
        log_warn("[lua] widget '%s': panel.watch(): out of memory\n", d->name);
        lua_pushnil(ls);
        return 1;
    }
    if (!lw_watch_spawn(sw)) {
        lw_shared_watch_destroy(h, sw);
        lua_pushnil(ls);
        return 1;
    }
    h->shared_watches[h->nshared_watches++] = sw;
    lua_pushboolean(ls, 1);
    return 1;
}

/* ------------------------------------------------------------------ */
/* panel.exec_async(cmd, callback) — one-shot async commands          */
/* ------------------------------------------------------------------ */

/* panel.exec_async(cmd, callback) -> true | nil.
 * Runs cmd as `/bin/sh -c <cmd>` with stdout piped back (non-blocking); the
 * callback is invoked exactly once in the main loop when stdout reaches EOF,
 * with the accumulated output (capped at LUA_EXEC_MAX bytes, trailing CR/LF
 * trimmed) as one Lua string. Jobs are kept in a dynamic per-widget array
 * (no fixed cap); the owning widget comes from the closure upvalue. Returns
 * nil without a widget context, or on pipe/fork/alloc failure. */
int l_panel_exec_async(lua_State *ls) {
    const char *cmd = luaL_checkstring(ls, 1);
    luaL_checktype(ls, 2, LUA_TFUNCTION);
    LuaWidgetData *d = lw_ctx_data(ls);
    if (!d) {
        log_warn("lua: panel.exec_async() called without a widget module context\n");
        lua_pushnil(ls);
        return 1;
    }
    if (!VEC_GROW(d->execs, d->execs_cap, d->nexecs + 1, 4)) {
        log_warn("[lua] widget '%s': panel.exec_async(): out of memory\n",
                 d->name);
        lua_pushnil(ls);
        return 1;
    }
    LuaExecAsync *e = &d->execs[d->nexecs];
    memset(e, 0, sizeof(*e));
    e->fd = -1;
    e->pid = 0;
    e->ref = LUA_NOREF;
    e->cmd = strdup(cmd);
    bytebuf_init(&e->out);
    if (!e->cmd) {
        log_warn("[lua] widget '%s': panel.exec_async(): out of memory\n",
                 d->name);
        lua_pushnil(ls);
        return 1;
    }
    lua_pushvalue(ls, 2);
    e->ref = luaL_ref(ls, LUA_REGISTRYINDEX);

    if (!lw_spawn_pipe(e->cmd, false, &e->fd, &e->pid, "exec_async")) {
        luaL_unref(ls, LUA_REGISTRYINDEX, e->ref);
        e->ref = LUA_NOREF;
        free(e->cmd);
        e->cmd = NULL;
        lua_pushnil(ls);
        return 1;
    }
    d->nexecs++;
    lua_pushboolean(ls, 1);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Watch plumbing for the main loop (poll fds, line dispatch)          */
/* ------------------------------------------------------------------ */

static void lw_watch_refresh(LuaWidgetData *d) {
    if (!d || d->broken) return;
    if (refresh_text(d) && d->bar) bar_redraw(d->bar);
    if (d->widget && d->bar && bar_dropdown_is_open(d->bar) &&
        bar_dropdown_owner(d->bar) == d->widget && d->dd_drag_item < 0) {
        lw_refresh_open_dropdown(d);
    }
}

/* Close a dead pipe and schedule a lazy respawn. */
static void lw_watch_mark_dead(SharedWatch *sw) {
    lw_shared_watch_close_child(sw);
    sw->respawn_at = render_now_ms() + LUA_WATCH_RESPAWN_MS;
}

/* Invoke one subscriber's stored callback for one complete line; errors are
 * logged and do not stop fan-out or the loop. */
static void lw_watch_call(LuaWidgetData *d, int cb_ref,
                          const char *line, size_t len) {
    lua_State *ls = lua_host()->L;
    if (!d || cb_ref == LUA_NOREF || !ls) return;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, cb_ref);
    if (!lua_isfunction(ls, -1)) { lua_pop(ls, 1); return; }
    lua_pushlstring(ls, line, len);
    int rc = lua_pcall(ls, 1, 0, 0);
    if (rc != LUA_OK) {
        const char *err = lua_tostring(ls, -1);
        lw_log(d, "watch callback", err);
        lua_pop(ls, 1);
    }
}

static bool lw_owner_alive(const LuaHost *h, const LuaWidgetData *owner) {
    if (!owner) return false;
    for (int i = 0; i < h->nwidgets; i++)
        if (h->widgets[i] == owner) return true;
    return false;
}

/* Fan out one complete line to every subscriber attached to sw. Snapshots the
 * subscriber list before calling into Lua so callbacks may safely add watches
 * or detach widgets without invalidating iteration. */
static void lw_watch_fanout_line(SharedWatch *sw, const char *line, size_t len) {
    int snap_n = sw->nsubs;
    if (snap_n <= 0) return;
    SharedWatchSub stack_snap[16];
    SharedWatchSub *snap = stack_snap;
    if (snap_n > (int)(sizeof(stack_snap) / sizeof(stack_snap[0]))) {
        snap = malloc((size_t)snap_n * sizeof(*snap));
        if (!snap) return;
    }
    memcpy(snap, sw->subs, (size_t)snap_n * sizeof(*snap));
    for (int si = 0; si < snap_n; si++) {
        bool still_attached = false;
        for (int k = 0; k < sw->nsubs; k++) {
            if (sw->subs[k].owner == snap[si].owner &&
                sw->subs[k].cb_ref == snap[si].cb_ref) {
                still_attached = true;
                break;
            }
        }
        if (!still_attached) continue;
        lw_watch_call(snap[si].owner, snap[si].cb_ref, line, len);
    }
    if (snap != stack_snap) free(snap);
}

/* Refresh each unique widget owner still attached to sw once after a batch. */
static void lw_watch_refresh_owners(LuaHost *h, SharedWatch *sw) {
    int max_owners = sw->nsubs;
    if (max_owners <= 0) return;
    LuaWidgetData *stack_owners[16];
    LuaWidgetData **owners = stack_owners;
    if (max_owners > (int)(sizeof(stack_owners) / sizeof(stack_owners[0]))) {
        owners = malloc((size_t)max_owners * sizeof(*owners));
        if (!owners) return;
    }
    int nowners = 0;
    for (int i = 0; i < sw->nsubs; i++) {
        LuaWidgetData *o = sw->subs[i].owner;
        if (!o) continue;
        bool dup = false;
        for (int j = 0; j < nowners; j++) {
            if (owners[j] == o) { dup = true; break; }
        }
        if (!dup) owners[nowners++] = o;
    }
    for (int i = 0; i < nowners; i++) {
        if (lw_owner_alive(h, owners[i]))
            lw_watch_refresh(owners[i]);
    }
    if (owners != stack_owners) free(owners);
}

/* Drain one ready SharedWatch pipe: read up to 16 KiB, split into lines
 * (heap-grown ByteBuf capped at LUA_WATCH_MAX), fan each line out to every
 * attached subscriber, then refresh each notified widget once. */
static void lw_watch_drain(SharedWatch *sw) {
    if (!sw || sw->in_drain || sw->dead_pending || sw->fd < 0) return;
    LuaHost *h = lua_host();
    sw->in_drain = true;
    bool dead = false;
    bool any = false;
    char buf[4096];
    size_t total = 0;
    while (total < 16384 && !sw->dead_pending && sw->fd >= 0) {
        ssize_t n = read(sw->fd, buf, sizeof(buf));
        if (n > 0) {
            total += (size_t)n;
            size_t pos = 0;
            while (pos < (size_t)n && !sw->dead_pending) {
                const char *nl = memchr(buf + pos, '\n', (size_t)n - pos);
                if (!nl) {
                    (void)bytebuf_append_capped(&sw->buf, buf + pos,
                                                (size_t)n - pos, LUA_WATCH_MAX);
                    break;
                }
                size_t chunk = (size_t)(nl - (buf + pos));
                if (chunk > 0) {
                    (void)bytebuf_append_capped(&sw->buf, buf + pos, chunk,
                                                LUA_WATCH_MAX);
                }
                size_t llen = sw->buf.len;
                char stack_line[512];
                char *line = stack_line;
                if (llen >= sizeof(stack_line)) {
                    line = malloc(llen + 1);
                    if (!line) {
                        bytebuf_clear(&sw->buf);
                        pos = (size_t)(nl - buf) + 1;
                        continue;
                    }
                }
                if (llen > 0 && sw->buf.data)
                    memcpy(line, sw->buf.data, llen);
                line[llen] = '\0';
                bytebuf_clear(&sw->buf);
                lw_watch_fanout_line(sw, line, llen);
                if (line != stack_line) free(line);
                any = true;
                pos = (size_t)(nl - buf) + 1;
            }
            continue;
        }
        if (n == 0) { dead = true; break; }        /* EOF */
        if (errno != EAGAIN && errno != EWOULDBLOCK) { dead = true; break; }
        break;                                      /* would block: done */
    }
    if (dead && !sw->dead_pending) lw_watch_mark_dead(sw);
    if (any && !sw->dead_pending) lw_watch_refresh_owners(h, sw);
    sw->in_drain = false;
    if (sw->dead_pending || sw->nsubs == 0)
        lw_shared_watch_destroy(h, sw);
}

/* ------------------------------------------------------------------ */
/* panel.exec_async() plumbing for the main loop (poll fds, EOF        */
/* dispatch). Jobs live in a per-widget dynamic array; lua_widget_     */
/* watch_fds() exposes their fds, lua_widget_watch_handle() drains     */
/* them and fires the callback once at EOF.                             */
/* ------------------------------------------------------------------ */

/* Invoke one finished job's callback with its accumulated output and release
 * the callback reference. Errors are logged and do not crash the loop.
 * The callback runs in its module's per-widget environment, so it may call
 * panel.exec_async() again. */
static void lw_exec_invoke(LuaWidgetData *d, int ref,
                           const char *buf, size_t len) {
    lua_State *ls = lua_host()->L;
    if (ref == LUA_NOREF || !ls) return;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, ref);
    if (lua_isfunction(ls, -1)) {
        lua_pushlstring(ls, buf, len);
        int rc = lua_pcall(ls, 1, 0, 0);
        if (rc != LUA_OK) {
            const char *err = lua_tostring(ls, -1);
            lw_log(d, "exec_async callback", err);
            lua_pop(ls, 1);
        }
    } else {
        lua_pop(ls, 1); /* non-function callback value */
    }
    luaL_unref(ls, LUA_REGISTRYINDEX, ref);
}

/* Free one finished job: close the fd, kill any surviving child, release the
 * callback reference and the command copy, then compact the array. */
static void lw_exec_free(LuaWidgetData *d, int idx) {
    LuaExecAsync *e = &d->execs[idx];
    if (e->fd >= 0) close(e->fd);
    if (e->pid > 0) kill(e->pid, SIGTERM);
    if (e->ref != LUA_NOREF && lua_host()->L)
        luaL_unref(lua_host()->L, LUA_REGISTRYINDEX, e->ref);
    free(e->cmd);
    bytebuf_free(&e->out);
    if (idx < d->nexecs - 1)
        memmove(&d->execs[idx], &d->execs[idx + 1],
                (size_t)(d->nexecs - idx - 1) * sizeof(LuaExecAsync));
    d->nexecs--;
    memset(&d->execs[d->nexecs], 0, sizeof(LuaExecAsync));
}

/* Drain one ready exec_async pipe: accumulate up to the 64 KiB cap; on EOF
 * or read error close the fd, invoke the callback once and free the job.
 * EAGAIN means more data may follow, so the job stays registered. */
static void lw_exec_drain(LuaWidgetData *d, int idx) {
    LuaExecAsync *e = &d->execs[idx];
    bool dead = false;
    bool capped = false;
    char buf[4096];
    while (e->out.len < LUA_EXEC_MAX) {
        size_t room = LUA_EXEC_MAX - e->out.len;
        size_t want = room < sizeof(buf) ? room : sizeof(buf);
        ssize_t n = read(e->fd, buf, want);
        if (n > 0) {
            if (!bytebuf_append_capped(&e->out, buf, (size_t)n,
                                       LUA_EXEC_MAX)) {
                dead = true; /* out of memory: finish with what we have */
                break;
            }
            continue;
        }
        if (n == 0) { dead = true; break; } /* EOF */
        if (errno != EAGAIN && errno != EWOULDBLOCK) { dead = true; break; }
        break; /* would block: keep the job for the next poll */
    }
    /* Buffer full: finish the job with truncated output instead of leaving a
     * permanently readable fd (which would spin the main loop). */
    if (!dead && e->out.len >= LUA_EXEC_MAX) {
        capped = true;
        dead = true;
    }
    if (!dead) return;
    /* Trim trailing CR/LF. */
    while (e->out.len > 0 && (e->out.data[e->out.len - 1] == '\n' ||
                              e->out.data[e->out.len - 1] == '\r'))
        e->out.len--;
    if (e->out.data) e->out.data[e->out.len] = '\0';
    if (e->fd >= 0) { close(e->fd); e->fd = -1; }
    if (capped && e->pid > 0) kill(e->pid, SIGTERM);
    e->pid = 0; /* child exited (its stdout hit EOF) or was killed on cap */
    /* Detach the ByteBuf and take the callback reference, then free the job
     * slot BEFORE invoking the callback: the callback may call
     * panel.exec_async() again, which appends to d->execs, and the freed
     * slot must already count as free for that to succeed. */
    ByteBuf out = e->out;
    bytebuf_init(&e->out);
    int ref = e->ref;
    e->ref = LUA_NOREF; /* ownership transferred to lw_exec_invoke() */
    lw_exec_free(d, idx);
    lw_exec_invoke(d, ref, bytebuf_cstr(&out), out.len);
    bytebuf_free(&out);
    lw_watch_refresh(d);
}

/* Detach all of d's panel.watch() subscriptions (tearing down any shared
 * child process whose last subscriber left) and stop d's exec_async() jobs. */
void lua_children_stop(LuaWidgetData *d) {
    LuaHost *h = lua_host();
    for (int si = h->nshared_watches - 1; si >= 0; si--) {
        SharedWatch *sw = h->shared_watches[si];
        if (!sw) continue;
        int dst = 0;
        for (int i = 0; i < sw->nsubs; i++) {
            if (sw->subs[i].owner == d) {
                if (sw->subs[i].cb_ref != LUA_NOREF && h->L)
                    luaL_unref(h->L, LUA_REGISTRYINDEX, sw->subs[i].cb_ref);
            } else {
                if (dst != i) sw->subs[dst] = sw->subs[i];
                dst++;
            }
        }
        sw->nsubs = dst;
        if (sw->nsubs == 0) {
            if (sw->in_drain) {
                lw_shared_watch_close_child(sw);
                sw->dead_pending = true;
            } else {
                lw_shared_watch_destroy(h, sw);
            }
        }
    }
    for (int i = 0; i < d->nexecs; i++) {
        LuaExecAsync *e = &d->execs[i];
        if (e->fd >= 0) close(e->fd);
        if (e->pid > 0) kill(e->pid, SIGTERM);
        if (e->ref != LUA_NOREF && h->L)
            luaL_unref(h->L, LUA_REGISTRYINDEX, e->ref);
        free(e->cmd);
        bytebuf_free(&e->out);
    }
    free(d->execs);
    d->execs = NULL;
    d->nexecs = 0;
    d->execs_cap = 0;
}

/* Destroy all remaining shared watches and free the pool array on shutdown. */
void lua_children_shutdown(void) {
    LuaHost *h = lua_host();
    while (h->nshared_watches > 0)
        lw_shared_watch_destroy(h, h->shared_watches[h->nshared_watches - 1]);
    free(h->shared_watches);
    h->shared_watches = NULL;
    h->nshared_watches = 0;
    h->shared_watches_cap = 0;
}

int lua_widget_watch_fd_count(void) {
    int n = 0;
    LuaHost *h = lua_host();
    for (int si = 0; si < h->nshared_watches; si++) {
        SharedWatch *sw = h->shared_watches[si];
        if (sw && !sw->dead_pending && sw->fd >= 0) n++;
    }
    for (int di = 0; di < h->nwidgets; di++) {
        LuaWidgetData *d = h->widgets[di];
        if (!d) continue;
        for (int ei = 0; ei < d->nexecs; ei++)
            if (d->execs[ei].fd >= 0) n++;
    }
    return n;
}

int lua_widget_watch_fds(struct pollfd *fds, int start, int max) {
    if (!fds || max <= 0) return 0;
    long long now = render_now_ms();
    int added = 0;
    LuaHost *h = lua_host();
    for (int si = 0; si < h->nshared_watches && added < max; si++) {
        SharedWatch *sw = h->shared_watches[si];
        if (!sw || sw->dead_pending || sw->nsubs <= 0) continue;
        if (sw->fd < 0 && sw->cmd && now >= sw->respawn_at) {
            if (lw_watch_spawn(sw))
                log_info("[lua] shared watch respawned (%d subscribers)\n",
                         sw->nsubs);
            else
                sw->respawn_at = now + LUA_WATCH_RESPAWN_MS;
        }
        if (sw->fd >= 0) {
            fds[start + added].fd = sw->fd;
            fds[start + added].events = POLLIN;
            fds[start + added].revents = 0;
            added++;
        }
    }
    for (int di = 0; di < h->nwidgets && added < max; di++) {
        LuaWidgetData *d = h->widgets[di];
        if (!d) continue;
        /* Pending panel.exec_async() pipes: polled like watch pipes; the
         * callback fires from lua_widget_watch_handle() at EOF. */
        for (int ei = 0; ei < d->nexecs && added < max; ei++) {
            LuaExecAsync *e = &d->execs[ei];
            if (e->fd >= 0) {
                fds[start + added].fd = e->fd;
                fds[start + added].events = POLLIN;
                fds[start + added].revents = 0;
                added++;
            }
        }
    }
    return added;
}

void lua_widget_watch_handle(int fd, short revents) {
    (void)revents; /* POLLIN/POLLHUP/POLLERR all funnel through read() */
    if (fd < 0) return;
    LuaHost *h = lua_host();
    for (int si = 0; si < h->nshared_watches; si++) {
        SharedWatch *sw = h->shared_watches[si];
        if (sw && !sw->dead_pending && sw->fd == fd) {
            lw_watch_drain(sw);
            return;
        }
    }
    for (int di = 0; di < h->nwidgets; di++) {
        LuaWidgetData *d = h->widgets[di];
        if (!d) continue;
        for (int ei = 0; ei < d->nexecs; ei++) {
            LuaExecAsync *e = &d->execs[ei];
            if (e->fd == fd) {
                lw_exec_drain(d, ei);
                return;
            }
        }
    }
}

