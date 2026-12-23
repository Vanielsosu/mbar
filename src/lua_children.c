/* lua_children.c — child-process plumbing for Lua widgets: panel.exec(),
 * panel.watch() (event-driven long-running children) and panel.exec_async()
 * (one-shot non-blocking commands), plus the poll-fd helpers used by the
 * main loop. Extracted from lua_widget.c. */

#include "log.h"
#include "lua_widget.h"
#include "lua_widget_internal.h"

#include <errno.h>
#include <signal.h>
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
/* panel.watch(cmd, callback) — event-driven child processes           */
/* ------------------------------------------------------------------ */

static void lw_watch_kill(LuaWatch *w) {
    if (w->pid > 0) kill(-w->pid, SIGTERM);
    w->pid = 0;
}

/* Spawn `/bin/sh -c cmd` with stdout connected to a non-blocking CLOEXEC pipe.
 * Optionally places the child in its own process group so kill(-pid, ...)
 * terminates any grandchildren (e.g. pactl, playerctl, nmcli). */
static bool lw_spawn_pipe(const char *cmd, bool new_pgroup,
                          int *out_fd, pid_t *out_pid, const char *what) {
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) {
        log_warn("lua: %s: pipe2() failed: %s\n", what, strerror(errno));
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        log_warn("lua: %s: fork() failed: %s\n", what, strerror(errno));
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        /* Child: restore the default signal mask (the panel blocks SIGINT/
         * SIGTERM/SIGUSR1/SIGHUP for its signalfd), optionally start a new
         * process group, redirect stdout to the pipe, then exec the shell. */
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGUSR1, SIG_DFL);
        if (new_pgroup) setpgid(0, 0);
        int devnull = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (devnull >= 0) {
            if (devnull != STDIN_FILENO) {
                dup2(devnull, STDIN_FILENO);
                close(devnull);
            }
        }
        close(pfd[0]);
        if (pfd[1] != STDOUT_FILENO) {
            if (dup2(pfd[1], STDOUT_FILENO) < 0) _exit(127);
            close(pfd[1]);
        }
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    /* Parent: keep the read end only, non-blocking. */
    close(pfd[1]);
    int flags = fcntl(pfd[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pfd[0], F_SETFL, flags | O_NONBLOCK);
    *out_fd = pfd[0];
    *out_pid = pid;
    return true;
}

static bool lw_watch_spawn(LuaWatch *w) {
    if (!lw_spawn_pipe(w->cmd, true, &w->fd, &w->pid, "watch"))
        return false;
    w->len = 0;
    w->respawn_at = 0;
    return true;
}

/* panel.watch(cmd, callback) -> true | nil.
 * Runs cmd as `/bin/sh -c <cmd>` with stdout piped back; callback is invoked
 * with one line (string, no trailing '\n') per stdout line. The host refreshes
 * the owning widget's text after each batch of lines. The owning widget comes
 * from the closure upvalue (per-widget environment); returns nil without one. */
int l_panel_watch(lua_State *ls) {
    const char *cmd = luaL_checkstring(ls, 1);
    luaL_checktype(ls, 2, LUA_TFUNCTION);
    LuaWidgetData *d = lw_ctx_data(ls);
    if (!d) {
        log_warn("lua: panel.watch() called without a widget module context\n");
        lua_pushnil(ls);
        return 1;
    }
    if (d->nwatches >= d->watches_cap) {
        int nc = d->watches_cap ? d->watches_cap * 2 : 4;
        LuaWatch *nw = realloc(d->watches, (size_t)nc * sizeof(*nw));
        if (!nw) {
            log_warn("[lua] widget '%s': panel.watch(): out of memory\n", d->name);
            lua_pushnil(ls);
            return 1;
        }
        d->watches = nw;
        d->watches_cap = nc;
    }
    LuaWatch *w = &d->watches[d->nwatches];
    memset(w, 0, sizeof(*w));
    w->fd = -1;
    w->pid = 0;
    w->ref = LUA_NOREF;
    w->cmd = strdup(cmd);
    w->len = 0;
    w->respawn_at = 0;
    if (!w->cmd) {
        log_warn("[lua] widget '%s': panel.watch(): out of memory\n", d->name);
        lua_pushnil(ls);
        return 1;
    }
    lua_pushvalue(ls, 2);
    w->ref = luaL_ref(ls, LUA_REGISTRYINDEX);
    if (!lw_watch_spawn(w)) {
        luaL_unref(ls, LUA_REGISTRYINDEX, w->ref);
        w->ref = LUA_NOREF;
        free(w->cmd);
        w->cmd = NULL;
        lua_pushnil(ls);
        return 1;
    }
    d->nwatches++;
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
    if (d->nexecs >= d->execs_cap) {
        int nc = d->execs_cap ? d->execs_cap * 2 : 4;
        LuaExecAsync *ne = realloc(d->execs, (size_t)nc * sizeof(*ne));
        if (!ne) {
            log_warn("[lua] widget '%s': panel.exec_async(): out of memory\n",
                     d->name);
            lua_pushnil(ls);
            return 1;
        }
        d->execs = ne;
        d->execs_cap = nc;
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
    /* Module callbacks resolve panel.* and mbar.* through their per-widget
     * environment, so a text/watch callback that calls panel.watch() keeps
     * registering against the same widget. */
    if (refresh_text(d) && d->widget) bar_redraw(d->widget->bar);
}

/* Close a dead pipe and schedule a lazy respawn. */
static void lw_watch_mark_dead(LuaWatch *w) {
    if (w->fd >= 0) close(w->fd);
    w->fd = -1;
    w->len = 0;
    lw_watch_kill(w);
    w->respawn_at = render_now_ms() + LUA_WATCH_RESPAWN_MS;
}

/* Invoke the stored callback for one complete line; errors are logged and
 * do not stop the loop. */
static void lw_watch_call(LuaWidgetData *d, LuaWatch *w,
                          const char *line, size_t len) {
    lua_State *ls = lua_host()->L;
    if (w->ref == LUA_NOREF || !ls) return;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, w->ref);
    if (!lua_isfunction(ls, -1)) { lua_pop(ls, 1); return; }
    lua_pushlstring(ls, line, len);
    int rc = lua_pcall(ls, 1, 0, 0);
    if (rc != LUA_OK) {
        const char *err = lua_tostring(ls, -1);
        lua_pop(ls, 1);
        lw_log(d, "watch callback", err);
    }
}

