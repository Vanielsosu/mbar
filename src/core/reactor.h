/* reactor.h — poll(2)-based event loop with monotonic timers.
 *
 * Fd watches and timers are dynamically sized.  Timers are backed by a
 * binary min-heap; a single timerfd wakes poll() at the earliest timer
 * deadline.  Callbacks may add/remove watches and timers.
 */
#ifndef MBAR_CORE_REACTOR_H
#define MBAR_CORE_REACTOR_H

#include <poll.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct Reactor Reactor;
typedef uint32_t EventMask;
enum { EV_READ = 1u<<0, EV_WRITE = 1u<<1, EV_ERR = 1u<<2, EV_HUP = 1u<<3 };
typedef void (*ReactorFn)(void *ud, int fd, EventMask events);
typedef void (*TimerFn)(void *ud, int timer_id);
typedef int  (*ReactorPrepareFn)(void *ud);          /* called immediately before poll(); 0 => stop loop without polling */
typedef void (*ReactorHookFn)(void *ud);             /* after-events hook, and cancel hook on poll EINTR */
typedef int  (*ReactorExtraFillFn)(void *ud, struct pollfd *fds, int start, int max); /* fill dynamic pollfds, returns count (0..max) */
typedef void (*ReactorExtraHandleFn)(void *ud, int fd, short revents);

Reactor *reactor_new(void);
void reactor_destroy(Reactor *r);
bool reactor_add_fd(Reactor *r, int fd, EventMask events, ReactorFn fn, void *ud);
    /* adds or replaces watch for fd; events uses EV_READ/EV_WRITE; returns false on bad args/OOM */
bool reactor_del_fd(Reactor *r, int fd);
int  reactor_add_timer(Reactor *r, long long delay_ms, bool repeat, TimerFn fn, void *ud);
    /* returns unique positive timer id (1,2,3,...), 0 on failure. delay_ms<=0 means due immediately.
       repeat=true reschedules every delay_ms from the previous due time (catch up: if due<now, due=now+delay_ms). */
void reactor_cancel_timer(Reactor *r, int timer_id);
void reactor_set_prepare(Reactor *r, ReactorPrepareFn fn, void *ud);
void reactor_set_after(Reactor *r, ReactorHookFn fn, void *ud);   /* called after events+timer dispatch each iteration */
void reactor_set_cancel(Reactor *r, ReactorHookFn fn, void *ud);  /* called when poll() returns EINTR */
void reactor_set_extra_fds(Reactor *r, ReactorExtraFillFn fill, ReactorExtraHandleFn handle, void *ud);
void reactor_stop(Reactor *r);
int  reactor_run(Reactor *r);   /* 0 normal stop, -1 poll error */
long long reactor_now_ms(void); /* CLOCK_MONOTONIC milliseconds */

#endif /* MBAR_CORE_REACTOR_H */
