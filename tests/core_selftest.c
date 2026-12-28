/* core_selftest.c — standalone checks for src/core/arena and reactor.
 *
 * Build:
 *   gcc -Wall -Wextra -O2 -g -std=c11 -D_GNU_SOURCE -Isrc \
 *       -o tests/core_selftest tests/core_selftest.c \
 *       src/core/arena.c src/core/reactor.c
 */
#include "core/arena.h"
#include "core/reactor.h"
#include "core/vec.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_checks;
static int g_fails;

static void check(bool ok, const char *fmt, ...)
{
    g_checks++;
    if (!ok) g_fails++;
    va_list ap;
    va_start(ap, fmt);
    printf("%s: ", ok ? "PASS" : "FAIL");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

/* ---- shared helpers ------------------------------------------------- */

static bool make_pipe(int fds[2])
{
    if (pipe(fds) != 0) return false;
    int fl = fcntl(fds[0], F_GETFL, 0);
    if (fl >= 0) (void)fcntl(fds[0], F_SETFL, fl | O_NONBLOCK);
    return true;
}

static void write_all(int fd, const void *buf, size_t len)
{
    const char *p = buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        p += n;
        len -= (size_t)n;
    }
}

typedef struct {
    Reactor *r;
    bool fired;
} Watchdog;

static void watchdog_cb(void *ud, int id)
{
    (void)id;
    Watchdog *w = ud;
    w->fired = true;
    reactor_stop(w->r);
}

static int add_watchdog(Reactor *r, Watchdog *w, long long ms)
{
    w->r = r;
    w->fired = false;
    return reactor_add_timer(r, ms, false, watchdog_cb, w);
}

/* ---- arena ---------------------------------------------------------- */

