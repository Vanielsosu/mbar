/* lua_widget.h — public API for custom Lua widgets ("lua:<name>" bar entries). */
#ifndef LUA_WIDGET_H
#define LUA_WIDGET_H

#include <stdbool.h>
#include <stddef.h>

#include "config.h"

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

/* Give the panel IPC connection used by panel.dispatch()/panel.query().
 * May be called with NULL (dispatch then always returns false). */
void lua_widget_set_ipc(Ipc *ipc);

/* Create a widget for the bar entry "lua:<name>"; returns NULL on error
 * (module missing / not loadable) and logs the reason to stderr. */
struct Widget *lua_widget_create(struct Bar *bar, const Config *cfg,
                                 const char *name);

#endif