/* reactor.c — poll(2) event loop with monotonic timers (see reactor.h). */

#include "reactor.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

typedef struct ReactorWatch {
    int fd;
    EventMask events;
    ReactorFn fn;
    void *ud;
} ReactorWatch;

typedef struct ReactorTimer {
    int id;
    long long due;
    long long delay;
    bool repeat;
    TimerFn fn;
    void *ud;
} ReactorTimer;

struct Reactor {
    ReactorWatch *watches;
    size_t nwatches;
    size_t watches_cap;

    ReactorTimer *heap;
    size_t heap_len;
    size_t heap_cap;
    int next_timer_id;

    int timerfd;
    bool running;

    ReactorPrepareFn prepare_fn;
    void *prepare_ud;
    ReactorHookFn after_fn;
    void *after_ud;
    ReactorHookFn cancel_fn;
    void *cancel_ud;
    ReactorExtraFillFn extra_fill;
    ReactorExtraHandleFn extra_handle;
    void *extra_ud;

    struct pollfd *pfds;
    int pfds_cap;
};

long long reactor_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

/* ---- monotonic addition with overflow saturation -------------------- */

static long long add_ms(long long a, long long b)
{
    if (b > 0 && a > LLONG_MAX - b) return LLONG_MAX;
    if (b < 0 && a < LLONG_MIN - b) return LLONG_MIN;
    return a + b;
}

/* ---- timer min-heap ------------------------------------------------- */

static bool timer_before(const ReactorTimer *a, const ReactorTimer *b)
{
    if (a->due != b->due) return a->due < b->due;
    return a->id < b->id;
}

static void heap_swap(ReactorTimer *a, ReactorTimer *b)
{
    ReactorTimer t = *a;
    *a = *b;
    *b = t;
}

static void heap_sift_up(Reactor *r, size_t i)
{
    while (i > 0) {
        size_t parent = (i - 1) / 2;
        if (!timer_before(&r->heap[i], &r->heap[parent])) break;
        heap_swap(&r->heap[i], &r->heap[parent]);
        i = parent;
    }
}

static void heap_sift_down(Reactor *r, size_t i)
{
    for (;;) {
        size_t left = 2 * i + 1;
        size_t right = left + 1;
        size_t min = i;
        if (left < r->heap_len && timer_before(&r->heap[left], &r->heap[min]))
            min = left;
        if (right < r->heap_len && timer_before(&r->heap[right], &r->heap[min]))
            min = right;
        if (min == i) break;
        heap_swap(&r->heap[i], &r->heap[min]);
        i = min;
    }
}

static bool heap_push(Reactor *r, ReactorTimer t)
{
    if (r->heap_len == r->heap_cap) {
        size_t ncap = r->heap_cap ? r->heap_cap * 2 : 16;
        if (ncap < r->heap_cap || ncap > SIZE_MAX / sizeof(ReactorTimer))
            return false;
        ReactorTimer *n = realloc(r->heap, ncap * sizeof(*n));
        if (!n) return false;
        r->heap = n;
        r->heap_cap = ncap;
    }
    r->heap[r->heap_len] = t;
    heap_sift_up(r, r->heap_len);
    r->heap_len++;
    return true;
}

static ReactorTimer heap_pop(Reactor *r)
{
    ReactorTimer t = r->heap[0];
    r->heap_len--;
    if (r->heap_len > 0) {
        r->heap[0] = r->heap[r->heap_len];
        heap_sift_down(r, 0);
    }
    return t;
}

static bool heap_cancel(Reactor *r, int id)
{
    for (size_t i = 0; i < r->heap_len; i++) {
        if (r->heap[i].id != id) continue;
        r->heap_len--;
        if (i < r->heap_len) {
            r->heap[i] = r->heap[r->heap_len];
            if (i > 0 && timer_before(&r->heap[i], &r->heap[(i - 1) / 2]))
                heap_sift_up(r, i);
            else
                heap_sift_down(r, i);
        }
        return true;
    }
    return false;
}