static void test_arena(void)
{
    Arena a;
    arena_init(&a);
    check(a.head == NULL && a.block_size == 16384 && a.total == 0,
          "arena_init zeroes the struct and sets block_size 16384");
    check(arena_bytes_used(&a) == 0, "fresh arena reports zero bytes used");

    void *p1 = arena_alloc(&a, 1);
    void *p2 = arena_alloc(&a, 7);
    void *p3 = arena_alloc(&a, 16);
    void *p4 = arena_alloc(&a, 17);
    void *p5 = arena_alloc(&a, 100);
    check(p1 && p2 && p3 && p4 && p5,
          "arena_alloc returns non-NULL for several small sizes");
    check(((uintptr_t)p1 % 16) == 0 && ((uintptr_t)p2 % 16) == 0 &&
              ((uintptr_t)p3 % 16) == 0 && ((uintptr_t)p4 % 16) == 0 &&
              ((uintptr_t)p5 % 16) == 0,
          "arena_alloc returns 16-byte aligned pointers");
    check(arena_alloc(&a, 0) == NULL, "arena_alloc(0) returns NULL");
    check(arena_alloc0(&a, 0) == NULL, "arena_alloc0(0) returns NULL");
    check(arena_alloc(NULL, 16) == NULL, "arena_alloc(NULL arena) returns NULL");
    check(arena_alloc0(NULL, 16) == NULL, "arena_alloc0(NULL arena) returns NULL");
    check(arena_bytes_used(&a) > 0, "arena_bytes_used grows after allocations");

    unsigned char *z = arena_alloc0(&a, 257);
    bool zero_ok = z != NULL;
    if (z) {
        for (size_t i = 0; i < 257; i++) {
            if (z[i] != 0) {
                zero_ok = false;
                break;
            }
        }
    }
    check(zero_ok, "arena_alloc0 returns zeroed memory");

    char *s1 = arena_strdup(&a, "hello");
    check(s1 && strcmp(s1, "hello") == 0, "arena_strdup copies a string");
    char *s2 = arena_strndup(&a, "abcdef", 3);
    check(s2 && strcmp(s2, "abc") == 0, "arena_strndup truncates to n");
    char *s3 = arena_strndup(&a, "abc", 10);
    check(s3 && strcmp(s3, "abc") == 0, "arena_strndup stops at the NUL");
    char *s4 = arena_strndup(&a, "abc", 0);
    check(s4 && s4[0] == '\0', "arena_strndup with n=0 returns an empty string");
    check(arena_strdup(&a, NULL) == NULL && arena_strndup(&a, NULL, 3) == NULL,
          "strdup/strndup reject NULL strings");

    char *f = arena_printf(&a, "%s=%d %.2f", "x", 42, 3.14159);
    check(f && strcmp(f, "x=42 3.14") == 0, "arena_printf formats like printf");
    char *big = arena_printf(&a, "%0*d", 20000, 1);
    check(big && strlen(big) == 20000 && big[19999] == '1',
          "arena_printf handles output larger than a block (20 KiB)");
    check(arena_printf(&a, NULL) == NULL, "arena_printf rejects a NULL fmt");
    check(arena_printf(NULL, "x") == NULL, "arena_printf rejects a NULL arena");

    unsigned char *r = arena_alloc(&a, 16);
    bool rinit = r != NULL;
    if (r) {
        for (int i = 0; i < 16; i++) r[i] = (unsigned char)(i + 1);
    }
    unsigned char *g = arena_realloc(&a, r, 16, 64);
    bool grow_ok = rinit && g != NULL;
    if (grow_ok) {
        for (int i = 0; i < 16; i++) {
            if (g[i] != (unsigned char)(i + 1)) {
                grow_ok = false;
                break;
            }
        }
    }
    check(grow_ok, "arena_realloc copies old bytes when growing");

    unsigned char *sh = arena_realloc(&a, g, 64, 8);
    bool shrink_ok = sh != NULL;
    if (shrink_ok) {
        for (int i = 0; i < 8; i++) {
            if (sh[i] != (unsigned char)(i + 1)) {
                shrink_ok = false;
                break;
            }
        }
    }
    check(shrink_ok, "arena_realloc copies min(old,new) bytes when shrinking");
    check(arena_realloc(&a, NULL, 0, 32) != NULL,
          "arena_realloc with ptr==NULL behaves like arena_alloc");
    check(arena_realloc(&a, sh, 8, 0) == NULL,
          "arena_realloc with new_size==0 returns NULL");

    Arena b;
    arena_init(&b);
    enum { N = 1000 };
    unsigned char *ptrs[N];
    bool many_ok = true;
    for (int i = 0; i < N; i++) {
        ptrs[i] = arena_alloc(&b, 100);
        if (!ptrs[i] || ((uintptr_t)ptrs[i] % 16) != 0) {
            many_ok = false;
            break;
        }
        for (int j = 0; j < 100; j++)
            ptrs[i][j] = (unsigned char)(i + j);
    }
    if (many_ok) {
        for (int i = 0; i < N; i++) {
            for (int j = 0; j < 100; j++) {
                if (ptrs[i][j] != (unsigned char)(i + j)) {
                    many_ok = false;
                    break;
                }
            }
            if (!many_ok) break;
        }
    }
    check(many_ok, "loop of 1000 allocations stays aligned and keeps contents");
    check(arena_bytes_used(&b) > 1000 * 100,
          "arena_bytes_used approximates used bytes across many blocks");

    size_t big_sz = 200 * 1024;
    unsigned char *bigp = arena_alloc(&b, big_sz);
    bool big_ok = bigp != NULL && ((uintptr_t)bigp % 16) == 0;
    if (big_ok) {
        for (size_t i = 0; i < big_sz; i++)
            bigp[i] = (unsigned char)(i * 31u + 7u);
        for (size_t i = 0; i < big_sz; i++) {
            if (bigp[i] != (unsigned char)(i * 31u + 7u)) {
                big_ok = false;
                break;
            }
        }
    }
    check(big_ok, "large allocation (200 KiB) succeeds and is intact");
    unsigned char *after = arena_alloc(&b, 32);
    check(after != NULL && ((uintptr_t)after % 16) == 0,
          "small allocation after a large one works");

    arena_destroy(&b);
    check(b.head == NULL && b.block_size == 0 && b.total == 0 &&
              arena_bytes_used(&b) == 0,
          "arena_destroy frees all blocks and resets to zero");
    arena_init(&b);
    check(b.block_size == 16384 && arena_alloc(&b, 16) != NULL,
          "arena can be re-initialized after destroy");
    arena_destroy(&b);

    arena_destroy(&a);
    arena_destroy(NULL);
}