/* Drain one ready watch pipe: read up to 4096 bytes, split into lines, call
 * the callback per line, then refresh the widget once. */
static void lw_watch_drain(LuaWidgetData *d, int wi) {
    LuaWatch *w = &d->watches[wi];
    bool dead = false;
    bool any = false;
    char buf[1024];
    size_t total = 0;
    while (total < 4096) {
        w = &d->watches[wi]; /* a watch callback may grow the array */
        ssize_t n = read(w->fd, buf, sizeof(buf));
        if (n > 0) {
            total += (size_t)n;
            for (ssize_t i = 0; i < n; i++) {
                char c = buf[i];
                if (c == '\n') {
                    w->buf[w->len] = '\0';
                    lw_watch_call(d, w, w->buf, w->len);
                    w = &d->watches[wi];
                    w->len = 0;
                    any = true;
                } else if (w->len < sizeof(w->buf) - 1) {
                    w->buf[w->len++] = c;
                }
            }
            continue;
        }
        if (n == 0) { dead = true; break; }        /* EOF */
        if (errno != EAGAIN && errno != EWOULDBLOCK) { dead = true; break; }
        break;                                      /* would block: done */
    }
    if (dead) lw_watch_mark_dead(&d->watches[wi]);
    if (any) lw_watch_refresh(d);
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
            lua_pop(ls, 1);
            lw_log(d, "exec_async callback", err);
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

/* Stop and free all panel.watch()/panel.exec_async() children of d. */
void lua_children_stop(LuaWidgetData *d) {
    for (int i = 0; i < d->nwatches; i++) {
        LuaWatch *w = &d->watches[i];
        if (w->fd >= 0) close(w->fd);
        if (w->pid > 0) kill(-w->pid, SIGTERM);
        if (w->ref != LUA_NOREF && lua_host()->L)
            luaL_unref(lua_host()->L, LUA_REGISTRYINDEX, w->ref);
        free(w->cmd);
    }
    free(d->watches);
    d->watches = NULL;
    d->nwatches = 0;
    d->watches_cap = 0;
    for (int i = 0; i < d->nexecs; i++) {
        LuaExecAsync *e = &d->execs[i];
        if (e->fd >= 0) close(e->fd);
        if (e->pid > 0) kill(e->pid, SIGTERM);
        if (e->ref != LUA_NOREF && lua_host()->L)
            luaL_unref(lua_host()->L, LUA_REGISTRYINDEX, e->ref);
        free(e->cmd);
        bytebuf_free(&e->out);
    }
    free(d->execs);
    d->execs = NULL;
    d->nexecs = 0;
    d->execs_cap = 0;
}

int lua_widget_watch_fd_count(void) {
    int n = 0;
    LuaHost *h = lua_host();
    for (int di = 0; di < h->nwidgets; di++) {
        LuaWidgetData *d = h->widgets[di];
        if (!d) continue;
        for (int wi = 0; wi < d->nwatches; wi++)
            if (d->watches[wi].fd >= 0) n++;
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
    for (int di = 0; di < h->nwidgets && added < max; di++) {
        LuaWidgetData *d = h->widgets[di];
        if (!d) continue;
        for (int wi = 0; wi < d->nwatches && added < max; wi++) {
            LuaWatch *w = &d->watches[wi];
            if (w->fd < 0 && w->cmd && now >= w->respawn_at) {
                if (lw_watch_spawn(w))
                    log_info("[lua] watch respawned for widget '%s'\n",
                             d->name);
                else
                    w->respawn_at = now + LUA_WATCH_RESPAWN_MS;
            }
            if (w->fd >= 0) {
                fds[start + added].fd = w->fd;
                fds[start + added].events = POLLIN;
                fds[start + added].revents = 0;
                added++;
            }
        }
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
    LuaHost *h = lua_host();
    for (int di = 0; di < h->nwidgets; di++) {
        LuaWidgetData *d = h->widgets[di];
        for (int wi = 0; wi < d->nwatches; wi++) {
            LuaWatch *w = &d->watches[wi];
            if (w->fd == fd) {
                lw_watch_drain(d, wi);
                return;
            }
        }
        for (int ei = 0; ei < d->nexecs; ei++) {
            LuaExecAsync *e = &d->execs[ei];
            if (e->fd == fd) {
                lw_exec_drain(d, ei);
                return;
            }
        }
    }
}