static int alloc_timer_id(Reactor *r)
{
    for (int tries = 0; tries < INT_MAX; tries++) {
        unsigned int id = (unsigned int)r->next_timer_id + 1u;
        if (id == 0u || id > (unsigned int)INT_MAX) id = 1u;
        r->next_timer_id = (int)id;
        bool used = false;
        for (size_t i = 0; i < r->heap_len; i++) {
            if (r->heap[i].id == (int)id) {
                used = true;
                break;
            }
        }
        if (!used) return (int)id;
    }
    return 0;
}

/* ---- timerfd arming / draining -------------------------------------- */

static int arm_timerfd(Reactor *r)
{
    struct itimerspec its;
    memset(&its, 0, sizeof(its));

    if (r->heap_len > 0) {
        long long now = reactor_now_ms();
        long long due = r->heap[0].due;
        if (due <= now) {
            /* Already due: minimum 1ns so poll wakes immediately. */
            its.it_value.tv_sec = 0;
            its.it_value.tv_nsec = 1;
        } else {
            long long delta = due - now;
            its.it_value.tv_sec = (time_t)(delta / 1000);
            its.it_value.tv_nsec = (long)((delta % 1000) * 1000000LL);
        }
    }

    for (;;) {
        if (timerfd_settime(r->timerfd, 0, &its, NULL) == 0) return 0;
        if (errno == EINTR) continue;
        return -1;
    }
}

static void drain_timerfd(Reactor *r)
{
    uint64_t exp;
    for (;;) {
        ssize_t n = read(r->timerfd, &exp, sizeof(exp));
        if (n == (ssize_t)sizeof(exp)) continue;
        if (n < 0 && errno == EINTR) continue;
        break;
    }
}

static void fire_timers(Reactor *r)
{
    for (;;) {
        if (r->heap_len == 0) break;
        long long now = reactor_now_ms();
        if (r->heap[0].due > now) break;

        ReactorTimer t = heap_pop(r);
        if (t.repeat) {
            long long next = add_ms(t.due, t.delay);
            if (next <= now) next = add_ms(now, t.delay);
            ReactorTimer nt = t;
            nt.due = next;
            /* If the heap cannot grow, the repeat timer is dropped rather
             * than losing the whole loop. */
            (void)heap_push(r, nt);
        }
        t.fn(t.ud, t.id);
    }
}

/* ---- watches -------------------------------------------------------- */

static ReactorWatch *find_watch(Reactor *r, int fd)
{
    for (size_t i = 0; i < r->nwatches; i++) {
        if (r->watches[i].fd == fd) return &r->watches[i];
    }
    return NULL;
}

static short watch_poll_events(EventMask events)
{
    short e = 0;
    if (events & EV_READ) e |= POLLIN;
    if (events & EV_WRITE) e |= POLLOUT;
    return e;
}

static EventMask map_revents(short revents)
{
    EventMask m = 0;
    if (revents & POLLIN) m |= EV_READ;
    if (revents & POLLOUT) m |= EV_WRITE;
    if (revents & (POLLERR | POLLNVAL)) m |= EV_ERR;
    if (revents & POLLHUP) m |= EV_HUP;
    return m;
}

/* ---- pollfd buffer -------------------------------------------------- */

static int ensure_pfds(Reactor *r, size_t needed)
{
    if (needed <= (size_t)r->pfds_cap) return 0;
    if (needed > (size_t)INT_MAX) return -1;
    if (needed > SIZE_MAX / sizeof(struct pollfd)) return -1;

    size_t ncap = r->pfds_cap > 0 ? (size_t)r->pfds_cap : 64;
    while (ncap < needed) {
        if (ncap > (size_t)INT_MAX / 2) {
            ncap = needed;
            break;
        }
        ncap *= 2;
    }
    if (ncap < needed) ncap = needed;

    struct pollfd *n = realloc(r->pfds, ncap * sizeof(*n));
    if (!n) return -1;
    r->pfds = n;
    r->pfds_cap = (int)ncap;
    return 0;
}