/* ---- reactor: fd watches ------------------------------------------- */

typedef struct {
    Reactor *r;
    int calls;
    EventMask events;
    char buf[64];
    size_t len;
    int want;
} PipeReadState;

static void pipe_read_cb(void *ud, int fd, EventMask events)
{
    PipeReadState *s = ud;
    s->calls++;
    s->events |= events;
    if (events & EV_READ) {
        char tmp[32];
        ssize_t n = read(fd, tmp, sizeof(tmp));
        if (n > 0) {
            size_t copy = (size_t)n;
            if (copy > sizeof(s->buf) - 1 - s->len)
                copy = sizeof(s->buf) - 1 - s->len;
            memcpy(s->buf + s->len, tmp, copy);
            s->len += copy;
        }
    }
    if ((int)s->len >= s->want) reactor_stop(s->r);
}

static void test_reactor_pipe_read(void)
{
    int p[2];
    Reactor *r = reactor_new();
    check(r != NULL, "reactor_new returns a non-NULL reactor");
    check(make_pipe(p), "pipe() succeeds for the read test");
    write_all(p[1], "hello", 5);

    PipeReadState st;
    memset(&st, 0, sizeof(st));
    st.r = r;
    st.want = 5;
    check(reactor_add_fd(r, p[0], EV_READ, pipe_read_cb, &st),
          "reactor_add_fd accepts a pipe read end");
    Watchdog wd;
    check(add_watchdog(r, &wd, 2000) > 0, "watchdog timer can be added");
    int rc = reactor_run(r);
    check(rc == 0, "reactor_run returns 0 when stopped by a callback");
    check(!wd.fired, "pipe read test did not hit the watchdog");
    check(st.calls > 0 && (st.events & EV_READ),
          "pipe callback received EV_READ");
    check(st.len == 5 && strcmp(st.buf, "hello") == 0,
          "pipe callback received the written data");
    reactor_destroy(r);
    close(p[0]);
    close(p[1]);
}

typedef struct {
    Reactor *r;
    int calls;
    EventMask seen;
} EventSeenState;

static void seen_cb(void *ud, int fd, EventMask events)
{
    (void)fd;
    EventSeenState *s = ud;
    s->calls++;
    s->seen |= events;
    reactor_stop(s->r);
}

static void test_reactor_hup(void)
{
    int p[2];
    check(make_pipe(p), "pipe() succeeds for the HUP test");
    close(p[1]);
    Reactor *r = reactor_new();
    EventSeenState st;
    memset(&st, 0, sizeof(st));
    st.r = r;
    check(reactor_add_fd(r, p[0], EV_READ, seen_cb, &st),
          "watch added for the HUP test");
    Watchdog wd;
    (void)add_watchdog(r, &wd, 2000);
    int rc = reactor_run(r);
    check(rc == 0 && !wd.fired, "HUP test terminated by its callback");
    check(st.calls == 1 && (st.seen & EV_HUP),
          "closing the pipe write end yields EV_HUP");
    reactor_destroy(r);
    close(p[0]);
}

static void test_reactor_err(void)
{
    int p[2];
    check(make_pipe(p), "pipe() succeeds for the ERR test");
    Reactor *r = reactor_new();
    EventSeenState st;
    memset(&st, 0, sizeof(st));
    st.r = r;
    check(reactor_add_fd(r, p[0], EV_READ, seen_cb, &st),
          "watch added before closing its fd");
    close(p[0]); /* poll() will report POLLNVAL -> EV_ERR */
    Watchdog wd;
    (void)add_watchdog(r, &wd, 2000);
    int rc = reactor_run(r);
    check(rc == 0 && !wd.fired, "POLLNVAL test terminated by its callback");
    check(st.calls == 1 && (st.seen & EV_ERR),
          "a closed watched fd yields EV_ERR");
    reactor_destroy(r);
    close(p[1]);
}

/* ---- reactor: timers ------------------------------------------------ */

typedef struct {
    Reactor *r;
    int count;
} TimerCountState;

