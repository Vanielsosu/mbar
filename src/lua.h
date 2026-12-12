#ifndef MP_LUA_H
#define MP_LUA_H

#include <stdbool.h>
#include "config.h"

/* Forward declaration. */
typedef struct lua_State lua_State;

/* Lua module context passed to scripts. */
typedef struct LuaModule {
    lua_State *L;
    ConfigStore *store;
    const char *config_path;
} LuaModule;

/* Initialize the Lua state and load modules from the modules directory.
 * Returns the lua_State or NULL on failure. */
lua_State *lua_init(LuaModule *mod, const char *config_path,
                    const char *modules_dir, ConfigStore *store);

/* Call a Lua function by name with no arguments. Returns true if the function
 * exists and was called without error. */
bool mp_lua_call(lua_State *L, const char *name);

/* Free the Lua state. */
void lua_close(lua_State *L);

#endif /* MP_LUA_H */
