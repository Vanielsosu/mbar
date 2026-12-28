/* lua_reload.h — Reactor-driven inotify hot-reload watcher for Lua modules. */
#ifndef MP_LUA_RELOAD_H
#define MP_LUA_RELOAD_H

#include <stdbool.h>
#include "core/reactor.h"

typedef struct LuaReloader LuaReloader;
/* Called after 150ms debounce when a Lua module changed on disk.
 * `modname` is the module name (e.g. "audio", "mpris"), or NULL when a
 * shared helper (`_*.lua`) changed and all Lua widgets should reload. */
typedef void (*LuaReloadFn)(void *ud, const char *modname);

LuaReloader *lua_reload_create(Reactor *r, const char *lua_dir,
                               LuaReloadFn cb, void *ud);
void lua_reload_destroy(LuaReloader *lr);
/* Update the watched directory (no-op if unchanged; pass NULL/"" to resolve default). */
void lua_reload_set_dir(LuaReloader *lr, const char *lua_dir);

#endif /* MP_LUA_RELOAD_H */