static void oneshot_cb(void *ud, int id)
{
    (void)id;
    TimerCountState *s = ud;
    s->count++;
    reactor_stop(s->r);
}

static void test_reactor_oneshot(void)
{
    Reactor *r = reactor_new();
    TimerCountState st;
    memset(&st, 0, sizeof(st));
    st.r = r;
    int id = reactor_add_timer(r, 10, false, oneshot_cb, &st);
    check(id > 0, "one-shot timer returns a positive id");
    Watchdog wd;
    int wdid = add_watchdog(r, &wd, 1000);
    int rc = reactor_run(r);
    check(rc == 0 && !wd.fired, "one-shot timer fired and stopped the loop");
    check(st.count == 1, "one-shot timer fired exactly once");
    reactor_cancel_timer(r, wdid);
    check(reactor_run(r) == 0,
          "run with no watches/timers returns immediately");
    check(st.count == 1, "one-shot timer did not fire a second time");
    reactor_destroy(r);
}

typedef struct {
    Reactor *r;
    int count;
    int id;
} RepeatState;

static void repeat_cb(void *ud, int id)
{
    (void)id;
    RepeatState *s = ud;
    s->count++;
    if (s->count >= 3) {
        reactor_cancel_timer(s->r, s->id);
        reactor_stop(s->r);
    }
}

static void test_reactor_repeat_cancel(void)
{
    Reactor *r = reactor_new();
    RepeatState st;
    memset(&st, 0, sizeof(st));
    st.r = r;
    st.id = reactor_add_timer(r, 5, true, repeat_cb, &st);
    check(st.id > 0, "repeat timer returns a positive id");
    Watchdog wd;
    int wdid = add_watchdog(r, &wd, 2000);
    int rc = reactor_run(r);
    check(rc == 0 && !wd.fired, "repeat timer completed its run");
    check(st.count == 3, "repeat timer fired three times before cancelling");
    reactor_cancel_timer(r, wdid);
    check(reactor_run(r) == 0 && st.count == 3,
          "self-cancelled repeat timer does not fire again");
    reactor_destroy(r);
}

typedef struct {
    Reactor *r;
    int count;
    int order[4];
} OrderState;

static void order_cb(void *ud, int id)
{
    OrderState *s = ud;
    if (s->count < 4) s->order[s->count] = id;
    s->count++;
    if (s->count >= 2) reactor_stop(s->r);
}

static void test_reactor_timer_order(void)
{
    Reactor *r = reactor_new();
    OrderState st;
    memset(&st, 0, sizeof(st));
    st.r = r;
    int long_id = reactor_add_timer(r, 80, false, order_cb, &st);
    int short_id = reactor_add_timer(r, 10, false, order_cb, &st);
    check(long_id > 0 && short_id > 0 && long_id != short_id,
          "timers get distinct positive ids");
    Watchdog wd;
    (void)add_watchdog(r, &wd, 2000);
    int rc = reactor_run(r);
    check(rc == 0 && !wd.fired && st.count == 2,
          "both ordered timers fired");
    check(st.order[0] == short_id && st.order[1] == long_id,
          "shorter timer fires before the longer timer");
    reactor_destroy(r);
}

typedef struct {
    Reactor *r;
    int count;
    int order[2];
    int long_id;
    int short_id;
    bool added;
    int prep_calls;
} LateState;

static void late_cb(void *ud, int id)
{
    LateState *s = ud;
    if (s->count < 2) s->order[s->count] = id;
    s->count++;
    if (s->count >= 2) reactor_stop(s->r);
}

static int late_prepare(void *ud)
{
    LateState *s = ud;
    s->prep_calls++;
    if (!s->added) {
        s->added = true;
        s->short_id = reactor_add_timer(s->r, 10, false, late_cb, s);
    }
    return 1;
}

