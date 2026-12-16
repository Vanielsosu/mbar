/* lua_widget.h — public API for custom Lua widgets ("lua:<name>" bar entries). */
#ifndef LUA_WIDGET_H
#define LUA_WIDGET_H

#include <poll.h>
#include <stdbool.h>
#include <stddef.h>

#include "config.h"

/* Maximum number of panel.watch() pipes the main loop polls at once.
 * Watchers beyond this are not polled (their output is picked up when a
 * slot frees up); the main loop sizes its pollfd array accordingly. */
#define LUA_WATCH_MAX_FDS 16

struct Bar; /* forward */
struct Widget;
typedef struct Ipc Ipc;

/* Initialise the shared Lua state and scan the module directory.
 * Returns false and fills err when Lua is unavailable or the directory is
 * missing; widgets simply do not appear in that case. */
bool lua_widget_init(const Config *cfg, char *err, size_t errlen);
void lua_widget_shutdown(void);

/* The shared Lua state (NULL before init / after shutdown). Exposed for
 * testing only; widgets must not hold on to it. */
struct lua_State;
struct lua_State *lua_widget_state(void);

/* Memory used by the shared Lua state in kB (LUA_GCCOUNT); 0 when the
 * state is NULL. Used for memory reports. */
long lua_widget_memory_kb(void);

/* Give the panel IPC connection used by panel.dispatch()/panel.query().
 * May be called with NULL (dispatch then always returns false). */
void lua_widget_set_ipc(Ipc *ipc);

/* Create a widget for the bar entry "lua:<name>"; returns NULL on error
 * (module missing / not loadable) and logs the reason to stderr. */
struct Widget *lua_widget_create(struct Bar *bar, const Config *cfg,
                                 const char *name);

/* panel.watch() plumbing for the main loop.
 *
 * lua_widget_watch_fds(): respawn any watch whose child exited (fd < 0 and
 * the respawn delay elapsed), then fill fds[start .. start+max-1] with the
 * still-alive watch pipes (events = POLLIN, revents = 0). Returns the number
 * of entries filled (0..max). Callers must not exceed the array bounds.
 *
 * lua_widget_watch_handle(): poll reported `revents` on `fd`; drain the pipe,
 * invoke the owning widget's Lua callback per complete line and refresh the
 * widget's text. Dead pipes (EOF/error) are closed and scheduled for a lazy
 * respawn ~2 s later; the watch stays registered. */
int lua_widget_watch_fds(struct pollfd *fds, int start, int max);
void lua_widget_watch_handle(int fd, short revents);

#endif