/* ---- public API ----------------------------------------------------- */

Reactor *reactor_new(void)
{
    Reactor *r = calloc(1, sizeof(*r));
    if (!r) return NULL;

    r->timerfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (r->timerfd < 0) {
        free(r);
        return NULL;
    }
    r->running = false;
    return r;
}

void reactor_destroy(Reactor *r)
{
    if (!r) return;
    if (r->timerfd >= 0) close(r->timerfd);
    free(r->watches);
    free(r->heap);
    free(r->pfds);
    free(r);
}

bool reactor_add_fd(Reactor *r, int fd, EventMask events, ReactorFn fn, void *ud)
{
    if (!r || fd < 0 || !fn) return false;

    ReactorWatch *w = find_watch(r, fd);
    if (w) {
        w->events = events;
        w->fn = fn;
        w->ud = ud;
        return true;
    }

    if (r->nwatches == r->watches_cap) {
        size_t ncap = r->watches_cap ? r->watches_cap * 2 : 8;
        if (ncap < r->watches_cap || ncap > SIZE_MAX / sizeof(ReactorWatch))
            return false;
        ReactorWatch *n = realloc(r->watches, ncap * sizeof(*n));
        if (!n) return false;
        r->watches = n;
        r->watches_cap = ncap;
    }

    r->watches[r->nwatches].fd = fd;
    r->watches[r->nwatches].events = events;
    r->watches[r->nwatches].fn = fn;
    r->watches[r->nwatches].ud = ud;
    r->nwatches++;
    return true;
}

bool reactor_del_fd(Reactor *r, int fd)
{
    if (!r) return false;
    for (size_t i = 0; i < r->nwatches; i++) {
        if (r->watches[i].fd != fd) continue;
        size_t tail = r->nwatches - i - 1;
        if (tail > 0)
            memmove(&r->watches[i], &r->watches[i + 1],
                    tail * sizeof(*r->watches));
        r->nwatches--;
        return true;
    }
    return false;
}

int reactor_add_timer(Reactor *r, long long delay_ms, bool repeat, TimerFn fn,
                      void *ud)
{
    if (!r || !fn) return 0;

    long long eff_delay = delay_ms < 0 ? 0 : delay_ms;
    if (repeat && eff_delay <= 0) eff_delay = 1; /* avoid a busy loop */

    int id = alloc_timer_id(r);
    if (id == 0) return 0;

    long long now = reactor_now_ms();
    long long due = add_ms(now, eff_delay);

    ReactorTimer t;
    t.id = id;
    t.due = due;
    t.delay = eff_delay;
    t.repeat = repeat;
    t.fn = fn;
    t.ud = ud;
    if (!heap_push(r, t)) return 0;
    return id;
}

void reactor_cancel_timer(Reactor *r, int timer_id)
{
    if (!r || timer_id <= 0) return;
    (void)heap_cancel(r, timer_id);
}

void reactor_set_prepare(Reactor *r, ReactorPrepareFn fn, void *ud)
{
    if (!r) return;
    r->prepare_fn = fn;
    r->prepare_ud = ud;
}

void reactor_set_after(Reactor *r, ReactorHookFn fn, void *ud)
{
    if (!r) return;
    r->after_fn = fn;
    r->after_ud = ud;
}

void reactor_set_cancel(Reactor *r, ReactorHookFn fn, void *ud)
{
    if (!r) return;
    r->cancel_fn = fn;
    r->cancel_ud = ud;
}

void reactor_set_extra_fds(Reactor *r, ReactorExtraFillFn fill,
                           ReactorExtraHandleFn handle, void *ud)
{
    if (!r) return;
    r->extra_fill = fill;
    r->extra_handle = handle;
    r->extra_ud = ud;
}