static void test_reactor_late_timer(void)
{
    Reactor *r = reactor_new();
    LateState st;
    memset(&st, 0, sizeof(st));
    st.r = r;
    st.long_id = reactor_add_timer(r, 150, false, late_cb, &st);
    reactor_set_prepare(r, late_prepare, &st);
    Watchdog wd;
    (void)add_watchdog(r, &wd, 2000);
    int rc = reactor_run(r);
    check(rc == 0 && !wd.fired && st.count == 2,
          "later-added timer was dispatched");
    check(st.short_id > 0 && st.order[0] == st.short_id &&
              st.order[1] == st.long_id,
          "later-added shorter timer fires before the earlier long timer");
    check(st.prep_calls >= 2, "prepare hook ran on every iteration");
    reactor_destroy(r);
}

typedef struct {
    Reactor *r;
    int canceled_calls;
    int watchdog_calls;
} CancelState;

static void canceled_cb(void *ud, int id)
{
    (void)id;
    CancelState *s = ud;
    s->canceled_calls++;
}

static void cancel_watchdog_cb(void *ud, int id)
{
    (void)id;
    CancelState *s = ud;
    s->watchdog_calls++;
    reactor_stop(s->r);
}

static void test_reactor_cancel_timer(void)
{
    Reactor *r = reactor_new();
    CancelState st;
    memset(&st, 0, sizeof(st));
    st.r = r;
    int id = reactor_add_timer(r, 10, false, canceled_cb, &st);
    check(id > 0, "timer added for the cancellation test");
    reactor_cancel_timer(r, id);
    reactor_cancel_timer(r, 99999);
    reactor_cancel_timer(r, 0);
    reactor_cancel_timer(r, -5);
    int wd_id = reactor_add_timer(r, 60, false, cancel_watchdog_cb, &st);
    check(wd_id > 0, "watchdog timer added after the cancellation");
    int rc = reactor_run(r);
    check(rc == 0 && st.watchdog_calls == 1,
          "watchdog timer stopped the loop");
    check(st.canceled_calls == 0, "cancelled timer never fired");
    reactor_destroy(r);
}

/* ---- reactor: hooks and callbacks ----------------------------------- */

typedef struct {
    Reactor *r;
    int calls;
} StopState;

static void stop_cb(void *ud, int fd, EventMask events)
{
    (void)fd;
    (void)events;
    StopState *s = ud;
    s->calls++;
    reactor_stop(s->r);
}

static void test_reactor_stop_in_callback(void)
{
    int p[2];
    check(make_pipe(p), "pipe() succeeds for the stop test");
    write_all(p[1], "x", 1);
    Reactor *r = reactor_new();
    StopState st;
    memset(&st, 0, sizeof(st));
    st.r = r;
    check(reactor_add_fd(r, p[0], EV_READ, stop_cb, &st),
          "watch added for the stop test");
    Watchdog wd;
    (void)add_watchdog(r, &wd, 2000);
    int rc = reactor_run(r);
    check(rc == 0 && !wd.fired && st.calls == 1,
          "reactor_stop inside a watch callback stops the loop");
    reactor_destroy(r);
    close(p[0]);
    close(p[1]);
}

typedef struct {
    int prep_calls;
    int fd_calls;
    int timer_calls;
} PrepZeroState;

static int prep_zero_cb(void *ud)
{
    PrepZeroState *s = ud;
    s->prep_calls++;
    return 0;
}

static void prep_fd_cb(void *ud, int fd, EventMask events)
{
    (void)fd;
    (void)events;
    PrepZeroState *s = ud;
    s->fd_calls++;
}

static void prep_timer_cb(void *ud, int id)
{
    (void)id;
    PrepZeroState *s = ud;
    s->timer_calls++;
}

static void test_reactor_prepare_zero(void)
{
    int p[2];
    check(make_pipe(p), "pipe() succeeds for the prepare test");
    write_all(p[1], "x", 1);
    Reactor *r = reactor_new();
    PrepZeroState st;
    memset(&st, 0, sizeof(st));
    check(reactor_add_fd(r, p[0], EV_READ, prep_fd_cb, &st),
          "watch added for the prepare test");
    check(reactor_add_timer(r, 10, false, prep_timer_cb, &st) > 0,
          "timer added for the prepare test");
    reactor_set_prepare(r, prep_zero_cb, &st);
    int rc = reactor_run(r);
    check(rc == 0, "prepare hook returning 0 makes reactor_run return 0");
    check(st.prep_calls == 1 && st.fd_calls == 0 && st.timer_calls == 0,
          "prepare returning 0 stops without polling or dispatch");
    reactor_destroy(r);
    close(p[0]);
    close(p[1]);
}

