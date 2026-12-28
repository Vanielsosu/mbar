/* lua_widget.h — public API for custom Lua widgets ("lua:<name>" bar entries). */
#ifndef LUA_WIDGET_H
#define LUA_WIDGET_H

#include <poll.h>
#include <stdbool.h>
#include <stddef.h>

#include "config.h"
#include "platform/backend.h"

struct Bar; /* forward */
struct Widget;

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

/* Give the panel the compositor backend used by panel.dispatch()/query().
 * May be called with NULL (dispatch then always returns false). */
void lua_widget_set_backend(CompositorBackend *backend);

/* Give the Lua host the StateBus used by mbar.subscribe()/mbar.publish().
 * May be called with NULL (mbar.publish() then only reaches Lua subscribers,
 * and no C state events are forwarded to Lua). */
struct StateBus;
void lua_widget_set_bus(struct StateBus *bus);

/* Give the Lua host the current monitor/tag/layout snapshot used by
 * panel.monitors() and panel.active_layout(). May be called with (NULL, 0)
 * to clear. The pointer must remain valid until the next call or shutdown. */
void lua_widget_set_monitors(const IpcMonitor *monitors, int count);

/* Create a widget for the bar entry "lua:<name>"; returns NULL on error
 * (module missing / not loadable) and logs the reason to stderr. */
struct Widget *lua_widget_create(struct Bar *bar, const Config *cfg,
                                 const char *name);

/* panel.watch()/panel.exec_async() plumbing for the main loop.
 *
 * lua_widget_watch_fd_count(): number of currently pollable pipes; the main
 * loop sizes/reallocs its pollfd array with 6 + this count each iteration,
 * so there is no fixed cap on watches/exec_async jobs across widgets.
 *
 * lua_widget_watch_fds(): respawn any watch whose child exited (fd < 0 and
 * the respawn delay elapsed), then fill fds[start .. start+max-1] with the
 * still-alive watch pipes and pending panel.exec_async() pipes (events =
 * POLLIN, revents = 0). Returns the number of entries filled (0..max).
 * Callers must not exceed the array bounds.
 *
 * lua_widget_watch_handle(): poll reported `revents` on `fd`; drain the pipe,
 * invoke the owning widget's Lua callback per complete line and refresh the
 * widget's text. Dead pipes (EOF/error) are closed and scheduled for a lazy
 * respawn ~2 s later; the watch stays registered.
 *
 * An fd belonging to a panel.exec_async() job instead accumulates stdout
 * (capped at 64 KiB); when the child's stdout reaches EOF (or a read error
 * occurs) the job's Lua callback is invoked once with the full output and
 * the job is freed and the widget refreshed. */
int lua_widget_watch_fd_count(void);
int lua_widget_watch_fds(struct pollfd *fds, int start, int max);
void lua_widget_watch_handle(int fd, short revents);

/* Publish a topic and optional string payload to the Lua event bus
 * (mbar.subscribe() callbacks) and, for built-in topics, to the C StateBus.
 * Returns the number of Lua subscribers notified. */
int lua_widget_publish(const char *topic, const char *payload);

/* Hot-reload Lua widget module(s) in-place. When modname is NULL, empty, or
 * starts with '_' (a shared helper module), clears cached helper/widget
 * modules from package.loaded and reloads all live Lua widget instances.
 * Otherwise clears package.loaded[modname] and reloads matching instances.
 * Returns the number of reloaded widget instances. */
int lua_widget_reload_module(const char *modname);

#endif