void reactor_stop(Reactor *r)
{
    if (r) r->running = false;
}

int reactor_run(Reactor *r)
{
    if (!r) return -1;
    r->running = true;

    while (r->running) {
        if (r->prepare_fn && r->prepare_fn(r->prepare_ud) == 0) break;
        if (!r->running) {
            if (r->cancel_fn) r->cancel_fn(r->cancel_ud);
            break;
        }

        /* Nothing to wait on and nothing to wake us: don't block forever. */
        if (r->nwatches == 0 && r->heap_len == 0 && !r->extra_fill &&
            !r->extra_handle) {
            if (r->cancel_fn) r->cancel_fn(r->cancel_ud);
            break;
        }

        if (arm_timerfd(r) != 0) goto err;

        size_t watch_count = r->nwatches;
        size_t base = watch_count + 1;
        if (base < watch_count || base > (size_t)INT_MAX - 64) goto err;
        if (ensure_pfds(r, base + 64) != 0) goto err;

        for (size_t i = 0; i < watch_count; i++) {
            r->pfds[i].fd = r->watches[i].fd;
            r->pfds[i].events = watch_poll_events(r->watches[i].events);
            r->pfds[i].revents = 0;
        }
        r->pfds[watch_count].fd = r->timerfd;
        r->pfds[watch_count].events = POLLIN;
        r->pfds[watch_count].revents = 0;

        int extra_start = (int)base;
        int extra_count = 0;
        if (r->extra_fill) {
            for (;;) {
                size_t max = (size_t)r->pfds_cap - (size_t)extra_start;
                if (max == 0) {
                    size_t want = (size_t)r->pfds_cap * 2;
                    if (want <= (size_t)r->pfds_cap) goto err;
                    if (ensure_pfds(r, want) != 0) goto err;
                    continue;
                }
                int n = r->extra_fill(r->extra_ud, r->pfds, extra_start,
                                      (int)max);
                if (n < 0) n = 0;
                if ((size_t)n > max) n = (int)max;
                if ((size_t)n == max) {
                    /* The hook filled every slot; it may have more. */
                    size_t want = (size_t)r->pfds_cap * 2;
                    if (want <= (size_t)r->pfds_cap) goto err;
                    if (ensure_pfds(r, want) != 0) goto err;
                    continue;
                }
                extra_count = n;
                break;
            }
        }

        int nfds = extra_start + extra_count;

        int rc = poll(r->pfds, (nfds_t)nfds, -1);
        if (rc < 0) {
            if (errno == EINTR) {
                if (r->cancel_fn) r->cancel_fn(r->cancel_ud);
                continue;
            }
            goto err;
        }

        /* Dispatch watches.  Look each fd up in the *current* watch array
         * because an earlier callback may have deleted or replaced it. */
        for (size_t i = 0; i < watch_count; i++) {
            short revents = r->pfds[i].revents;
            if (!revents) continue;
            int fd = r->pfds[i].fd;
            EventMask mask = map_revents(revents);
            ReactorWatch *w = find_watch(r, fd);
            if (!w) continue;
            ReactorFn fn = w->fn;
            void *ud = w->ud;
            fn(ud, fd, mask);
        }

        /* Dispatch dynamic extra fds. */
        if (r->extra_handle) {
            for (int i = extra_start; i < nfds; i++) {
                if (!r->pfds[i].revents) continue;
                r->extra_handle(r->extra_ud, r->pfds[i].fd,
                                r->pfds[i].revents);
            }
        }

        /* Timerfd: drain the wakeup and fire every due timer. */
        if (r->pfds[watch_count].revents & POLLIN) {
            drain_timerfd(r);
            fire_timers(r);
        }

        if (r->after_fn) r->after_fn(r->after_ud);
    }

    return 0;

err:
    if (r->cancel_fn) r->cancel_fn(r->cancel_ud);
    return -1;
}