typedef struct {
    Reactor *r;
    int after_count;
    int timer_count;
} AfterState;

static void after_timer_cb(void *ud, int id)
{
    (void)id;
    AfterState *s = ud;
    s->timer_count++;
}

static void after_hook_cb(void *ud)
{
    AfterState *s = ud;
    s->after_count++;
    if (s->after_count >= 3) reactor_stop(s->r);
}

static void test_reactor_after_hook(void)
{
    Reactor *r = reactor_new();
    AfterState st;
    memset(&st, 0, sizeof(st));
    st.r = r;
    check(reactor_add_timer(r, 5, true, after_timer_cb, &st) > 0,
          "repeat timer added for the after-hook test");
    reactor_set_after(r, after_hook_cb, &st);
    Watchdog wd;
    (void)add_watchdog(r, &wd, 2000);
    int rc = reactor_run(r);
    check(rc == 0 && !wd.fired, "after hook stopped the loop after 3 iterations");
    check(st.after_count == 3, "after hook ran once per iteration");
    check(st.timer_count == 3, "repeat timer fired once per iteration");
    reactor_destroy(r);
}

/* ---- reactor: extra pollfds ----------------------------------------- */

typedef struct {
    Reactor *r;
    int read_fd;
    char buf[32];
    size_t len;
    int fill_calls;
    int handle_calls;
    short last_rev;
} ExtraState;

static int extra_fill_cb(void *ud, struct pollfd *fds, int start, int max)
{
    ExtraState *s = ud;
    s->fill_calls++;
    if (max <= 0) return 0;
    fds[start].fd = s->read_fd;
    fds[start].events = POLLIN;
    fds[start].revents = 0;
    return 1;
}

static void extra_handle_cb(void *ud, int fd, short revents)
{
    ExtraState *s = ud;
    s->handle_calls++;
    s->last_rev = revents;
    if (fd == s->read_fd) {
        char tmp[32];
        ssize_t n = read(fd, tmp, sizeof(tmp));
        if (n > 0) {
            size_t copy = (size_t)n;
            if (copy > sizeof(s->buf) - 1 - s->len)
                copy = sizeof(s->buf) - 1 - s->len;
            memcpy(s->buf + s->len, tmp, copy);
            s->len += copy;
        }
    }
    reactor_stop(s->r);
}

static void test_reactor_extra_fds(void)
{
    int p[2];
    check(make_pipe(p), "pipe() succeeds for the extra-fd test");
    write_all(p[1], "xyz", 3);
    Reactor *r = reactor_new();
    ExtraState st;
    memset(&st, 0, sizeof(st));
    st.r = r;
    st.read_fd = p[0];
    reactor_set_extra_fds(r, extra_fill_cb, extra_handle_cb, &st);
    Watchdog wd;
    (void)add_watchdog(r, &wd, 2000);
    int rc = reactor_run(r);
    check(rc == 0 && !wd.fired, "extra-fd hook stopped the loop");
    check(st.fill_calls >= 1, "extra fill hook was called");
    check(st.handle_calls == 1 && (st.last_rev & POLLIN),
          "extra handle received POLLIN");
    check(st.len == 3 && strcmp(st.buf, "xyz") == 0,
          "extra fd data was readable");
    reactor_destroy(r);
    close(p[0]);
    close(p[1]);
}

typedef struct {
    Reactor *r;
    int read_fd;
    int fill_calls;
    int handle_calls;
    int target;
} ExtraGrowState;

static int extra_grow_fill(void *ud, struct pollfd *fds, int start, int max)
{
    ExtraGrowState *s = ud;
    s->fill_calls++;
    int n = s->target;
    if (n > max) n = max;
    for (int i = 0; i < n; i++) {
        fds[start + i].fd = s->read_fd;
        fds[start + i].events = POLLIN;
        fds[start + i].revents = 0;
    }
    return n;
}

static void extra_grow_handle(void *ud, int fd, short revents)
{
    (void)fd;
    (void)revents;
    ExtraGrowState *s = ud;
    s->handle_calls++;
    if (s->handle_calls >= s->target) reactor_stop(s->r);
}

