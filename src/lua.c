#include "lua.h"
#include "ipc.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>

/* ------------------------------------------------------------------ */
/* C API exposed to Lua scripts                                        */
/* ------------------------------------------------------------------ */

/* panel.dispatch(func, ...) — call a MangoWM dispatch function. */
static int l_dispatch(lua_State *L) {
    const char *func = luaL_checkstring(L, 1);
    /* Build "func,arg1,arg2,..." from the stack. */
    char buf[512];
    int n = lua_gettop(L);
    int pos = snprintf(buf, sizeof(buf), "%s", func);
    for (int i = 2; i <= n && pos < (int)sizeof(buf) - 1; i++) {
        if (lua_isstring(L, i)) {
            pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, ",%s",
                            lua_tostring(L, i));
        }
    }
    /* The IPC handle is stored as a light userdata global. */
    lua_getglobal(L, "panel_ipc");
    Ipc *ipc = (Ipc *)lua_touserdata(L, -1);
    lua_pop(L, 1);
    if (!ipc) {
        lua_pushboolean(L, 0);
        return 1;
    }
    bool ok = ipc_dispatch(ipc, buf);
    lua_pushboolean(L, ok);
    return 1;
}

/* panel.query(cmd) — run a one-shot IPC query, return the JSON string. */
static int l_query(lua_State *L) {
    const char *cmd = luaL_checkstring(L, 1);
    lua_getglobal(L, "panel_ipc");
    Ipc *ipc = (Ipc *)lua_touserdata(L, -1);
    lua_pop(L, 1);
    if (!ipc) {
        lua_pushnil(L);
        return 1;
    }
    char *resp = NULL;
    if (!ipc_query(ipc, cmd, &resp)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushstring(L, resp);
    free(resp);
    return 1;
}

/* panel.config(key) — read a config value (stub: returns nil for now). */
static int l_config(lua_State *L) {
    (void)luaL_checkstring(L, 1);
    lua_pushnil(L);
    return 1;
}

/* panel.log(msg) — print a message to stderr. */
static int l_log(lua_State *L) {
    const char *msg = luaL_checkstring(L, 1);
    fprintf(stderr, "[panel.lua] %s\n", msg);
    return 0;
}

static const luaL_Reg panel_funcs[] = {
    {"dispatch", l_dispatch},
    {"query", l_query},
    {"config", l_config},
    {"log", l_log},
    {NULL, NULL},
};

/* ------------------------------------------------------------------ */
/* Init                                                                */
/* ------------------------------------------------------------------ */

lua_State *lua_init(LuaModule *mod, const char *config_path,
                    const char *modules_dir, ConfigStore *store) {
    lua_State *L = luaL_newstate();
    if (!L) return NULL;
    luaL_openlibs(L);

    mod->L = L;
    mod->config_path = config_path;
    mod->store = store;

    /* Register the panel module. */
    luaL_newlib(L, panel_funcs);
    lua_setglobal(L, "panel");

    /* Load all .lua files from the modules directory, sorted. */
    DIR *dir = opendir(modules_dir);
    if (dir) {
        /* Collect filenames. */
        char **files = NULL;
        int count = 0, cap = 0;
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            size_t len = strlen(ent->d_name);
            if (len < 4 || strcmp(ent->d_name + len - 4, ".lua") != 0)
                continue;
            if (count + 1 >= cap) {
                cap = cap ? cap * 2 : 8;
                files = realloc(files, (size_t)cap * sizeof(char *));
            }
            files[count++] = strdup(ent->d_name);
        }
        closedir(dir);

        /* Sort. */
        for (int i = 0; i < count - 1; i++)
            for (int j = 0; j < count - i - 1; j++)
                if (strcmp(files[j], files[j+1]) > 0) {
                    char *tmp = files[j];
                    files[j] = files[j+1];
                    files[j+1] = tmp;
                }

        /* Load each. */
        char path[1024];
        for (int i = 0; i < count; i++) {
            snprintf(path, sizeof(path), "%s/%s", modules_dir, files[i]);
            if (luaL_dofile(L, path) != LUA_OK) {
                fprintf(stderr, "[panel.lua] error loading %s: %s\n",
                        files[i], lua_tostring(L, -1));
                lua_pop(L, 1);
            }
            free(files[i]);
        }
        free(files);
    }

    return L;
}

bool mp_lua_call(lua_State *L, const char *name) {
    lua_getglobal(L, name);
    if (!lua_isfunction(L, -1)) {
        lua_pop(L, 1);
        return false;
    }
    if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
        fprintf(stderr, "[panel.lua] error calling %s: %s\n",
                name, lua_tostring(L, -1));
        lua_pop(L, 1);
        return false;
    }
    return true;
}

void lua_close(lua_State *L) {
    if (L) lua_close(L);
}