static void test_reactor_extra_growth(void)
{
    int p[2];
    check(make_pipe(p), "pipe() succeeds for the extra growth test");
    write_all(p[1], "y", 1);
    Reactor *r = reactor_new();
    ExtraGrowState st;
    memset(&st, 0, sizeof(st));
    st.r = r;
    st.read_fd = p[0];
    st.target = 130;
    reactor_set_extra_fds(r, extra_grow_fill, extra_grow_handle, &st);
    Watchdog wd;
    (void)add_watchdog(r, &wd, 2000);
    int rc = reactor_run(r);
    check(rc == 0 && !wd.fired, "extra growth test stopped");
    check(st.fill_calls >= 2, "fill hook was retried after the buffer grew");
    check(st.handle_calls == 130, "all 130 extra entries were handled");
    reactor_destroy(r);
    close(p[0]);
    close(p[1]);
}

/* ---- reactor: mutation inside callbacks ----------------------------- */

typedef struct {
    Reactor *r;
    int fd2;
    int cb1_calls;
    int cb2_calls;
} MutateState;

static void mutate_cb2(void *ud, int fd, EventMask events);

static void mutate_cb1(void *ud, int fd, EventMask events)
{
    (void)events;
    MutateState *s = ud;
    s->cb1_calls++;
    reactor_del_fd(s->r, fd);
    reactor_add_fd(s->r, s->fd2, EV_READ, mutate_cb2, s);
}

static void mutate_cb2(void *ud, int fd, EventMask events)
{
    (void)fd;
    (void)events;
    MutateState *s = ud;
    s->cb2_calls++;
    reactor_stop(s->r);
}

static void test_reactor_mutate(void)
{
    int p1[2], p2[2];
    check(make_pipe(p1), "first pipe() succeeds for the mutation test");
    check(make_pipe(p2), "second pipe() succeeds for the mutation test");
    write_all(p1[1], "a", 1);
    write_all(p2[1], "b", 1);
    Reactor *r = reactor_new();
    MutateState st;
    memset(&st, 0, sizeof(st));
    st.r = r;
    st.fd2 = p2[0];
    check(reactor_add_fd(r, p1[0], EV_READ, mutate_cb1, &st),
          "watch added for the mutation test");
    Watchdog wd;
    (void)add_watchdog(r, &wd, 2000);
    int rc = reactor_run(r);
    check(rc == 0 && !wd.fired, "add/del fd inside a callback run completed");
    check(st.cb1_calls == 1, "first callback ran once and removed itself");
    check(st.cb2_calls == 1, "fd added inside a callback was dispatched");
    reactor_destroy(r);
    close(p1[0]);
    close(p1[1]);
    close(p2[0]);
    close(p2[1]);
}

/* ---- reactor: fd leaks and invalid args ----------------------------- */

static int count_open_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    if (!d) return -1;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        n++;
    }
    closedir(d);
    return n;
}

static void noop_watch(void *ud, int fd, EventMask events)
{
    (void)ud;
    (void)fd;
    (void)events;
}

static void noop_timer(void *ud, int id)
{
    (void)ud;
    (void)id;
}

static void test_reactor_fd_leak(void)
{
    int p[2];
    check(make_pipe(p), "pipe() succeeds for the fd leak test");
    int before = count_open_fds();
    if (before < 0) {
        check(false, "/proc/self/fd is readable");
        close(p[0]);
        close(p[1]);
        return;
    }
    bool ok = true;
    for (int i = 0; i < 200; i++) {
        Reactor *r = reactor_new();
        if (!r) {
            ok = false;
            break;
        }
        if (!reactor_add_fd(r, p[0], EV_READ, noop_watch, NULL)) ok = false;
        if (reactor_add_timer(r, 1000, true, noop_timer, NULL) <= 0) ok = false;
        reactor_destroy(r);
    }
    int after = count_open_fds();
    check(ok && after == before,
          "reactor_new/destroy does not leak file descriptors");
    close(p[0]);
    close(p[1]);
}

static void test_reactor_invalid(void)
{
    Reactor *r = reactor_new();
    check(r != NULL, "reactor_new works for invalid-arg checks");
    check(reactor_add_fd(r, -1, EV_READ, noop_watch, NULL) == false,
          "reactor_add_fd rejects a negative fd");
    check(reactor_add_fd(NULL, 0, EV_READ, noop_watch, NULL) == false,
          "reactor_add_fd rejects a NULL reactor");
    check(reactor_add_fd(r, 0, EV_READ, NULL, NULL) == false,
          "reactor_add_fd rejects a NULL callback");
    check(reactor_del_fd(r, 12345) == false,
          "reactor_del_fd returns false for an unknown fd");
    check(reactor_add_timer(NULL, 10, false, noop_timer, NULL) == 0,
          "reactor_add_timer rejects a NULL reactor");
    check(reactor_add_timer(r, 10, false, NULL, NULL) == 0,
          "reactor_add_timer rejects a NULL callback");
    reactor_stop(NULL);
    reactor_cancel_timer(NULL, 1);
    reactor_set_prepare(NULL, NULL, NULL);
    reactor_set_after(NULL, NULL, NULL);
    reactor_set_cancel(NULL, NULL, NULL);
    reactor_set_extra_fds(NULL, NULL, NULL, NULL);
    reactor_destroy(NULL);
    reactor_destroy(r);
}

static void test_vec(void)
{
    int *arr = NULL;
    int len = 0, cap = 0;

    for (int i = 0; i < 50; i++) {
        bool ok = VEC_PUSH(arr, len, cap, 4, i * 3);
        if (!ok) {
            check(false, "VEC_PUSH failed at %d", i);
            break;
        }
    }
    check(len == 50 && cap >= 50, "VEC_PUSH grew dynamic int array to 50 items");
    bool vals_ok = true;
    for (int i = 0; i < 50; i++) {
        if (arr[i] != i * 3) { vals_ok = false; break; }
    }
    check(vals_ok, "VEC_PUSH preserved all pushed values across reallocations");

    int prev_cap = cap;
    check(VEC_GROW(arr, cap, 10, 4) && cap == prev_cap,
          "VEC_GROW is a no-op when capacity already suffices");
    check(!VEC_GROW(arr, cap, -1, 4) && cap == prev_cap,
          "VEC_GROW rejects negative need without mutating cap");
    free(arr);

    int *capped = NULL;
    int clen = 0, ccap = 0;
    check(VEC_GROW_CAPPED(capped, ccap, 3, 2, 4) && ccap == 4,
          "VEC_GROW_CAPPED clamps growth to max_cap");
    check(!VEC_GROW_CAPPED(capped, ccap, 5, 2, 4) && ccap == 4,
          "VEC_GROW_CAPPED rejects need > max_cap and preserves pointer/cap");
    (void)clen;
    free(capped);

    void *raw = NULL;
    int rcap = 0;
    check(vec_grow(&raw, &rcap, sizeof(int), 20, 8) && raw != NULL && rcap >= 20,
          "vec_grow allocates generic void* buffer");
    free(raw);

    size_t scap = 0;
    int *sarr = NULL;
    check(VEC_GROW_SIZE(sarr, scap, 12, 4) && sarr != NULL && scap >= 12,
          "VEC_GROW_SIZE grows size_t-capacity arrays");
    free(sarr);
}

int main(void)
{
    test_arena();
    test_vec();

    test_reactor_pipe_read();
    test_reactor_hup();
    test_reactor_err();
    test_reactor_oneshot();
    test_reactor_repeat_cancel();
    test_reactor_timer_order();
    test_reactor_late_timer();
    test_reactor_cancel_timer();
    test_reactor_stop_in_callback();
    test_reactor_prepare_zero();
    test_reactor_after_hook();
    test_reactor_extra_fds();
    test_reactor_extra_growth();
    test_reactor_mutate();
    test_reactor_fd_leak();
    test_reactor_invalid();

    if (g_fails) {
        printf("RESULT: FAIL (%d failed of %d checks)\n", g_fails, g_checks);
        return 1;
    }
    printf("RESULT: PASS (%d checks)\n", g_checks);
    return 0;
}
