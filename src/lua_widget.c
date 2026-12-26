/* lua_widget.c — custom Lua widgets for mbar ("lua:<name>" entries).
 *
 * One shared lua_State for the whole panel, created lazily on the first
 * lua_widget_create(). Each bar entry "lua:<name>" loads <lua_dir>/<name>.lua
 * through require(), so modules can require() each other. Per-widget options
 * live in the TOML section [widget.lua.<name>]: the colon of the bar name
 * becomes a dot in the options type string ("lua:cpu_temp" -> "lua.cpu_temp"),
 * because TOML section names cannot contain ':'.
 *
 * Module contract (documented in SPEC.md §14 and README.md):
 *   local M = {}
 *   function M.init(opts) end               -- optional; once per widget
 *   function M.text(opts) return "..." end  -- REQUIRED; bar text
 *   function M.icon(opts) return nil | "name" end -- optional; named icon file
 *                                           -- from icons-path/bundled icons
 *   function M.tick_ms() return 1000 end    -- optional; default 1000, 100..60000
 *   function M.click(button, x, y, opts) end -- optional; true = changed
 *   function M.scroll(delta, opts) end      -- optional (delta only)
 *   function M.dropdown(opts) end           -- optional; nil or
 *                                           -- {width, height, lines = {...}}
 *                                           -- or {width, height, title, items}
 *   return M
 *
 * Drop-down contract (two styles; `lines` keeps the old non-clickable
 * rendering, `items` adds interactive rows):
 *   {width = N, height = N (optional when `lines` is given),
 *    title = "..." (optional),
 *    lines = {"text", ...}}                 -- legacy: plain rows, not clickable
 *   {width = N, height = N (optional), title = "..." (optional),
 *    items = { {sep = true},                -- thin separator row (8 px)
 *              {label = "text",             -- clickable row (26 px)
 *               callback = function(opts) end }, ... }}
 * `items` rows are clickable: a click maps y to the row (title header 30 px,
 * row 26 px, separator 8 px) and invokes the Lua callback with (opts). After
 * a callback the drop-down is re-fetched (M.dropdown() runs again) so the
 * menu refreshes live; the callback's return value does not matter.
 *
 * The `panel` table: panel.dispatch(cmd) -> bool, panel.query(cmd) ->
 * string|nil, panel.exec(cmd) -> string|nil (popen output, 64 KiB cap),
 * panel.exec_async(cmd, callback) -> true|nil (callback runs once in the
 * main loop with the command's stdout, 64 KiB cap), panel.log(msg),
 * panel.now() -> integer ms.
 */

#include "log.h"
#include "lua_widget.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dirent.h>
#include <fcntl.h>
#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>
#include <math.h>
#include <poll.h>
#include <stdbool.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

#include "art_cache.h"
#include "bar.h"
#include "icon.h"
#include "platform/backend.h"
#include "render.h"
#include "widget.h"
#include "widgets/widget_int.h"

#include "lua_widget_internal.h"

#define LUA_BAR_CTRL_MAX       8
#define LUA_BAR_CTRL_GAP       4
#define LUA_BAR_CTRL_PAD       4
#define LUA_DD_IMAGE_MIN       32
#define LUA_DD_IMAGE_MAX       96
#define LUA_DD_IMAGE_DEF       56
#define LUA_DD_DRAG_THROTTLE_MS 50

/* Single owned host state (Phase 3: no extern globals L / g_widgets /
 * g_current). Widgets live in g_host.widgets; every C function exposed to
 * Lua is a closure over a LuaWidgetCtx. */
static LuaHost g_host = {0};
static const CompositorBackend *g_lua_backend = NULL;

LuaHost *lua_host(void) { return &g_host; }

void lua_widget_set_backend(CompositorBackend *backend) {
    g_lua_backend = backend;
}

void lua_widget_set_monitors(const IpcMonitor *monitors, int count) {
    g_host.monitors = (monitors && count > 0) ? monitors : NULL;
    g_host.monitor_count = (monitors && count > 0) ? count : 0;
}

static void lua_host_on_statebus(void *ud, uint32_t topics);

/* Bridge app StateBus events to Lua mbar.subscribe() callbacks. */
void lua_widget_set_bus(StateBus *bus) {
    if (g_host.bus == bus) return;
    if (g_host.bus && g_host.bus_sub)
        statebus_unsubscribe(g_host.bus, g_host.bus_sub);
    g_host.bus = bus;
    g_host.bus_sub = 0;
    if (bus)
        g_host.bus_sub = statebus_subscribe(bus, STATEBUS_TOPIC_ALL,
                                            lua_host_on_statebus, NULL);
}

/* ------------------------------------------------------------------ */
/* mbar.subscribe()/mbar.publish() and the StateBus bridge             */
/* ------------------------------------------------------------------ */

static int lw_topic_bit(const char *name) {
    return (int)statebus_topic_bit(name);
}

static void lw_sub_unref_all(LuaWidgetData *d) {
    for (int i = 0; i < d->nsubs; i++) {
        if (d->subs[i].ref != LUA_NOREF && g_host.L)
            luaL_unref(g_host.L, LUA_REGISTRYINDEX, d->subs[i].ref);
        free(d->subs[i].topic);
    }
    d->nsubs = 0;
}

/* Call one subscriber callback as fn(topic, payload) or fn(topic, nil).
 * `payload_idx` is an absolute stack index of the payload value when
 * has_payload is true. Must run with a valid Lua state. */
static void lw_invoke_sub(LuaWidgetData *d, int ref, const char *topic,
                          bool has_payload, int payload_idx) {
    lua_State *ls = g_host.L;
    if (!ls || ref == LUA_NOREF) return;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, ref);
    if (!lua_isfunction(ls, -1)) {
        lua_pop(ls, 1);
        return;
    }
    lua_pushstring(ls, topic ? topic : "");
    if (has_payload) lua_pushvalue(ls, payload_idx);
    else lua_pushnil(ls);
    int rc = lua_pcall(ls, 2, 0, 0);
    if (rc != LUA_OK) {
        const char *err = lua_tostring(ls, -1);
        lw_log(d, "subscribe callback", err);
        lua_pop(ls, 1);
    }
}

/* Dispatch a topic to every Lua subscriber on every widget. Lua callbacks
 * are invoked synchronously on the main loop, and notified widgets refresh
 * immediately so event-driven widgets (tick_ms = 0) update without waiting. */
static void lw_dispatch_topic(const char *topic, uint32_t bit,
                              bool has_payload, int payload_idx) {
    for (int wi = 0; wi < g_host.nwidgets; wi++) {
        LuaWidgetData *d = g_host.widgets[wi];
        if (!d) continue;
        bool notified = false;
        int nsubs = d->nsubs;
        for (int si = 0; si < nsubs && si < d->nsubs; si++) {
            uint32_t sbit = d->subs[si].bit;
            const char *stopic = d->subs[si].topic;
            int sref = d->subs[si].ref;
            bool match = (bit && (sbit & bit)) ||
                         (topic && stopic && strcmp(stopic, topic) == 0);
            if (match) {
                lw_invoke_sub(d, sref, topic ? topic : stopic,
                              has_payload, payload_idx);
                notified = true;
            }
        }
        if (notified && !d->broken && !d->refreshing && d->ref != LUA_NOREF) {
            if (refresh_text(d) && d->bar)
                bar_redraw(d->bar);
        }
    }
}

/* StateBus subscription callback: forward compositor/app state changes to
 * Lua subscribers (mbar.publish() suppresses this since it already calls
 * Lua subscribers with the explicit payload). */
static void lua_host_on_statebus(void *ud, uint32_t topics) {
    (void)ud;
    if (g_host.publishing_lua) return;
    for (int wi = 0; wi < g_host.nwidgets; wi++) {
        LuaWidgetData *d = g_host.widgets[wi];
        if (!d) continue;
        bool notified = false;
        int nsubs = d->nsubs;
        for (int si = 0; si < nsubs && si < d->nsubs; si++) {
            if (d->subs[si].bit && (d->subs[si].bit & topics)) {
                int sref = d->subs[si].ref;
                const char *stopic = d->subs[si].topic;
                lw_invoke_sub(d, sref, stopic, false, 0);
                notified = true;
            }
        }
        if (notified && !d->broken && !d->refreshing && d->ref != LUA_NOREF) {
            if (refresh_text(d) && d->bar)
                bar_redraw(d->bar);
        }
    }
}

/* mbar.subscribe(topic, fn) -> true | nil. Registers fn(topic, payload) on
 * this widget; `topic` is "monitors"/"clients"/"keyboard"/"tray"/"notify"/
 * "theme"/"config" or any custom string (fed by mbar.publish). */
static int l_mbar_subscribe(lua_State *ls) {
    LuaWidgetData *d = lw_ctx_data(ls);
    const char *topic = luaL_checkstring(ls, 1);
    luaL_checktype(ls, 2, LUA_TFUNCTION);
    if (!d) {
        log_warn("lua: mbar.subscribe() called without a widget context\n");
        lua_pushnil(ls);
        return 1;
    }
    if (d->nsubs >= d->subs_cap) {
        int nc = d->subs_cap ? d->subs_cap * 2 : 4;
        LuaSub *ns = realloc(d->subs, (size_t)nc * sizeof(*ns));
        if (!ns) {
            log_warn("[lua] widget '%s': mbar.subscribe(): out of memory\n", d->name);
            lua_pushnil(ls);
            return 1;
        }
        d->subs = ns;
        d->subs_cap = nc;
    }
    LuaSub *sub = &d->subs[d->nsubs];
    memset(sub, 0, sizeof(*sub));
    sub->topic = strdup(topic);
    sub->bit = (uint32_t)lw_topic_bit(topic);
    if (!sub->topic) {
        lua_pushnil(ls);
        return 1;
    }
    lua_pushvalue(ls, 2);
    sub->ref = luaL_ref(ls, LUA_REGISTRYINDEX);
    d->nsubs++;
    lua_pushboolean(ls, 1);
    return 1;
}

/* mbar.publish(topic, payload) -> true | nil. Built-in topic names also
 * publish on the C StateBus (so C subscribers/bars see the change); every
 * Lua subscriber registered for that topic receives fn(topic, payload).
 * Custom topic names only reach Lua subscribers. */
static int l_mbar_publish(lua_State *ls) {
    const char *topic = luaL_checkstring(ls, 1);
    int top = lua_gettop(ls);
    bool has_payload = top >= 2;
    uint32_t bit = (uint32_t)lw_topic_bit(topic);
    bool ok = false;
    if (bit && g_host.bus) {
        g_host.publishing_lua = true;
        statebus_publish(g_host.bus, bit);
        g_host.publishing_lua = false;
        ok = true;
    }
    lw_dispatch_topic(topic, bit, has_payload, 2);
    lua_pushboolean(ls, ok);
    return 1;
}

static const luaL_Reg mbar_funcs[] = {
    {"subscribe", l_mbar_subscribe},
    {"publish",   l_mbar_publish},
    {NULL, NULL},
};

/* ------------------------------------------------------------------ */
/* panel.* C functions (dispatch/query/log/now; children in lua_children.c) */
/* ------------------------------------------------------------------ */

static int l_panel_dispatch(lua_State *ls) {
    const char *cmd = luaL_checkstring(ls, 1);
    bool ok = backend_dispatch(g_lua_backend, cmd);
    lua_pushboolean(ls, ok);
    return 1;
}

static int l_panel_query(lua_State *ls) {
    const char *cmd = luaL_checkstring(ls, 1);
    char *out = NULL;
    if (!backend_query(g_lua_backend, cmd, &out) || !out) {
        lua_pushnil(ls);
        return 1;
    }
    lua_pushstring(ls, out);
    free(out);
    return 1;
}

static int l_panel_log(lua_State *ls) {
    const char *msg = luaL_checkstring(ls, 1);
    log_warn("lua: %s\n", msg);
    return 0;
}

static int l_panel_now(lua_State *ls) {
    lua_pushinteger(ls, (lua_Integer)render_now_ms());
    return 1;
}

/* panel.monitors() -> array of monitor tables | nil.
 * Read-only view of the host's current MangoWM monitor/tag/layout snapshot. */
static int l_panel_monitors(lua_State *ls) {
    if (!g_host.monitors || g_host.monitor_count <= 0) {
        lua_pushnil(ls);
        return 1;
    }
    lua_createtable(ls, g_host.monitor_count, 0);
    for (int i = 0; i < g_host.monitor_count; i++) {
        const IpcMonitor *m = &g_host.monitors[i];
        lua_createtable(ls, 0, 4);

        lua_pushstring(ls, m->name);
        lua_setfield(ls, -2, "name");

        lua_pushboolean(ls, m->active);
        lua_setfield(ls, -2, "is_active");

        lua_pushstring(ls, m->layout_symbol);
        lua_setfield(ls, -2, "layout_symbol");

        int ntags = m->tag_count;
        if (ntags < 0) ntags = 0;
        if (ntags > 32) ntags = 32;
        lua_createtable(ls, ntags, 0);
        for (int j = 0; j < ntags; j++) {
            const IpcTag *t = &m->tags[j];
            lua_createtable(ls, 0, 5);

            lua_pushinteger(ls, t->index);
            lua_setfield(ls, -2, "index");

            lua_pushboolean(ls, t->is_active);
            lua_setfield(ls, -2, "is_active");

            lua_pushboolean(ls, t->is_urgent);
            lua_setfield(ls, -2, "is_urgent");

            lua_pushstring(ls, t->layout);
            lua_setfield(ls, -2, "layout");

            lua_pushinteger(ls, t->client_count);
            lua_setfield(ls, -2, "client_count");

            lua_rawseti(ls, -2, j + 1);
        }
        lua_setfield(ls, -2, "tags");

        lua_rawseti(ls, -2, i + 1);
    }
    return 1;
}

/* panel.active_layout([monitor_name]) -> symbol|nil, tag_idx|nil, mon_name
 * (or nil when no monitor state is available or monitor_name is not found). */
static int l_panel_active_layout(lua_State *ls) {
    const char *mon_name = luaL_optstring(ls, 1, NULL);
    if (!g_host.monitors || g_host.monitor_count <= 0) {
        lua_pushnil(ls);
        return 1;
    }
    const IpcMonitor *chosen = NULL;
    if (mon_name && mon_name[0]) {
        for (int i = 0; i < g_host.monitor_count; i++) {
            if (strcmp(g_host.monitors[i].name, mon_name) == 0) {
                chosen = &g_host.monitors[i];
                break;
            }
        }
        if (!chosen) {
            lua_pushnil(ls);
            return 1;
        }
    } else {
        for (int i = 0; i < g_host.monitor_count; i++) {
            if (g_host.monitors[i].active) {
                chosen = &g_host.monitors[i];
                break;
            }
        }
        if (!chosen) chosen = &g_host.monitors[0];
    }

    const char *symbol = NULL;
    bool has_tag = false;
    int tag_idx = 0;
    int ntags = chosen->tag_count;
    if (ntags < 0) ntags = 0;
    if (ntags > 32) ntags = 32;
    for (int j = 0; j < ntags; j++) {
        if (chosen->tags[j].is_active) {
            tag_idx = chosen->tags[j].index;
            has_tag = true;
            if (chosen->tags[j].layout[0])
                symbol = chosen->tags[j].layout;
            break;
        }
    }
    if (!symbol && chosen->layout_symbol[0])
        symbol = chosen->layout_symbol;

    if (symbol) lua_pushstring(ls, symbol);
    else        lua_pushnil(ls);
    if (has_tag) lua_pushinteger(ls, tag_idx);
    else         lua_pushnil(ls);
    lua_pushstring(ls, chosen->name);
    return 3;
}

static const luaL_Reg panel_funcs[] = {
    {"dispatch",      l_panel_dispatch},
    {"query",         l_panel_query},
    {"exec",          l_panel_exec},
    {"log",           l_panel_log},
    {"now",           l_panel_now},
    {"watch",         l_panel_watch},
    {"exec_async",    l_panel_exec_async},
    {"monitors",      l_panel_monitors},
    {"active_layout", l_panel_active_layout},
    {NULL, NULL},
};

/* Push a panel table whose functions are closures over `ctx` (NULL for the
 * global fallback used by helper modules loaded via require()). Leaves the
 * table on the stack. */
static void push_panel_table(lua_State *ls, LuaWidgetCtx *ctx) {
    lua_newtable(ls);
    for (const luaL_Reg *r = panel_funcs; r->name; r++) {
        lua_pushlightuserdata(ls, ctx);
        lua_pushcclosure(ls, r->func, 1);
        lua_setfield(ls, -2, r->name);
    }
    /* Linux input button codes, so modules don't hard-code magic numbers. */
    lua_pushinteger(ls, 0x110u); lua_setfield(ls, -2, "BTN_LEFT");
    lua_pushinteger(ls, 0x111u); lua_setfield(ls, -2, "BTN_RIGHT");
    lua_pushinteger(ls, 0x112u); lua_setfield(ls, -2, "BTN_MIDDLE");
}

/* Push an mbar table whose functions are closures over `ctx`. */
static void push_mbar_table(lua_State *ls, LuaWidgetCtx *ctx) {
    lua_newtable(ls);
    for (const luaL_Reg *r = mbar_funcs; r->name; r++) {
        lua_pushlightuserdata(ls, ctx);
        lua_pushcclosure(ls, r->func, 1);
        lua_setfield(ls, -2, r->name);
    }
}

/* Register the global fallback panel/mbar tables (used by helper modules
 * loaded via require(), which run in the global environment). */
static void register_global_api(lua_State *ls) {
    push_panel_table(ls, NULL);
    lua_setglobal(ls, "panel");
    push_mbar_table(ls, NULL);
    lua_setglobal(ls, "mbar");
}

/* ------------------------------------------------------------------ */
/* Shared state / module search path                                   */
/* ------------------------------------------------------------------ */

/* Expand a leading "~" to $HOME into dst; returns dst. */
static char *expand_tilde(char *dst, size_t n, const char *src) {
    const char *home = getenv("HOME");
    if (src[0] == '~' && (src[1] == '\0' || src[1] == '/')) {
        if (home && home[0]) snprintf(dst, n, "%s%s", home, src + 1);
        else                 snprintf(dst, n, "%s", src + 1);
    } else {
        snprintf(dst, n, "%s", src);
    }
    return dst;
}

static void add_to_path(lua_State *ls, const char *dir) {
    if (!dir || !dir[0]) return;
    lua_getglobal(ls, "package");
    if (lua_istable(ls, -1)) {
        lua_getfield(ls, -1, "path");
        const char *cur = lua_isstring(ls, -1) ? lua_tostring(ls, -1) : "";
        char buf[2048];
        snprintf(buf, sizeof(buf), "%s/?.lua;%s/?/init.lua;%s", dir, dir, cur);
        lua_pop(ls, 1);
        lua_pushstring(ls, buf);
        lua_setfield(ls, -2, "path");
    }
    lua_pop(ls, 1);
}

static bool dir_exists(const char *dir) {
    DIR *d = dir ? opendir(dir) : NULL;
    if (!d) return false;
    closedir(d);
    return true;
}

bool lua_widget_init(const Config *cfg, char *err, size_t errlen) {
    if (g_host.L) return true; /* already initialised */

    g_host.L = luaL_newstate();
    if (!g_host.L) {
        if (err && errlen)
            snprintf(err, errlen, "cannot create Lua state (out of memory?)");
        return false;
    }
    lua_State *ls = g_host.L;
    luaL_openlibs(ls);
    register_global_api(ls);

    char dir[1024];
    expand_tilde(dir, sizeof(dir), cfg && cfg->lua_dir[0] ? cfg->lua_dir : "");
    bool found = false;
    if (dir[0] && dir_exists(dir)) { add_to_path(ls, dir); found = true; }
    /* Installed modules (make install) and project modules (running from a
     * source checkout) are always available as fallbacks. */
    if (dir_exists("/usr/share/mbar/modules")) {
        add_to_path(ls, "/usr/share/mbar/modules");
        found = true;
    }
    if (dir_exists("modules")) { add_to_path(ls, "modules"); found = true; }
    if (!found) {
        if (err && errlen)
            snprintf(err, errlen, "Lua module directory not found: %s",
                     dir[0] ? dir : "(no [lua] dir configured, and neither "
                                    "/usr/share/mbar/modules nor ./modules "
                                    "exists)");
        lua_close(ls);
        g_host.L = NULL;
        return false;
    }
    return true;
}

void lua_widget_shutdown(void) {
    if (g_host.bus && g_host.bus_sub)
        statebus_unsubscribe(g_host.bus, g_host.bus_sub);
    lua_children_shutdown();
    if (g_host.L) {
        lua_close(g_host.L);
        g_host.L = NULL;
    }
    g_host.bus = NULL;
    g_host.bus_sub = 0;
    g_host.publishing_lua = false;
    g_host.monitors = NULL;
    g_host.monitor_count = 0;
    free(g_host.widgets);
    g_host.widgets = NULL;
    g_host.nwidgets = 0;
    g_host.widgets_cap = 0;
}

struct lua_State *lua_widget_state(void) { return g_host.L; }

long lua_widget_memory_kb(void) {
    if (!g_host.L) return 0;
    return (long)lua_gc(g_host.L, LUA_GCCOUNT, 0);
}

/* ------------------------------------------------------------------ */
/* Widget ops                                                          */
/* ------------------------------------------------------------------ */

void lw_log(const LuaWidgetData *d, const char *what, const char *err) {
    log_warn("[lua] widget '%s': %s: %s\n", d->name, what,
            err && *err ? err : "error");
}

/* Exponential retry backoff: 1s, 2s, 4s, 8s, 16s, 30s (capped). */
static long long lw_backoff_ms(int failures) {
    long long ms = 1000;
    for (int i = 1; i < failures && ms < 30000; i++) ms *= 2;
    if (ms > 30000) ms = 30000;
    return ms;
}

/* Mark the widget broken and schedule a reload: the next tick after the
 * backoff reloads the module from disk and retries M.text(). This makes
 * syntax/runtime errors recoverable without restarting mbar. */
static void lw_fail(LuaWidgetData *d, const char *what, const char *err) {
    lw_log(d, what, err);
    d->broken = true;
    if (d->fail_count < 30) d->fail_count++;
    d->retry_at = render_now_ms() + lw_backoff_ms(d->fail_count);
}

/* Build and cache the widget's opts table once in the Lua registry from
 * [widget.lua.<name>] config keys (every value pushed as a string). */
static void lw_build_opts(LuaWidgetData *d) {
    lua_State *ls = g_host.L;
    if (!ls || !d) return;
    if (d->opts_ref != LUA_NOREF) {
        luaL_unref(ls, LUA_REGISTRYINDEX, d->opts_ref);
        d->opts_ref = LUA_NOREF;
    }
    const WidgetTypeCfg *wt = config_widget_type(d->cfg, d->opt_type);
    lua_createtable(ls, 0, wt ? wt->nkeys : 0);
    if (wt) {
        for (int i = 0; i < wt->nkeys; i++) {
            lua_pushstring(ls, wt->vals[i] ? wt->vals[i] : "");
            lua_setfield(ls, -2, wt->keys[i]);
        }
    }
    d->opts_ref = luaL_ref(ls, LUA_REGISTRYINDEX);
}

/* Push the widget's cached opts table (empty fallback if opts_ref is unset). */
static void push_opts(lua_State *ls, const LuaWidgetData *d) {
    if (d && d->opts_ref != LUA_NOREF)
        lua_rawgeti(ls, LUA_REGISTRYINDEX, d->opts_ref);
    else
        lua_newtable(ls);
}

typedef enum {
    LW_CALL_OK = 0,       /* hook ran cleanly; `nres` values left on stack */
    LW_CALL_MISSING = 1,  /* hook field absent or not a function; stack clean */
    LW_CALL_ERR = -1,     /* lua_pcall errored (logged/failed); stack clean */
} LwCallStatus;

/* Unified module-hook caller: looks up M[method], checks lua_isfunction,
 * places it beneath any `nargs` arguments already pushed by the caller,
 * optionally appends the cached opts table, runs lua_pcall(..., nres, 0),
 * and cleans the stack on missing/error. On LW_CALL_OK exactly `nres`
 * results remain on top of the stack (no stray module table). */
static LwCallStatus lw_call_hook(LuaWidgetData *d, const char *method,
                                 int nargs, bool with_opts, int nres,
                                 bool fail_on_err) {
    lua_State *ls = g_host.L;
    if (!ls || !d || d->ref == LUA_NOREF) {
        if (ls && nargs > 0) lua_pop(ls, nargs);
        return LW_CALL_MISSING;
    }
    lua_rawgeti(ls, LUA_REGISTRYINDEX, d->ref);
    lua_getfield(ls, -1, method);
    lua_remove(ls, -2); /* drop module table; stack: [args..., fn] */
    if (!lua_isfunction(ls, -1)) {
        lua_pop(ls, nargs + 1);
        return LW_CALL_MISSING;
    }
    if (nargs > 0)
        lua_insert(ls, -(nargs + 1)); /* stack: [fn, args...] */
    int total_args = nargs;
    if (with_opts) {
        push_opts(ls, d);
        total_args++;
    }
    int rc = lua_pcall(ls, total_args, nres, 0);
    if (rc != LUA_OK) {
        const char *err = lua_tostring(ls, -1);
        if (fail_on_err) lw_fail(d, method, err);
        else             lw_log(d, method, err);
        lua_pop(ls, 1);
        return LW_CALL_ERR;
    }
    return LW_CALL_OK;
}

static void refresh_icon(LuaWidgetData *d);
static void lw_retry(LuaWidgetData *d, struct Widget *w, long long now_ms);
static void lw_dd_layout(LuaWidgetData *d);
static void lw_refresh_open_dropdown_impl(LuaWidgetData *d, bool rearm_tick);

static bool lw_has_hook(const LuaWidgetData *d, const char *method) {
    lua_State *ls = g_host.L;
    if (!ls || !d || d->broken || d->ref == LUA_NOREF) return false;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, d->ref);
    lua_getfield(ls, -1, method);
    bool is_fn = lua_isfunction(ls, -1);
    lua_pop(ls, 2);
    return is_fn;
}

static void lw_unref_controls(LuaWidgetData *d) {
    lua_State *ls = g_host.L;
    for (int i = 0; i < d->ncontrols; i++) {
        if (d->controls[i].ref != LUA_NOREF && ls)
            luaL_unref(ls, LUA_REGISTRYINDEX, d->controls[i].ref);
        d->controls[i].ref = LUA_NOREF;
    }
    d->ncontrols = 0;
}

/* Call M.text(opts); cache the result in d->text (and optional inline bar
 * controls). Returns true when any rendered field (text, icon, fg/bg style,
 * controls, broken) changed. */
bool refresh_text(LuaWidgetData *d) {
    if (!d || d->refreshing) return false;
    char prev_text[sizeof(d->text)];
    char prev_icon[sizeof(d->icon)];
    char prev_fg[sizeof(d->fg_style)];
    char prev_bg[sizeof(d->bg_style)];
    LuaBarControl prev_ctrls[LUA_BAR_CTRL_MAX];
    int prev_nctrls = d->ncontrols;
    bool prev_broken = d->broken;
    snprintf(prev_text, sizeof(prev_text), "%s", d->text);
    snprintf(prev_icon, sizeof(prev_icon), "%s", d->icon);
    snprintf(prev_fg, sizeof(prev_fg), "%s", d->fg_style);
    snprintf(prev_bg, sizeof(prev_bg), "%s", d->bg_style);
    if (prev_nctrls > LUA_BAR_CTRL_MAX) prev_nctrls = LUA_BAR_CTRL_MAX;
    for (int i = 0; i < prev_nctrls; i++) {
        prev_ctrls[i] = d->controls[i];
        prev_ctrls[i].ref = LUA_NOREF;
    }

    if (d->broken) {
        d->text[0] = '\0';
        lw_unref_controls(d);
        return prev_text[0] != '\0' || prev_nctrls != 0;
    }
    d->refreshing = true;
    d->fg_style[0] = '\0';
    d->bg_style[0] = '\0';
    lw_unref_controls(d);
    LwCallStatus st = lw_call_hook(d, "text", 0, true, 1, true);
    if (st == LW_CALL_MISSING) {
        lw_fail(d, "text", "missing or not a function");
        d->text[0] = '\0';
        d->refreshing = false;
        return true;
    }
    if (st != LW_CALL_OK) {
        d->text[0] = '\0';
        d->refreshing = false;
        return true;
    }
    lua_State *ls = g_host.L;
    bool got_text = false;
    if (lua_isstring(ls, -1)) {
        snprintf(d->text, sizeof(d->text), "%s", lua_tostring(ls, -1));
        got_text = true;
    } else if (lua_istable(ls, -1)) {
        /* Dynamic styling & inline clickable controls:
         * { text = "...", fg = "#rrggbb[aa]", bg = "#rrggbb[aa]",
         *   controls = { { label=, icon=, side="left"|"right", callback= } } } */
        int tbl = lua_absindex(ls, -1);
        lua_getfield(ls, tbl, "text");
        if (lua_isstring(ls, -1)) {
            snprintf(d->text, sizeof(d->text), "%s", lua_tostring(ls, -1));
            got_text = true;
        }
        lua_pop(ls, 1);
        lua_getfield(ls, tbl, "fg");
        if (lua_isstring(ls, -1)) {
            const char *f = lua_tostring(ls, -1);
            double r, g, b, a;
            if (f && parse_color(f, &r, &g, &b, &a))
                snprintf(d->fg_style, sizeof(d->fg_style), "%s", f);
        }
        lua_pop(ls, 1);
        lua_getfield(ls, tbl, "bg");
        if (lua_isstring(ls, -1)) {
            const char *f = lua_tostring(ls, -1);
            double r, g, b, a;
            if (f && parse_color(f, &r, &g, &b, &a))
                snprintf(d->bg_style, sizeof(d->bg_style), "%s", f);
        }
        lua_pop(ls, 1);
        lua_getfield(ls, tbl, "controls");
        if (lua_istable(ls, -1)) {
            int ctbl = lua_absindex(ls, -1);
            int n = (int)lua_rawlen(ls, ctbl);
            if (n > LUA_BAR_CTRL_MAX) n = LUA_BAR_CTRL_MAX;
            for (int i = 1; i <= n; i++) {
                lua_rawgeti(ls, ctbl, i);
                if (lua_istable(ls, -1)) {
                    int etbl = lua_absindex(ls, -1);
                    char lbl[sizeof(d->controls[0].label)] = "";
                    char ico[sizeof(d->controls[0].icon)] = "";
                    bool left = false;
                    int cb_ref = LUA_NOREF;
                    lua_getfield(ls, etbl, "label");
                    if (lua_isstring(ls, -1))
                        snprintf(lbl, sizeof(lbl), "%s", lua_tostring(ls, -1));
                    lua_pop(ls, 1);
                    lua_getfield(ls, etbl, "icon");
                    if (lua_isstring(ls, -1))
                        snprintf(ico, sizeof(ico), "%s", lua_tostring(ls, -1));
                    lua_pop(ls, 1);
                    lua_getfield(ls, etbl, "side");
                    if (lua_isstring(ls, -1) &&
                        strcmp(lua_tostring(ls, -1), "left") == 0)
                        left = true;
                    lua_pop(ls, 1);
                    lua_getfield(ls, etbl, "callback");
                    if (lua_isfunction(ls, -1))
                        cb_ref = luaL_ref(ls, LUA_REGISTRYINDEX);
                    else
                        lua_pop(ls, 1);
                    if (lbl[0] || ico[0]) {
                        if (d->ncontrols >= d->controls_cap) {
                            int nc = d->controls_cap ? d->controls_cap * 2
                                                     : LUA_BAR_CTRL_MAX;
                            if (nc > LUA_BAR_CTRL_MAX) nc = LUA_BAR_CTRL_MAX;
                            LuaBarControl *nb = realloc(
                                d->controls, (size_t)nc * sizeof(*nb));
                            if (nb) {
                                d->controls = nb;
                                d->controls_cap = nc;
                            }
                        }
                        if (d->ncontrols < d->controls_cap) {
                            LuaBarControl *c = &d->controls[d->ncontrols++];
                            memset(c, 0, sizeof(*c));
                            snprintf(c->label, sizeof(c->label), "%s", lbl);
                            snprintf(c->icon, sizeof(c->icon), "%s", ico);
                            c->ref = cb_ref;
                            c->left = left;
                            cb_ref = LUA_NOREF;
                        }
                    }
                    if (cb_ref != LUA_NOREF)
                        luaL_unref(ls, LUA_REGISTRYINDEX, cb_ref);
                }
                lua_pop(ls, 1);
            }
        }
        lua_pop(ls, 1);
    }
    if (!got_text) {
        lw_fail(d, "text", "did not return a string or {text=...} table");
        d->text[0] = '\0';
        lw_unref_controls(d);
    } else {
        d->broken = false;
        d->fail_count = 0;
        d->retry_at = 0;
    }
    lua_pop(ls, 1); /* result */
    refresh_icon(d);
    d->refreshing = false;
    bool ctrls_changed = (prev_nctrls != d->ncontrols);
    if (!ctrls_changed) {
        for (int i = 0; i < d->ncontrols; i++) {
            if (prev_ctrls[i].left != d->controls[i].left ||
                strcmp(prev_ctrls[i].label, d->controls[i].label) != 0 ||
                strcmp(prev_ctrls[i].icon, d->controls[i].icon) != 0) {
                ctrls_changed = true;
                break;
            }
        }
    }
    return prev_broken != d->broken ||
           strcmp(prev_text, d->text) != 0 ||
           strcmp(prev_icon, d->icon) != 0 ||
           strcmp(prev_fg, d->fg_style) != 0 ||
           strcmp(prev_bg, d->bg_style) != 0 ||
           ctrls_changed;
}

/* Call M.icon(opts); cache the icon file name in d->icon. */
static void refresh_icon(LuaWidgetData *d) {
    d->icon[0] = '\0';
    if (d->broken) return;
    if (lw_call_hook(d, "icon", 0, true, 1, false) != LW_CALL_OK)
        return;
    lua_State *ls = g_host.L;
    if (lua_isstring(ls, -1)) {
        const char *s = lua_tostring(ls, -1);
        if (s && s[0]) snprintf(d->icon, sizeof(d->icon), "%s", s);
    }
    lua_pop(ls, 1); /* result */
}

static int lw_icon_width(LuaWidgetData *d) {
    if (!d->icon[0]) return 0;
    int isz = d->icon_size > 0 ? d->icon_size : 16;
    if (!icon_named(d->icon, isz)) return 0;
    return isz + (d->text[0] ? d->spacing : 0);
}

static void dd_unref_ref(lua_State *ls, int *ref) {
    if (*ref != LUA_NOREF && ls)
        luaL_unref(ls, LUA_REGISTRYINDEX, *ref);
    *ref = LUA_NOREF;
}

/* Release every cached dropdown callback reference (items, sliders, buttons).
 * The item/card vectors are kept (and reused/grown) until widget destroy. */
static void dd_unref_items(LuaWidgetData *d) {
    lua_State *ls = g_host.L;
    for (int i = 0; i < d->dd_nitems; i++) {
        LuaDDItem *it = &d->dd_items[i];
        dd_unref_ref(ls, &it->ref);
        dd_unref_ref(ls, &it->change_ref);
        dd_unref_ref(ls, &it->mute_ref);
        dd_unref_ref(ls, &it->action_ref);
        for (int j = 0; j < it->nbuttons && j < LUA_DD_BTN_MAX; j++)
            dd_unref_ref(ls, &it->buttons[j].ref);
        it->nbuttons = 0;
    }
    d->dd_nitems = 0;
    d->dd_ncards = 0;
}

/* Append one zeroed item to the unified dynamic dropdown vector. */
static LuaDDItem *dd_row_new(LuaWidgetData *d, int card_idx) {
    if (d->dd_nitems >= d->dd_items_cap) {
        int nc = d->dd_items_cap ? d->dd_items_cap * 2 : 16;
        LuaDDItem *ni = realloc(d->dd_items, (size_t)nc * sizeof(*ni));
        if (!ni) return NULL;
        d->dd_items = ni;
        d->dd_items_cap = nc;
    }
    LuaDDItem *it = &d->dd_items[d->dd_nitems++];
    memset(it, 0, sizeof(*it));
    it->card_idx = card_idx;
    it->ref = LUA_NOREF;
    it->change_ref = LUA_NOREF;
    it->mute_ref = LUA_NOREF;
    it->action_ref = LUA_NOREF;
    for (int j = 0; j < LUA_DD_BTN_MAX; j++)
        it->buttons[j].ref = LUA_NOREF;
    return it;
}

static int dd_card_new(LuaWidgetData *d, const char *title) {
    if (d->dd_ncards >= d->dd_cards_cap) {
        int nc = d->dd_cards_cap ? d->dd_cards_cap * 2 : 8;
        LuaDDCard *ncp = realloc(d->dd_cards, (size_t)nc * sizeof(*ncp));
        if (!ncp) return -1;
        d->dd_cards = ncp;
        d->dd_cards_cap = nc;
    }
    int idx = d->dd_ncards++;
    LuaDDCard *c = &d->dd_cards[idx];
    memset(c, 0, sizeof(*c));
    if (title && title[0])
        snprintf(c->title, sizeof(c->title), "%s", title);
    return idx;
}

static void lw_tbl_str(lua_State *ls, int tbl, const char *key,
                       char *dst, size_t n) {
    lua_getfield(ls, tbl, key);
    if (lua_isstring(ls, -1))
        snprintf(dst, n, "%s", lua_tostring(ls, -1));
    lua_pop(ls, 1);
}

static bool lw_tbl_bool(lua_State *ls, int tbl, const char *key, bool dflt) {
    lua_getfield(ls, tbl, key);
    bool v = lua_isnil(ls, -1) ? dflt : lua_toboolean(ls, -1);
    lua_pop(ls, 1);
    return v;
}

static double lw_tbl_num(lua_State *ls, int tbl, const char *key, double dflt) {
    lua_getfield(ls, tbl, key);
    double v = lua_isnumber(ls, -1) ? lua_tonumber(ls, -1) : dflt;
    lua_pop(ls, 1);
    return v;
}

static int lw_tbl_func_ref(lua_State *ls, int tbl, const char *key) {
    lua_getfield(ls, tbl, key);
    if (lua_isfunction(ls, -1))
        return luaL_ref(ls, LUA_REGISTRYINDEX);
    lua_pop(ls, 1);
    return LUA_NOREF;
}

static void lw_parse_dd_item(LuaWidgetData *d, lua_State *ls, int tbl_idx,
                             int card_idx) {
    int t = lua_absindex(ls, tbl_idx);
    char type[32] = "";
    lw_tbl_str(ls, t, "type", type, sizeof(type));

    if (strcmp(type, "card") == 0 || strcmp(type, "group") == 0) {
        char title[LUA_DROPDOWN_LINE] = "";
        lw_tbl_str(ls, t, "title", title, sizeof(title));
        int ci = card_idx;
        bool created = false;
        int before_n = d->dd_nitems;
        if (ci < 0) {
            ci = dd_card_new(d, title);
            if (ci >= 0) created = true;
        }
        lua_getfield(ls, t, "items");
        if (lua_istable(ls, -1)) {
            int sub = lua_absindex(ls, -1);
            int n = (int)lua_rawlen(ls, sub);
            for (int i = 1; i <= n; i++) {
                lua_rawgeti(ls, sub, i);
                if (lua_istable(ls, -1))
                    lw_parse_dd_item(d, ls, -1, ci);
                lua_pop(ls, 1);
            }
        }
        lua_pop(ls, 1);
        if (created && d->dd_nitems == before_n && ci == d->dd_ncards - 1)
            d->dd_ncards--;
        return;
    }

    bool sep = lw_tbl_bool(ls, t, "sep", false);
    if (sep || strcmp(type, "sep") == 0) {
        LuaDDItem *it = dd_row_new(d, card_idx);
        if (!it) return;
        it->kind = LUA_DD_SEP;
        it->sep = true;
        return;
    }

    if (strcmp(type, "header") == 0) {
        LuaDDItem *it = dd_row_new(d, card_idx);
        if (!it) return;
        it->kind = LUA_DD_HEADER;
        lw_tbl_str(ls, t, "label", it->label, sizeof(it->label));
        if (!it->label[0])
            lw_tbl_str(ls, t, "title", it->label, sizeof(it->label));
        return;
    }

    if (strcmp(type, "slider") == 0) {
        LuaDDItem *it = dd_row_new(d, card_idx);
        if (!it) return;
        it->kind = LUA_DD_SLIDER;
        lw_tbl_str(ls, t, "label", it->label, sizeof(it->label));
        lw_tbl_str(ls, t, "icon", it->icon, sizeof(it->icon));
        lw_tbl_str(ls, t, "value_text", it->value_text, sizeof(it->value_text));
        lw_tbl_str(ls, t, "action_label", it->action_label,
                   sizeof(it->action_label));
        it->min_v = lw_tbl_num(ls, t, "min", 0.0);
        it->max_v = lw_tbl_num(ls, t, "max", 100.0);
        if (it->max_v <= it->min_v) it->max_v = it->min_v + 100.0;
        it->value = lw_tbl_num(ls, t, "value", it->min_v);
        if (it->value < it->min_v) it->value = it->min_v;
        if (it->value > it->max_v) it->value = it->max_v;
        lua_getfield(ls, t, "mark");
        if (lua_isnumber(ls, -1)) {
            it->has_mark = true;
            it->mark_v = lua_tonumber(ls, -1);
        }
        lua_pop(ls, 1);
        it->warn_above = lw_tbl_bool(ls, t, "warn_above", false);
        it->muted = lw_tbl_bool(ls, t, "muted", false);
        it->disabled = lw_tbl_bool(ls, t, "disabled", false);
        it->action_active = lw_tbl_bool(ls, t, "action_active", false);
        it->change_ref = lw_tbl_func_ref(ls, t, "on_change");
        it->mute_ref = lw_tbl_func_ref(ls, t, "on_mute");
        it->action_ref = lw_tbl_func_ref(ls, t, "action_callback");
        it->ref = lw_tbl_func_ref(ls, t, "on_commit");
        if (it->ref == LUA_NOREF)
            it->ref = lw_tbl_func_ref(ls, t, "callback");
        if (!it->value_text[0] && it->min_v == 0.0 &&
            (it->max_v == 100.0 || it->max_v == 150.0)) {
            snprintf(it->value_text, sizeof(it->value_text), "%.0f%%",
                     it->value);
        }
        return;
    }

    if (strcmp(type, "image") == 0) {
        LuaDDItem *it = dd_row_new(d, card_idx);
        if (!it) return;
        it->kind = LUA_DD_IMAGE;
        lw_tbl_str(ls, t, "path", it->image_uri, sizeof(it->image_uri));
        if (!it->image_uri[0])
            lw_tbl_str(ls, t, "url", it->image_uri, sizeof(it->image_uri));
        lw_tbl_str(ls, t, "fallback_icon", it->icon, sizeof(it->icon));
        if (!it->icon[0])
            lw_tbl_str(ls, t, "icon", it->icon, sizeof(it->icon));
        lw_tbl_str(ls, t, "title", it->label, sizeof(it->label));
        if (!it->label[0])
            lw_tbl_str(ls, t, "label", it->label, sizeof(it->label));
        lw_tbl_str(ls, t, "subtitle", it->subtitle, sizeof(it->subtitle));
        int sz = (int)lw_tbl_num(ls, t, "size", LUA_DD_IMAGE_DEF);
        if (sz < LUA_DD_IMAGE_MIN) sz = LUA_DD_IMAGE_MIN;
        if (sz > LUA_DD_IMAGE_MAX) sz = LUA_DD_IMAGE_MAX;
        it->image_size = sz;
        it->disabled = lw_tbl_bool(ls, t, "disabled", false);
        it->ref = lw_tbl_func_ref(ls, t, "callback");
        return;
    }

    if (strcmp(type, "action_row") == 0) {
        LuaDDItem *it = dd_row_new(d, card_idx);
        if (!it) return;
        it->kind = LUA_DD_ACTION_ROW;
        lua_getfield(ls, t, "buttons");
        if (lua_istable(ls, -1)) {
            int btbl = lua_absindex(ls, -1);
            int n = (int)lua_rawlen(ls, btbl);
            for (int i = 1; i <= n && it->nbuttons < LUA_DD_BTN_MAX; i++) {
                lua_rawgeti(ls, btbl, i);
                if (lua_istable(ls, -1)) {
                    int bt = lua_absindex(ls, -1);
                    LuaDDButton *btn = &it->buttons[it->nbuttons];
                    memset(btn, 0, sizeof(*btn));
                    btn->ref = LUA_NOREF;
                    lw_tbl_str(ls, bt, "label", btn->label, sizeof(btn->label));
                    lw_tbl_str(ls, bt, "icon", btn->icon, sizeof(btn->icon));
                    btn->active = lw_tbl_bool(ls, bt, "active", false);
                    btn->danger = lw_tbl_bool(ls, bt, "danger", false);
                    btn->disabled = lw_tbl_bool(ls, bt, "disabled", false);
                    btn->ref = lw_tbl_func_ref(ls, bt, "callback");
                    if (btn->label[0] || btn->icon[0])
                        it->nbuttons++;
                    else
                        dd_unref_ref(ls, &btn->ref);
                }
                lua_pop(ls, 1);
            }
        }
        lua_pop(ls, 1);
        return;
    }

    LuaDDItem *it = dd_row_new(d, card_idx);
    if (!it) return;
    it->kind = LUA_DD_ROW;
    lw_tbl_str(ls, t, "label", it->label, sizeof(it->label));
    lw_tbl_str(ls, t, "icon", it->icon, sizeof(it->icon));
    lw_tbl_str(ls, t, "value_text", it->value_text, sizeof(it->value_text));
    it->active = lw_tbl_bool(ls, t, "active", false);
    it->muted = lw_tbl_bool(ls, t, "muted", false);
    it->danger = lw_tbl_bool(ls, t, "danger", false);
    it->disabled = lw_tbl_bool(ls, t, "disabled", false);
    it->ref = lw_tbl_func_ref(ls, t, "callback");
}

/* Call M.dropdown(opts) and cache {width, height, title, lines|items}.
 * Supports legacy plain `lines`, legacy flat `items`, and declarative
 * grouped-card containers (card/group, header, slider, image, action_row). */
static void refresh_dropdown(LuaWidgetData *d) {
    dd_unref_items(d);
    d->has_dd = false;
    d->dd_known = true;
    d->dd_interactive = false;
    d->dd_content_h = 0;
    d->dd_title[0] = '\0';
    d->dd_hover = -1; /* items are rebuilt below; drop any old hover target */
    if (d->broken || d->ref == LUA_NOREF) return;
    if (lw_call_hook(d, "dropdown", 0, true, 1, false) != LW_CALL_OK)
        return; /* keep the widget alive; just no drop-down */
    lua_State *ls = g_host.L;
    if (lua_istable(ls, -1)) {
        int root = lua_absindex(ls, -1);
        int w = (int)lw_tbl_num(ls, root, "width", 0);
        int h = (int)lw_tbl_num(ls, root, "height", 0);
        lw_tbl_str(ls, root, "title", d->dd_title, sizeof(d->dd_title));

        lua_getfield(ls, root, "items");
        if (lua_istable(ls, -1)) {
            int itbl = lua_absindex(ls, -1);
            d->dd_interactive = true;
            int n = (int)lua_rawlen(ls, itbl);
            for (int i = 1; i <= n; i++) {
                lua_rawgeti(ls, itbl, i);
                if (lua_istable(ls, -1))
                    lw_parse_dd_item(d, ls, -1, -1);
                lua_pop(ls, 1);
            }
            lua_pop(ls, 1); /* items field */
        } else {
            lua_pop(ls, 1); /* items field (nil) */
            /* Legacy style: lines = { "text", ... } — stored as static rows. */
            lua_getfield(ls, root, "lines");
            if (lua_istable(ls, -1)) {
                int ltbl = lua_absindex(ls, -1);
                int n = (int)lua_rawlen(ls, ltbl);
                for (int i = 1; i <= n; i++) {
                    lua_rawgeti(ls, ltbl, i);
                    if (lua_isstring(ls, -1)) {
                        LuaDDItem *it = dd_row_new(d, -1);
                        if (it) {
                            it->kind = LUA_DD_ROW;
                            snprintf(it->label, sizeof(it->label), "%s",
                                     lua_tostring(ls, -1));
                        }
                    }
                    lua_pop(ls, 1);
                }
            }
            lua_pop(ls, 1); /* lines field */
        }

        if (w > 0 && d->dd_nitems > 0) {
            d->dd_w = w;
            lw_dd_layout(d);
            if (h <= 0) {
                h = d->dd_content_h;
                if (h < 40) h = 40;
            }
            d->dd_h = h;
            d->has_dd = true;
        }
    }
    lua_pop(ls, 1); /* result */
}

static int lw_dd_item_height(const LuaDDItem *it) {
    switch (it->kind) {
    case LUA_DD_SEP:
        return LUA_DD_SEP_H;
    case LUA_DD_HEADER:
        return LUA_DD_HEADER_H;
    case LUA_DD_SLIDER:
        return it->label[0] ? LUA_DD_SLIDER_H : LUA_DD_SLIDER_SM_H;
    case LUA_DD_IMAGE: {
        int sz = it->image_size;
        if (sz < LUA_DD_IMAGE_MIN) sz = LUA_DD_IMAGE_DEF;
        if (sz > LUA_DD_IMAGE_MAX) sz = LUA_DD_IMAGE_MAX;
        return sz + 8;
    }
    case LUA_DD_ACTION_ROW:
        return LUA_DD_ACTION_H;
    case LUA_DD_ROW:
    default:
        return LUA_DD_ITEM_H;
    }
}

static void lw_dd_item_rect(const LuaWidgetData *d, const LuaDDItem *it,
                            int *ix, int *iw) {
    if (it->card_idx >= 0 && it->card_idx < d->dd_ncards) {
        const LuaDDCard *c = &d->dd_cards[it->card_idx];
        *ix = c->x + DD_CARD_PAD;
        *iw = c->w - DD_CARD_PAD * 2;
    } else if (d->dd_ncards == 0) {
        *ix = DD_PAD + DD_CARD_PAD;
        *iw = d->dd_w - (DD_PAD + DD_CARD_PAD) * 2;
    } else {
        *ix = DD_PAD;
        *iw = d->dd_w - DD_PAD * 2;
    }
    if (*iw < 0) *iw = 0;
}

static int lw_dd_measure_text(PangoLayout *layout, const char *txt) {
    if (!txt || !txt[0]) return 0;
    if (!layout) return (int)strlen(txt) * 7;
    pango_layout_set_width(layout, -1);
    pango_layout_set_text(layout, txt, -1);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    return pw;
}

static void lw_dd_layout_item(LuaDDItem *it, PangoLayout *layout,
                              int ix, int iy, int iw) {
    it->ry = iy;
    it->rh = lw_dd_item_height(it);
    it->track_x = it->track_y = it->track_w = it->track_h = 0;
    it->mute_x = it->mute_y = it->mute_w = it->mute_h = 0;
    it->act_x = it->act_y = it->act_w = it->act_h = 0;
    for (int b = 0; b < LUA_DD_BTN_MAX; b++) {
        it->buttons[b].rx = it->buttons[b].ry = 0;
        it->buttons[b].rw = it->buttons[b].rh = 0;
    }

    if (it->kind == LUA_DD_SLIDER) {
        int cx = ix;
        int right_end = ix + iw;
        int ctrl_y = it->label[0] ? (iy + 20) : iy;
        int ctrl_h = it->label[0] ? 26 : 28;
        if (it->mute_ref != LUA_NOREF) {
            int mw = 24, mh = 22;
            it->mute_x = cx;
            it->mute_y = ctrl_y + (ctrl_h - mh) / 2;
            it->mute_w = mw;
            it->mute_h = mh;
            cx += mw + 6;
        } else if (it->icon[0] && icon_named(it->icon, 16)) {
            cx += 16 + 6;
        }
        if (it->action_label[0] || it->action_ref != LUA_NOREF) {
            int tw = lw_dd_measure_text(layout,
                                        it->action_label[0] ? it->action_label
                                                            : "...");
            int aw = tw + 16;
            if (aw < 32) aw = 32;
            if (aw > 96) aw = 96;
            int ah = 22;
            it->act_w = aw;
            it->act_h = ah;
            it->act_x = right_end - aw;
            it->act_y = ctrl_y + (ctrl_h - ah) / 2;
            right_end = it->act_x - 8;
        } else if (!it->label[0] && it->value_text[0]) {
            right_end -= 42;
        }
        int tx = cx + 6;
        int tw = (right_end - cx) - 12;
        if (tw >= 16) {
            it->track_x = tx;
            it->track_y = ctrl_y;
            it->track_w = tw;
            it->track_h = ctrl_h;
        }
    } else if (it->kind == LUA_DD_ACTION_ROW && it->nbuttons > 0) {
        int nb = it->nbuttons;
        int gap = 6;
        int total_gap = gap * (nb - 1);
        int bh = it->rh - 6;
        int by = iy + 3;
        int avail = iw - total_gap;
        if (avail < 0) avail = 0;
        int bw = avail / nb;
        int rem = avail - bw * nb;
        int bx = ix;
        for (int b = 0; b < nb; b++) {
            int w_b = bw + (b < rem ? 1 : 0);
            it->buttons[b].rx = bx;
            it->buttons[b].ry = by;
            it->buttons[b].rw = w_b > 0 ? w_b : 0;
            it->buttons[b].rh = bh;
            bx += w_b + gap;
        }
    }
}

/* Single source of truth for dropdown card/row/control coordinates in content
 * space (before scroll offset) and total d->dd_content_h. */
static void lw_dd_layout(LuaWidgetData *d) {
    if (!d || d->dd_w <= 0) {
        if (d) d->dd_content_h = 0;
        return;
    }
    if (!d->dd_interactive) {
        int h = d->dd_nitems * 22 + 12;
        if (h < 40) h = 40;
        d->dd_content_h = h;
        return;
    }
    PangoLayout *layout = d->bar ? bar_dd_layout(d->bar) : NULL;
    if (layout && d->bar)
        pango_layout_set_font_description(layout, bar_font(d->bar));

    int y = DD_PAD;
    if (d->dd_title[0])
        y = DD_PAD - 4 + LUA_DD_TITLE_H;

    bool ended_with_gap = false;
    if (d->dd_ncards == 0 && d->dd_nitems > 0) {
        /* Wrap flat legacy `items` inside an implicit card box. */
        int ix = DD_PAD + DD_CARD_PAD;
        int iw = d->dd_w - (DD_PAD + DD_CARD_PAD) * 2;
        if (iw < 0) iw = 0;
        y += DD_CARD_PAD_Y;
        for (int i = 0; i < d->dd_nitems; i++) {
            lw_dd_layout_item(&d->dd_items[i], layout, ix, y, iw);
            y += d->dd_items[i].rh;
        }
        y += DD_CARD_PAD_Y + DD_CARD_GAP;
        ended_with_gap = true;
    } else {
        int i = 0;
        while (i < d->dd_nitems) {
            int ci = d->dd_items[i].card_idx;
            if (ci >= 0 && ci < d->dd_ncards) {
                LuaDDCard *c = &d->dd_cards[ci];
                c->x = DD_PAD;
                c->y = y;
                c->w = d->dd_w - DD_PAD * 2;
                if (c->w < 1) c->w = 1;
                int cy = y + DD_CARD_PAD_Y;
                if (c->title[0]) cy += DD_CARD_HEADER_H;
                int ix = c->x + DD_CARD_PAD;
                int iw = c->w - DD_CARD_PAD * 2;
                if (iw < 0) iw = 0;
                while (i < d->dd_nitems && d->dd_items[i].card_idx == ci) {
                    lw_dd_layout_item(&d->dd_items[i], layout, ix, cy, iw);
                    cy += d->dd_items[i].rh;
                    i++;
                }
                cy += DD_CARD_PAD_Y;
                c->h = cy - c->y;
                y = cy + DD_CARD_GAP;
                ended_with_gap = true;
            } else {
                int ix = DD_PAD;
                int iw = d->dd_w - DD_PAD * 2;
                if (iw < 0) iw = 0;
                lw_dd_layout_item(&d->dd_items[i], layout, ix, y, iw);
                y += d->dd_items[i].rh + 2;
                ended_with_gap = false;
                i++;
            }
        }
    }
    if (ended_with_gap) y -= DD_CARD_GAP;
    y += DD_PAD;
    if (y < 40) y = 40;
    d->dd_content_h = y;
}

static int lw_ctrl_width(LuaWidgetData *d, PangoLayout *layout,
                         const LuaBarControl *c) {
    int isz = d->icon_size > 0 ? d->icon_size : 16;
    if (c->icon[0] && icon_named(c->icon, isz))
        return isz + LUA_BAR_CTRL_PAD * 2;
    if (c->label[0]) {
        pango_layout_set_width(layout, -1);
        pango_layout_set_text(layout, c->label, -1);
        int pw = 0, ph = 0;
        pango_layout_get_pixel_size(layout, &pw, &ph);
        return pw + LUA_BAR_CTRL_PAD * 2;
    }
    return 0;
}

/* Compute exact widget-local x0/w for inline bar controls plus main icon+text
 * region. Returns the total measured width. */
static int lw_layout_bar(LuaWidgetData *d, PangoLayout *layout,
                         const char *txt, int avail_w,
                         int *out_main_x, int *out_main_w) {
    int iw = lw_icon_width(d);
    pango_layout_set_width(layout, -1);
    pango_layout_set_text(layout, txt, -1);
    int pw = 0, ph2 = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph2);

    int cw[LUA_BAR_CTRL_MAX] = {0};
    int nleft = 0, nright = 0;
    int left_group = 0, right_group = 0;
    int nc = d->ncontrols;
    if (nc > LUA_BAR_CTRL_MAX) nc = LUA_BAR_CTRL_MAX;
    for (int i = 0; i < nc; i++) {
        cw[i] = lw_ctrl_width(d, layout, &d->controls[i]);
        if (cw[i] <= 0) {
            d->controls[i].x0 = 0;
            d->controls[i].w = 0;
            continue;
        }
        if (d->controls[i].left) {
            if (nleft > 0) left_group += LUA_BAR_CTRL_GAP;
            left_group += cw[i];
            nleft++;
        } else {
            if (nright > 0) right_group += LUA_BAR_CTRL_GAP;
            right_group += cw[i];
            nright++;
        }
    }

    int main_content = iw + pw;
    int left_total = left_group +
                     ((nleft > 0 && main_content > 0) ? LUA_BAR_CTRL_GAP : 0);
    int right_total =
        right_group +
        ((nright > 0 && (main_content > 0 || nleft > 0)) ? LUA_BAR_CTRL_GAP
                                                         : 0);
    int total = d->padding * 2 + left_total + main_content + right_total;

    int lx = d->padding;
    int rx = (avail_w > 0 ? avail_w : total) - d->padding - right_group;
    for (int i = 0; i < nc; i++) {
        if (cw[i] <= 0) continue;
        if (d->controls[i].left) {
            d->controls[i].x0 = lx;
            d->controls[i].w = cw[i];
            lx += cw[i] + LUA_BAR_CTRL_GAP;
        } else {
            d->controls[i].x0 = rx;
            d->controls[i].w = cw[i];
            rx += cw[i] + LUA_BAR_CTRL_GAP;
        }
    }
    int mw = (avail_w > 0 ? avail_w : total) - d->padding * 2 -
             left_total - right_total;
    if (mw < 0) mw = 0;
    if (out_main_x) *out_main_x = d->padding + left_total;
    if (out_main_w) *out_main_w = mw;
    return total;
}

static int lw_measure_op(struct Widget *w, int h) {
    (void)h;
    LuaWidgetData *d = w->data;
    if (!d->text[0] && !d->broken) refresh_text(d);
    if (w->upright) {
        for (int i = 0; i < d->ncontrols; i++) {
            d->controls[i].x0 = 0;
            d->controls[i].w = 0;
        }
        return bar_upright_row_height(bar_bcfg(w->bar));
    }
    char ph[64];
    const char *txt = d->text;
    if (!txt[0] && d->broken) {
        snprintf(ph, sizeof(ph), "!%.56s", d->name);
        txt = ph;
    }
    PangoLayout *layout = bar_layout(w->bar);
    pango_layout_set_font_description(layout, bar_font(w->bar));
    return lw_layout_bar(d, layout, txt, 0, NULL, NULL);
}

static void lw_draw(struct Widget *w, cairo_t *cr, int x, int y, int h) {
    LuaWidgetData *d = w->data;
    if (!d->text[0] && !d->broken) refresh_text(d);
    char ph[64];
    const char *txt = d->text;
    if (!txt[0] && d->broken) {
        snprintf(ph, sizeof(ph), "!%.56s", d->name);
        txt = ph;
    }
    const char *fg = d->fg_style[0] ? d->fg_style : d->fg;
    const char *bg = d->bg_style[0] ? d->bg_style : d->bg;
    if (bg[0]) {
        double r, g, b, a;
        if (parse_color_bg(bg, widget_eff_bg_opacity(w), &r, &g, &b, &a) &&
            a > 0.0) {
            double bx = x + d->bg_margin_x;
            double by = y + d->bg_margin_y;
            double bw = w->width - 2.0 * d->bg_margin_x;
            double bh = h - 2.0 * d->bg_margin_y;
            if (bw > 0 && bh > 0) {
                cairo_set_source_rgba(cr, r, g, b, a);
                draw_rounded_rect(cr, bx, by, bw, bh, d->bg_radius);
                cairo_fill(cr);
            }
        }
    }
    PangoLayout *layout = bar_layout(w->bar);
    pango_layout_set_font_description(layout, bar_font(w->bar));
    int iw = lw_icon_width(d);
    int isz = d->icon_size > 0 ? d->icon_size : 16;

    if (w->upright) {
        for (int i = 0; i < d->ncontrols; i++) {
            d->controls[i].x0 = 0;
            d->controls[i].w = 0;
        }
        int tx = x + d->padding;
        if (iw > 0) {
            icon_draw(cr, d->icon, isz, tx, y + (h - isz) / 2, fg);
            tx += iw;
        }
        draw_text(cr, layout, txt, tx, y, w->width - d->padding * 2 - iw, h,
                  fg, false);
        return;
    }

    int main_x = 0, main_w = 0;
    lw_layout_bar(d, layout, txt, w->width, &main_x, &main_w);

    for (int i = 0; i < d->ncontrols; i++) {
        const LuaBarControl *c = &d->controls[i];
        if (c->w <= 0) continue;
        if (c->icon[0] && icon_named(c->icon, isz)) {
            icon_draw(cr, c->icon, isz, x + c->x0 + (c->w - isz) / 2,
                      y + (h - isz) / 2, fg);
        } else if (c->label[0]) {
            draw_text(cr, layout, c->label, x + c->x0, y, c->w, h, fg, true);
        }
    }

    int tx = x + main_x;
    if (iw > 0) {
        icon_draw(cr, d->icon, isz, tx, y + (h - isz) / 2, fg);
        tx += iw;
    }
    int txt_w = main_w - iw;
    if (txt_w > 0)
        draw_text(cr, layout, txt, tx, y, txt_w, h, fg, false);
}

static bool lw_invoke_ref(LuaWidgetData *d, int ref, const char *what,
                          bool fail_on_err) {
    lua_State *ls = g_host.L;
    if (!ls || ref == LUA_NOREF) return false;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, ref);
    if (!lua_isfunction(ls, -1)) {
        lua_pop(ls, 1);
        return false;
    }
    push_opts(ls, d);
    if (lua_pcall(ls, 1, 0, 0) != LUA_OK) {
        const char *err = lua_tostring(ls, -1);
        if (fail_on_err) lw_fail(d, what, err);
        else             lw_log(d, what, err);
        lua_pop(ls, 1);
        return false;
    }
    return true;
}

static bool lw_invoke_slider_ref(LuaWidgetData *d, int ref, double val,
                                 const char *what, bool fail_on_err) {
    lua_State *ls = g_host.L;
    if (!ls || ref == LUA_NOREF) return false;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, ref);
    if (!lua_isfunction(ls, -1)) {
        lua_pop(ls, 1);
        return false;
    }
    lua_pushnumber(ls, val);
    push_opts(ls, d);
    if (lua_pcall(ls, 2, 0, 0) != LUA_OK) {
        const char *err = lua_tostring(ls, -1);
        if (fail_on_err) lw_fail(d, what, err);
        else             lw_log(d, what, err);
        lua_pop(ls, 1);
        return false;
    }
    return true;
}

static bool lw_click(struct Widget *w, uint32_t button, int x, int y) {
    LuaWidgetData *d = w->data;
    if (d->broken || d->ref == LUA_NOREF || !g_host.L) return false;
    if (button == 0x110u && !w->upright) {
        for (int i = 0; i < d->ncontrols; i++) {
            const LuaBarControl *c = &d->controls[i];
            if (c->w > 0 && c->ref != LUA_NOREF &&
                x >= c->x0 && x < c->x0 + c->w) {
                int cb_ref = c->ref;
                lw_invoke_ref(d, cb_ref, "bar control callback", true);
                if (!d->broken) refresh_text(d);
                if (w->bar) bar_redraw(w->bar);
                return true;
            }
        }
    }
    lua_State *ls = g_host.L;
    lua_pushinteger(ls, (lua_Integer)button);
    lua_pushinteger(ls, x);
    lua_pushinteger(ls, y);
    LwCallStatus st = lw_call_hook(d, "click", 3, true, 1, true);
    if (st == LW_CALL_ERR) return false;
    if (st == LW_CALL_OK) {
        bool handled = lua_toboolean(ls, -1);
        lua_pop(ls, 1); /* result */
        if (handled) {
            refresh_text(d);
            if (w->bar) bar_redraw(w->bar);
            return true;
        }
    }
    /* No click handler (or it declined): toggle the drop-down. */
    if (w->bar && bar_dropdown_is_open(w->bar) &&
        bar_dropdown_owner(w->bar) == w) {
        bar_dropdown_close(w->bar);
        return true;
    }
    d->dd_tick_ms = lw_has_hook(d, "dropdown_tick") ? 1000 : 0;
    refresh_dropdown(d);
    if (d->has_dd) {
        d->dd_open_fresh = true;
        if (w->bar) {
            bar_dropdown_toggle(w->bar, w);
            d->dd_open_fresh = false;
            if (d->dd_tick_ms > 0 && bar_dropdown_is_open(w->bar) &&
                bar_dropdown_owner(w->bar) == w) {
                bar_dropdown_set_next_tick(w->bar,
                                           render_now_ms() + d->dd_tick_ms);
            }
        }
        return true;
    }
    return false;
}

static void lw_scroll(struct Widget *w, int axis, int delta) {
    (void)axis;
    LuaWidgetData *d = w->data;
    if (d->broken || d->ref == LUA_NOREF || !g_host.L) return;
    lua_pushinteger(g_host.L, delta);
    if (lw_call_hook(d, "scroll", 1, true, 0, true) == LW_CALL_OK) {
        refresh_text(d);
        if (w->bar) bar_redraw(w->bar);
    }
}

static void lw_tick(struct Widget *w, long long now_ms) {
    LuaWidgetData *d = w->data;
    if (d->broken) {
        if (now_ms < d->retry_at) {
            w->next_tick = d->retry_at;
            return;
        }
        lw_retry(d, w, now_ms);
        return;
    }
    if (refresh_text(d) && w->bar) bar_redraw(w->bar);
    w->next_tick = d->broken ? d->retry_at : (d->tick_ms > 0 ? now_ms + d->tick_ms : 0);
}

static int lw_dd_view_h(const LuaWidgetData *d) {
    if (d->bar && d->widget && bar_dropdown_is_open(d->bar) &&
        bar_dropdown_owner(d->bar) == d->widget) {
        int bh = bar_dropdown_height(d->bar);
        if (bh > 0) return bh;
    }
    return d->dd_h;
}

static void lw_dd_clamp_scroll(LuaWidgetData *d, int view_h) {
    int max_scroll = d->dd_content_h - view_h;
    if (max_scroll < 0) max_scroll = 0;
    if (d->dd_scroll_y < 0) d->dd_scroll_y = 0;
    if (d->dd_scroll_y > max_scroll) d->dd_scroll_y = max_scroll;
}

static void lw_refresh_open_dropdown_impl(LuaWidgetData *d, bool rearm_tick) {
    if (!d || d->broken || !d->bar || !d->widget) return;
    if (!bar_dropdown_is_open(d->bar) ||
        bar_dropdown_owner(d->bar) != d->widget)
        return;
    if (d->dd_drag_item >= 0) return;

    int saved_scroll = d->dd_scroll_y;
    int prev_w = bar_dropdown_width(d->bar);
    int prev_h = bar_dropdown_height(d->bar);
    refresh_dropdown(d);
    if (!d->has_dd) {
        bar_dropdown_close(d->bar);
        return;
    }
    d->dd_scroll_y = saved_scroll;
    int max_h = bar_dropdown_max_height(d->bar);
    int want_h = d->dd_h > max_h ? max_h : d->dd_h;
    lw_dd_clamp_scroll(d, want_h);
    if (d->dd_w != prev_w || want_h != prev_h)
        bar_dropdown_resize(d->bar, d->dd_w, d->dd_h);
    else
        bar_dropdown_redraw(d->bar);

    if (rearm_tick && d->dd_tick_ms <= 0 && lw_has_hook(d, "dropdown_tick"))
        d->dd_tick_ms = 1000;
    if (d->dd_tick_ms > 0)
        bar_dropdown_set_next_tick(d->bar, render_now_ms() + d->dd_tick_ms);
}

void lw_refresh_open_dropdown(LuaWidgetData *d) {
    lw_refresh_open_dropdown_impl(d, true);
}

static void lw_art_ready(void *ud) {
    LuaWidgetData *d = ud;
    if (!d || d->broken) return;
    if (d->bar && d->widget && bar_dropdown_is_open(d->bar) &&
        bar_dropdown_owner(d->bar) == d->widget) {
        bar_dropdown_redraw(d->bar);
    }
}

static void lw_dd_size(struct Widget *w, int *width, int *height) {
    LuaWidgetData *d = w->data;
    if (d->dd_open_fresh) {
        d->dd_open_fresh = false;
    } else {
        d->dd_tick_ms = lw_has_hook(d, "dropdown_tick") ? 1000 : 0;
        refresh_dropdown(d);
    }
    *width = d->has_dd ? d->dd_w : 0;
    *height = d->has_dd ? d->dd_h : 0;
}

/* Hit-target encoding: (item_idx << 4) | subctrl, or -1 for none.
 * subctrl: 0 = main row/image, 1 = slider mute, 2 = slider action,
 *          3 = slider track, 4+b = action_row button b. */
static int lw_dd_hit(const LuaWidgetData *d, int x, int y) {
    if (!d->has_dd || !d->dd_interactive) return -1;
    int view_h = lw_dd_view_h(d);
    if (x < 0 || x >= d->dd_w || y < 0 || y >= view_h) return -1;
    int cy = y + d->dd_scroll_y;
    for (int i = 0; i < d->dd_nitems; i++) {
        const LuaDDItem *it = &d->dd_items[i];
        if (cy < it->ry || cy >= it->ry + it->rh) continue;
        switch (it->kind) {
        case LUA_DD_ROW: {
            if (it->disabled || it->ref == LUA_NOREF) return -1;
            int ix = 0, iw = 0;
            lw_dd_item_rect(d, it, &ix, &iw);
            if (x >= ix - 4 && x < ix + iw + 4) return (i << 4) | 0;
            return -1;
        }
        case LUA_DD_IMAGE: {
            if (it->disabled || it->ref == LUA_NOREF) return -1;
            int ix = 0, iw = 0;
            lw_dd_item_rect(d, it, &ix, &iw);
            if (x >= ix && x < ix + iw) return (i << 4) | 0;
            return -1;
        }
        case LUA_DD_SLIDER:
            if (it->disabled) return -1;
            if (it->mute_w > 0 && it->mute_ref != LUA_NOREF &&
                x >= it->mute_x && x < it->mute_x + it->mute_w &&
                cy >= it->mute_y && cy < it->mute_y + it->mute_h)
                return (i << 4) | 1;
            if (it->act_w > 0 && it->action_ref != LUA_NOREF &&
                x >= it->act_x && x < it->act_x + it->act_w &&
                cy >= it->act_y && cy < it->act_y + it->act_h)
                return (i << 4) | 2;
            if (it->track_w > 0 &&
                x >= it->track_x - 6 && x < it->track_x + it->track_w + 6 &&
                cy >= it->track_y && cy < it->track_y + it->track_h)
                return (i << 4) | 3;
            return -1;
        case LUA_DD_ACTION_ROW:
            for (int b = 0; b < it->nbuttons && b < LUA_DD_BTN_MAX; b++) {
                const LuaDDButton *btn = &it->buttons[b];
                if (!btn->disabled && btn->ref != LUA_NOREF &&
                    x >= btn->rx && x < btn->rx + btn->rw &&
                    cy >= btn->ry && cy < btn->ry + btn->rh)
                    return (i << 4) | (4 + b);
            }
            return -1;
        case LUA_DD_SEP:
        case LUA_DD_HEADER:
        default:
            return -1;
        }
    }
    return -1;
}

static double lw_slider_val_at(const LuaDDItem *it, int x) {
    if (it->track_w <= 0 || it->max_v <= it->min_v) return it->value;
    double t = (double)(x - it->track_x) / (double)it->track_w;
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    return it->min_v + t * (it->max_v - it->min_v);
}

static int lw_dd_hover_id(struct Widget *w, int x, int y) {
    LuaWidgetData *d = w->data;
    if (d->dd_drag_item >= 0) return -2;
    return lw_dd_hit(d, x, y);
}

static void lw_dd_motion(Widget *w, int x, int y) {
    LuaWidgetData *d = w->data;
    if (d->dd_drag_item >= 0) {
        if (d->dd_drag_item < d->dd_nitems &&
            d->dd_items[d->dd_drag_item].kind == LUA_DD_SLIDER) {
            LuaDDItem *it = &d->dd_items[d->dd_drag_item];
            double val = lw_slider_val_at(it, x);
            d->dd_drag_val = val;
            it->value = val;
            long long now = render_now_ms();
            if (it->change_ref != LUA_NOREF &&
                now - d->dd_drag_last_ms >= LUA_DD_DRAG_THROTTLE_MS) {
                d->dd_drag_last_ms = now;
                int cref = it->change_ref;
                lw_invoke_slider_ref(d, cref, val, "slider on_change", false);
            }
        }
        return;
    }
    d->dd_hover = (x < 0 || y < 0) ? -1 : lw_dd_hit(d, x, y);
}

static void lw_dd_scroll(struct Widget *w, int axis, int delta) {
    LuaWidgetData *d = w->data;
    if (axis != 0 || !d || !d->has_dd || delta == 0) return;
    int view_h = lw_dd_view_h(d);
    if (d->dd_content_h <= view_h) {
        d->dd_scroll_y = 0;
        return;
    }
    d->dd_scroll_y += -(delta * 2);
    lw_dd_clamp_scroll(d, view_h);
}

static bool lw_dd_busy(struct Widget *w) {
    LuaWidgetData *d = w->data;
    return d && d->dd_drag_item >= 0;
}

static void lw_dd_tick(struct Widget *w, long long now_ms) {
    LuaWidgetData *d = w->data;
    if (!d || d->broken || !w->bar) return;
    if (!bar_dropdown_is_open(w->bar) || bar_dropdown_owner(w->bar) != w)
        return;
    if (d->dd_tick_ms <= 0) return;
    if (d->dd_drag_item >= 0) {
        bar_dropdown_set_next_tick(w->bar, now_ms + d->dd_tick_ms);
        return;
    }
    LwCallStatus st = lw_call_hook(d, "dropdown_tick", 0, true, 1, false);
    if (st == LW_CALL_MISSING) {
        d->dd_tick_ms = 0;
        return;
    }
    if (st != LW_CALL_OK) {
        d->dd_tick_ms = 1000;
        bar_dropdown_set_next_tick(w->bar, now_ms + 1000);
        return;
    }
    lua_State *ls = g_host.L;
    long long next_ms = 1000;
    if (lua_isnumber(ls, -1)) {
        long long ret = (long long)lua_tointeger(ls, -1);
        if (ret <= 0) {
            next_ms = 0;
        } else {
            if (ret < 50) ret = 50;
            if (ret > 60000) ret = 60000;
            next_ms = ret;
        }
    } else if (lua_isboolean(ls, -1) && !lua_toboolean(ls, -1)) {
        next_ms = 0;
    }
    lua_pop(ls, 1);

    d->dd_tick_ms = next_ms;
    if (!d->broken && bar_dropdown_is_open(w->bar) &&
        bar_dropdown_owner(w->bar) == w && d->dd_drag_item < 0) {
        lw_refresh_open_dropdown_impl(d, false);
    }
    if (d->dd_tick_ms > 0 && bar_dropdown_is_open(w->bar) &&
        bar_dropdown_owner(w->bar) == w) {
        bar_dropdown_set_next_tick(w->bar, now_ms + d->dd_tick_ms);
    }
}

static void lw_dd_close(Widget *w) {
    LuaWidgetData *d = w->data;
    if (!d) return;
    d->dd_hover = -1;
    d->dd_drag_item = -1;
    d->dd_scroll_y = 0;
    d->dd_open_fresh = false;
}

static void lw_dd_draw(struct Widget *w, cairo_t *cr, int width, int height) {
    LuaWidgetData *d = w->data;
    if (!d->has_dd) return;
    dd_draw_popup_bg(cr, width, height, bar_dd_bg_opacity(w->bar, w));
    lw_dd_clamp_scroll(d, height);

    PangoLayout *layout = bar_dd_layout(w->bar);
    pango_layout_set_font_description(layout, bar_font(w->bar));

    cairo_save(cr);
    draw_rounded_rect(cr, 1, 1, width - 2, height - 2, DD_POPUP_RADIUS - 1);
    cairo_clip(cr);
    cairo_translate(cr, 0, -d->dd_scroll_y);

    if (!d->dd_interactive) {
        /* Legacy style: plain non-clickable rows. */
        int n = d->dd_nitems > 0 ? d->dd_nitems : 1;
        int line_h = (d->dd_content_h > height) ? 22 : (height / n);
        int y0 = (d->dd_content_h > height) ? 6 : 0;
        for (int i = 0; i < d->dd_nitems; i++)
            draw_text(cr, layout, d->dd_items[i].label, 10, y0 + i * line_h,
                      width - 20, line_h, "@dd_text", false);
        cairo_restore(cr);
        if (d->dd_content_h > height)
            dd_draw_scrollbar(cr, width - 5.5, DD_PAD, height - DD_PAD * 2,
                              d->dd_scroll_y, d->dd_content_h, height);
        return;
    }

    if (d->dd_title[0]) {
        draw_text(cr, layout, d->dd_title, DD_PAD + 2, DD_PAD - 4,
                  width - DD_PAD * 2 - 4, LUA_DD_TITLE_H,
                  d->dd_ncards > 0 ? "@dd_header" : "@accent", false);
    }

    if (d->dd_ncards > 0) {
        for (int i = 0; i < d->dd_ncards; i++) {
            const LuaDDCard *c = &d->dd_cards[i];
            dd_draw_card(cr, c->x, c->y, c->w, c->h);
            if (c->title[0])
                dd_draw_card_title(cr, layout, c->title,
                                   c->x + DD_CARD_PAD, c->y + DD_CARD_PAD_Y,
                                   c->w - DD_CARD_PAD * 2);
        }
    } else if (d->dd_nitems > 0) {
        int top = d->dd_items[0].ry - DD_CARD_PAD_Y;
        const LuaDDItem *last = &d->dd_items[d->dd_nitems - 1];
        int bot = last->ry + last->rh + DD_CARD_PAD_Y;
        dd_draw_card(cr, DD_PAD, top, width - DD_PAD * 2, bot - top);
    }

    for (int i = 0; i < d->dd_nitems; i++) {
        const LuaDDItem *it = &d->dd_items[i];
        int ix = 0, iw = 0;
        lw_dd_item_rect(d, it, &ix, &iw);

        switch (it->kind) {
        case LUA_DD_SEP:
            dd_draw_sep(cr, ix, it->ry + it->rh * 0.5, iw);
            break;

        case LUA_DD_HEADER:
            draw_text(cr, layout, it->label, ix, it->ry, iw, it->rh,
                      "@dd_header", false);
            break;

        case LUA_DD_ROW: {
            bool hov = (!it->disabled && it->ref != LUA_NOREF &&
                        d->dd_hover == ((i << 4) | 0));
            if (hov) {
                dd_draw_hover_rect(cr, ix - 4, it->ry + 1, iw + 8, it->rh - 2,
                                   6.0);
            } else if (it->danger && it->active) {
                double r, g, b, a;
                if (parse_color("@danger_bg", &r, &g, &b, &a) && a > 0.0) {
                    cairo_set_source_rgba(cr, r, g, b, a);
                    draw_rounded_rect(cr, ix - 4, it->ry + 1, iw + 8,
                                      it->rh - 2, 6.0);
                    cairo_fill(cr);
                }
            }
            const char *fg = it->danger ? "@danger"
                           : it->active ? "@accent"
                           : (it->disabled || it->muted) ? "@dd_text_dim"
                                                         : "@dd_text";
            int vw = 0;
            if (it->value_text[0]) {
                vw = lw_dd_measure_text(layout, it->value_text);
                if (vw > iw / 2) vw = iw / 2;
            }
            int tx = ix;
            int tw = iw - (vw > 0 ? vw + 8 : 0);
            if (it->icon[0] && icon_named(it->icon, 16)) {
                int isz = 16;
                icon_draw(cr, it->icon, isz, ix,
                          it->ry + (it->rh - isz) / 2, fg);
                tx += isz + 8;
                tw -= isz + 8;
            }
            if (tw > 0)
                draw_text(cr, layout, it->label, tx, it->ry, tw, it->rh,
                          fg, false);
            if (vw > 0)
                draw_text(cr, layout, it->value_text, ix + iw - vw, it->ry,
                          vw, it->rh, "@dd_text_dim", false);
            break;
        }

        case LUA_DD_SLIDER: {
            bool dragging = (d->dd_drag_item == i);
            double val = dragging ? d->dd_drag_val : it->value;
            double mark = it->has_mark ? it->mark_v : it->max_v;
            char vtxt[64];
            size_t vlen = strlen(it->value_text);
            if (dragging &&
                ((vlen > 0 && it->value_text[vlen - 1] == '%') ||
                 (vlen == 0 && it->min_v == 0.0 &&
                  (it->max_v == 100.0 || it->max_v == 150.0)))) {
                snprintf(vtxt, sizeof(vtxt), "%.0f%%", val);
            } else {
                snprintf(vtxt, sizeof(vtxt), "%s", it->value_text);
            }
            const char *vcol = (it->warn_above && it->has_mark &&
                                val > it->mark_v)
                                   ? "@warn"
                                   : "@dd_text_dim";
            if (it->label[0]) {
                int vw = vtxt[0] ? lw_dd_measure_text(layout, vtxt) : 0;
                if (vw > iw / 2) vw = iw / 2;
                int lw = iw - (vw > 0 ? vw + 6 : 0);
                if (lw > 0)
                    draw_text(cr, layout, it->label, ix, it->ry + 2, lw, 18,
                              it->disabled ? "@dd_text_dim" : "@dd_text",
                              false);
                if (vw > 0)
                    draw_text(cr, layout, vtxt, ix + iw - vw, it->ry + 2,
                              vw, 18, vcol, false);
            }
            if (it->mute_w > 0) {
                bool mhov = (!it->disabled && d->dd_hover == ((i << 4) | 1));
                int isz = 14;
                bool has_ico = it->icon[0] && icon_named(it->icon, isz);
                dd_draw_button(cr, layout, it->mute_x, it->mute_y,
                               it->mute_w, it->mute_h,
                               has_ico ? NULL : (it->muted ? "X" : "M"),
                               false, it->muted, mhov);
                if (has_ico) {
                    icon_draw(cr, it->icon, isz,
                              it->mute_x + (it->mute_w - isz) / 2,
                              it->mute_y + (it->mute_h - isz) / 2,
                              it->muted ? "@danger" : "@dd_text");
                }
            } else if (it->icon[0] && icon_named(it->icon, 16)) {
                int ctrl_y = it->label[0] ? (it->ry + 20) : it->ry;
                int ctrl_h = it->label[0] ? 26 : 28;
                icon_draw(cr, it->icon, 16, ix,
                          ctrl_y + (ctrl_h - 16) / 2,
                          it->muted ? "@dd_text_dim" : "@dd_text");
            }
            if (it->track_w > 0) {
                bool shov = (!it->disabled && d->dd_hover == ((i << 4) | 3));
                if (it->disabled) cairo_push_group(cr);
                dd_draw_slider(cr, it->track_x, it->track_y,
                               it->track_w, it->track_h,
                               val, it->min_v, it->max_v, mark,
                               it->warn_above, shov, dragging);
                if (it->disabled) {
                    cairo_pop_group_to_source(cr);
                    cairo_paint_with_alpha(cr, 0.45);
                }
            }
            if (it->act_w > 0) {
                bool ahov = (!it->disabled && d->dd_hover == ((i << 4) | 2));
                dd_draw_button(cr, layout, it->act_x, it->act_y,
                               it->act_w, it->act_h,
                               it->action_label[0] ? it->action_label : "...",
                               it->action_active, false, ahov);
            } else if (!it->label[0] && vtxt[0]) {
                draw_text(cr, layout, vtxt, ix + iw - 40, it->ry, 40, it->rh,
                          vcol, false);
            }
            break;
        }

        case LUA_DD_IMAGE: {
            int sz = it->image_size;
            if (sz < LUA_DD_IMAGE_MIN) sz = LUA_DD_IMAGE_DEF;
            if (sz > LUA_DD_IMAGE_MAX) sz = LUA_DD_IMAGE_MAX;
            int img_x = ix;
            int img_y = it->ry + (it->rh - sz) / 2;
            cairo_surface_t *sur = it->image_uri[0]
                ? art_cache_get(it->image_uri, sz, sz, lw_art_ready, d)
                : NULL;
            if (sur) {
                cairo_save(cr);
                draw_rounded_rect(cr, img_x, img_y, sz, sz, 6.0);
                cairo_clip(cr);
                render_icon_fit(cr, sur, img_x, img_y, sz, sz);
                cairo_restore(cr);
                draw_rounded_rect_stroke(cr, img_x, img_y, sz, sz, 6.0, 1.0,
                                         "@card_border", OPACITY_UNSET);
                cairo_surface_destroy(sur);
            } else {
                double r, g, b, a;
                if (parse_color("@dd_track", &r, &g, &b, &a) && a > 0.0) {
                    cairo_set_source_rgba(cr, r, g, b, a);
                    draw_rounded_rect(cr, img_x, img_y, sz, sz, 6.0);
                    cairo_fill(cr);
                }
                draw_rounded_rect_stroke(cr, img_x, img_y, sz, sz, 6.0, 1.0,
                                         "@card_border", OPACITY_UNSET);
                int isz = sz >= 48 ? 24 : 18;
                if (it->icon[0] && icon_named(it->icon, isz)) {
                    icon_draw(cr, it->icon, isz, img_x + (sz - isz) / 2,
                              img_y + (sz - isz) / 2, "@dd_text_dim");
                } else if (icon_named("play", isz)) {
                    icon_draw(cr, "play", isz, img_x + (sz - isz) / 2,
                              img_y + (sz - isz) / 2, "@dd_text_dim");
                } else {
                    draw_text(cr, layout, "\xe2\x99\xaa", img_x, img_y,
                              sz, sz, "@dd_text_dim", true);
                }
            }
            int tx = img_x + sz + 12;
            int tw = ix + iw - tx;
            if (tw > 0) {
                if (it->label[0] && it->subtitle[0]) {
                    draw_text(cr, layout, it->label, tx,
                              img_y + sz / 2 - 18, tw, 18, "@dd_text", false);
                    draw_text(cr, layout, it->subtitle, tx,
                              img_y + sz / 2 + 1, tw, 17, "@dd_text_dim",
                              false);
                } else if (it->label[0]) {
                    draw_text(cr, layout, it->label, tx, img_y, tw, sz,
                              "@dd_text", false);
                } else if (it->subtitle[0]) {
                    draw_text(cr, layout, it->subtitle, tx, img_y, tw, sz,
                              "@dd_text_dim", false);
                }
            }
            break;
        }

        case LUA_DD_ACTION_ROW:
            for (int b = 0; b < it->nbuttons && b < LUA_DD_BTN_MAX; b++) {
                const LuaDDButton *btn = &it->buttons[b];
                if (btn->rw <= 0 || btn->rh <= 0) continue;
                bool bhov = (!btn->disabled && btn->ref != LUA_NOREF &&
                             d->dd_hover == ((i << 4) | (4 + b)));
                int isz = 16;
                bool has_ico = btn->icon[0] && icon_named(btn->icon, isz);
                if (btn->disabled) cairo_push_group(cr);
                dd_draw_button(cr, layout, btn->rx, btn->ry, btn->rw, btn->rh,
                               has_ico ? NULL : btn->label,
                               btn->active, btn->danger, bhov);
                if (has_ico) {
                    const char *fg = btn->danger
                                         ? (btn->active ? "@sel_fg" : "@danger")
                                     : btn->active ? "@sel_fg"
                                                   : "@dd_text";
                    if (btn->label[0]) {
                        int lw = lw_dd_measure_text(layout, btn->label);
                        int tot = isz + 5 + lw;
                        int sx = btn->rx + (btn->rw - tot) / 2;
                        if (sx < btn->rx + 4) sx = btn->rx + 4;
                        icon_draw(cr, btn->icon, isz, sx,
                                  btn->ry + (btn->rh - isz) / 2, fg);
                        int ltw = btn->rx + btn->rw - (sx + isz + 5) - 2;
                        if (ltw > 0)
                            draw_text(cr, layout, btn->label, sx + isz + 5,
                                      btn->ry, ltw, btn->rh, fg, false);
                    } else {
                        icon_draw(cr, btn->icon, isz,
                                  btn->rx + (btn->rw - isz) / 2,
                                  btn->ry + (btn->rh - isz) / 2, fg);
                    }
                }
                if (btn->disabled) {
                    cairo_pop_group_to_source(cr);
                    cairo_paint_with_alpha(cr, 0.45);
                }
            }
            break;
        }
    }

    cairo_restore(cr);
    if (d->dd_content_h > height)
        dd_draw_scrollbar(cr, width - 5.5, DD_PAD, height - DD_PAD * 2,
                          d->dd_scroll_y, d->dd_content_h, height);
}

static bool lw_dd_click(struct Widget *w, uint32_t button, int x, int y) {
    LuaWidgetData *d = w->data;
    if (button != 0x110u) return true;
    if (!d->has_dd || !d->dd_interactive || d->broken || !g_host.L)
        return true;

    int hid = lw_dd_hit(d, x, y);
    if (hid < 0) return true;
    int idx = hid >> 4;
    int sub = hid & 0xf;
    if (idx < 0 || idx >= d->dd_nitems) return true;
    LuaDDItem *it = &d->dd_items[idx];

    if (sub == 3 && it->kind == LUA_DD_SLIDER) {
        double val = lw_slider_val_at(it, x);
        d->dd_drag_item = idx;
        d->dd_drag_val = val;
        it->value = val;
        d->dd_drag_last_ms = render_now_ms();
        d->dd_hover = hid;
        if (it->change_ref != LUA_NOREF) {
            int cref = it->change_ref;
            lw_invoke_slider_ref(d, cref, val, "slider on_change", false);
        }
        return true;
    }

    int ref = LUA_NOREF;
    if (sub == 0) ref = it->ref;
    else if (sub == 1) ref = it->mute_ref;
    else if (sub == 2) ref = it->action_ref;
    else if (sub >= 4 && sub - 4 < it->nbuttons) ref = it->buttons[sub - 4].ref;
    if (ref == LUA_NOREF) return true;

    lw_invoke_ref(d, ref, "dropdown callback", true);
    if (!d->broken) refresh_text(d);
    if (w->bar) bar_redraw(w->bar);
    if (!d->broken && w->bar && bar_dropdown_is_open(w->bar) &&
        bar_dropdown_owner(w->bar) == w) {
        lw_refresh_open_dropdown(d);
    }
    return true;
}

static void lw_dd_release(struct Widget *w, uint32_t button, int x, int y) {
    (void)button;
    (void)y;
    LuaWidgetData *d = w->data;
    if (!d || d->dd_drag_item < 0) return;
    int idx = d->dd_drag_item;
    d->dd_drag_item = -1;
    if (idx < d->dd_nitems && d->dd_items[idx].kind == LUA_DD_SLIDER &&
        !d->broken && g_host.L) {
        LuaDDItem *it = &d->dd_items[idx];
        double val = lw_slider_val_at(it, x);
        d->dd_drag_val = val;
        it->value = val;
        int ref = it->ref;
        if (ref != LUA_NOREF)
            lw_invoke_slider_ref(d, ref, val, "slider on_commit", true);
        if (!d->broken) refresh_text(d);
        if (w->bar) bar_redraw(w->bar);
        if (!d->broken && w->bar && bar_dropdown_is_open(w->bar) &&
            bar_dropdown_owner(w->bar) == w) {
            lw_refresh_open_dropdown(d);
        }
    }
}

static void lw_destroy(struct Widget *w) {
    LuaWidgetData *d = w->data;
    if (!d) return;
    /* Unregister from the live-widget table first so the main loop can never
     * hand a freed watch to a Lua callback. */
    for (int i = 0; i < g_host.nwidgets; i++) {
        if (g_host.widgets[i] == d) {
            g_host.widgets[i] = g_host.widgets[g_host.nwidgets - 1];
            g_host.widgets[g_host.nwidgets - 1] = NULL;
            g_host.nwidgets--;
            break;
        }
    }
    art_cache_cancel_user(d);
    lua_children_stop(d);
    lw_unref_controls(d);
    free(d->controls); d->controls = NULL;
    d->controls_cap = 0;
    dd_unref_items(d);
    free(d->dd_items); d->dd_items = NULL;
    d->dd_nitems = 0; d->dd_items_cap = 0;
    free(d->dd_cards); d->dd_cards = NULL;
    d->dd_ncards = 0; d->dd_cards_cap = 0;
    lw_sub_unref_all(d);
    free(d->subs); d->subs = NULL;
    d->nsubs = 0; d->subs_cap = 0;
    if (d->opts_ref != LUA_NOREF && g_host.L) {
        luaL_unref(g_host.L, LUA_REGISTRYINDEX, d->opts_ref);
        d->opts_ref = LUA_NOREF;
    }
    if (d->ref != LUA_NOREF && g_host.L) {
        luaL_unref(g_host.L, LUA_REGISTRYINDEX, d->ref);
        d->ref = LUA_NOREF;
    }
    if (d->env_ref != LUA_NOREF && g_host.L) {
        luaL_unref(g_host.L, LUA_REGISTRYINDEX, d->env_ref);
        d->env_ref = LUA_NOREF;
    }
    free(d);
}

/* ------------------------------------------------------------------ */
/* Module loading / creation                                           */
/* ------------------------------------------------------------------ */

/* Module name used by require() and for locating the module file (dashes
 * become underscores). */
static void lw_modname(const LuaWidgetData *d, char *out, size_t outlen) {
    snprintf(out, outlen, "%s", d->name);
    for (char *p = out; *p; p++) if (*p == '-') *p = '_';
}

/* Find <dir>/<name>.lua or <dir>/<name>/init.lua in the configured module
 * dir, /usr/share/mbar/modules or ./modules. */
static bool lw_module_path(const LuaWidgetData *d, char *path, size_t n) {
    char dir[1024];
    char modname[LUA_WIDGET_NAME_MAX + 8];
    lw_modname(d, modname, sizeof(modname));
    expand_tilde(dir, sizeof(dir),
                 d->cfg && d->cfg->lua_dir[0] ? d->cfg->lua_dir : "");
    const char *dirs[3];
    int nd = 0;
    if (dir[0]) dirs[nd++] = dir;
    dirs[nd++] = "/usr/share/mbar/modules";
    dirs[nd++] = "modules";
    for (int i = 0; i < nd; i++) {
        snprintf(path, n, "%s/%s.lua", dirs[i], modname);
        if (access(path, R_OK) == 0) return true;
        snprintf(path, n, "%s/%s/init.lua", dirs[i], modname);
        if (access(path, R_OK) == 0) return true;
    }
    return false;
}

/* Load the module file into its own environment table whose `panel`/`mbar`
 * functions are closures over this widget's LuaWidgetCtx. Because module
 * functions keep that environment, panel.watch()/mbar.publish() calls from
 * anywhere inside the module always resolve to the owning widget — no
 * "current widget" global is needed. */
static bool load_module(LuaWidgetData *d, char *err, size_t errlen) {
    lua_State *ls = g_host.L;
    char path[1200];
    if (!ls) {
        if (err && errlen) snprintf(err, errlen, "Lua state not initialised");
        return false;
    }
    if (!lw_module_path(d, path, sizeof(path))) {
        if (err && errlen)
            snprintf(err, errlen,
                     "cannot find module '%s' (searched module dirs)",
                     d->name);
        return false;
    }
    if (luaL_loadfile(ls, path) != LUA_OK) {
        const char *e = lua_tostring(ls, -1);
        lua_pop(ls, 1);
        if (err && errlen)
            snprintf(err, errlen, "cannot load module '%s': %s", d->name,
                     e ? e : "unknown error");
        return false;
    }
    int chunk = lua_gettop(ls);
    lua_newtable(ls);                 /* env */
    lua_newtable(ls);                 /* metatable */
    lua_getglobal(ls, "_G");
    lua_setfield(ls, -2, "__index");  /* env.__index = _G */
    lua_setmetatable(ls, -2);
    push_panel_table(ls, &d->ctx);
    lua_setfield(ls, -2, "panel");
    push_mbar_table(ls, &d->ctx);
    lua_setfield(ls, -2, "mbar");
    int env = lua_gettop(ls);
    lua_pushvalue(ls, env);
    lua_setupvalue(ls, chunk, 1);     /* chunk _ENV = env */
    if (d->env_ref != LUA_NOREF) {
        luaL_unref(ls, LUA_REGISTRYINDEX, d->env_ref);
        d->env_ref = LUA_NOREF;
    }
    lua_pushvalue(ls, env);
    d->env_ref = luaL_ref(ls, LUA_REGISTRYINDEX);
    lua_remove(ls, env);              /* stack: chunk */
    if (lua_pcall(ls, 0, 1, 0) != LUA_OK) {
        const char *e = lua_tostring(ls, -1);
        lua_pop(ls, 1);
        luaL_unref(ls, LUA_REGISTRYINDEX, d->env_ref);
        d->env_ref = LUA_NOREF;
        if (err && errlen)
            snprintf(err, errlen, "cannot load module '%s': %s", d->name,
                     e ? e : "unknown error");
        return false;
    }
    if (!lua_istable(ls, -1)) {
        lua_pop(ls, 1);
        luaL_unref(ls, LUA_REGISTRYINDEX, d->env_ref);
        d->env_ref = LUA_NOREF;
        if (err && errlen)
            snprintf(err, errlen, "module '%s' did not return a table",
                     d->name);
        return false;
    }
    d->ref = luaL_ref(ls, LUA_REGISTRYINDEX);
    return true;
}

/* Call M.init(opts) and M.tick_ms() for a freshly loaded module. */
static void lw_call_init_and_tick(LuaWidgetData *d) {
    (void)lw_call_hook(d, "init", 0, true, 0, true);
    if (d->broken) return;
    if (lw_call_hook(d, "tick_ms", 0, false, 1, true) == LW_CALL_OK) {
        lua_State *ls = g_host.L;
        if (lua_isnumber(ls, -1)) {
            int t = (int)lua_tointeger(ls, -1);
            if (t <= 0) t = 0;
            else if (t < 100) t = 100;
            else if (t > 60000) t = 60000;
            d->tick_ms = t;
        }
        lua_pop(ls, 1); /* result */
    }
}

/* Reload the module from disk after an error and retry M.text(). If the file
 * is still broken, lw_fail() keeps the backoff running (1s..30s). */
static void lw_retry(LuaWidgetData *d, struct Widget *w, long long now_ms) {
    if (d->ref != LUA_NOREF && g_host.L) {
        luaL_unref(g_host.L, LUA_REGISTRYINDEX, d->ref);
        d->ref = LUA_NOREF;
    }
    if (d->env_ref != LUA_NOREF && g_host.L) {
        luaL_unref(g_host.L, LUA_REGISTRYINDEX, d->env_ref);
        d->env_ref = LUA_NOREF;
    }
    if (d->opts_ref != LUA_NOREF && g_host.L) {
        luaL_unref(g_host.L, LUA_REGISTRYINDEX, d->opts_ref);
        d->opts_ref = LUA_NOREF;
    }
    lua_children_stop(d);
    lw_sub_unref_all(d);
    lw_unref_controls(d);
    dd_unref_items(d);
    d->has_dd = false;
    d->dd_known = false;
    d->dd_open_fresh = false;
    d->dd_interactive = false;
    d->dd_content_h = 0;
    d->dd_scroll_y = 0;
    d->dd_title[0] = '\0';
    d->dd_hover = -1;
    d->dd_drag_item = -1;
    d->dd_tick_ms = 0;
    d->tick_ms = 1000;
    d->broken = false;
    char err[256] = "";
    if (!load_module(d, err, sizeof(err))) {
        lw_fail(d, "reload", err);
        if (w) {
            if (w->bar) bar_redraw(w->bar);
            w->next_tick = d->retry_at;
        }
        return;
    }
    lw_build_opts(d);
    lw_call_init_and_tick(d);
    if (!d->broken) refresh_text(d);
    if (w) {
        if (w->bar) bar_redraw(w->bar);
        w->next_tick = d->broken ? d->retry_at
                                 : (d->tick_ms > 0 ? now_ms + d->tick_ms : 0);
    }
}

/* ops->init hook: load the Lua module and run its one-time initialisation.
 * widget_create() calls this exactly once after the widget is fully built,
 * the same lifecycle every built-in widget follows. */
static void lw_init_op(struct Widget *w) {
    LuaWidgetData *d = w->data;
    char err[256] = "";
    if (!load_module(d, err, sizeof(err))) {
        lw_fail(d, "load", err);
    } else {
        lw_call_init_and_tick(d);
    }
    w->next_tick = d->broken ? d->retry_at
                             : (d->tick_ms > 0 ? render_now_ms() + d->tick_ms : 0);
}

struct Widget *lua_widget_create(struct Bar *bar, const Config *cfg,
                                 const char *name) {
    if (!name || !name[0]) return NULL;
    char init_err[256] = "";
    if (!g_host.L && !lua_widget_init(cfg, init_err, sizeof(init_err))) {
        log_warn("[lua] widget '%s': %s\n", name, init_err);
        return NULL;
    }

    LuaWidgetData *d = calloc(1, sizeof(*d));
    struct Widget *w = calloc(1, sizeof(*w));
    if (!d || !w) { free(d); free(w); return NULL; }

    snprintf(d->name, sizeof(d->name), "%s", name);
    snprintf(d->opt_type, sizeof(d->opt_type), "lua.%s", name);
    d->bar = bar;
    d->cfg = cfg;
    d->widget = w; /* set before M.init() so panel.watch() can redraw */
    d->ref = LUA_NOREF;
    d->env_ref = LUA_NOREF;
    d->opts_ref = LUA_NOREF;
    d->ctx.data = d;
    lw_build_opts(d);
    d->tick_ms = 1000;
    d->padding = 10;
    snprintf(d->fg, sizeof(d->fg), "%s",
             widget_opt_str(cfg, d->opt_type, "fg", "#d4d4d4"));
    snprintf(d->bg, sizeof(d->bg), "%s",
             widget_opt_str(cfg, d->opt_type, "bg", ""));
    d->padding = widget_opt_int(cfg, d->opt_type, "padding", 10);
    d->icon_size = widget_opt_int(cfg, d->opt_type, "icon_size", 16);
    if (d->icon_size < 8) d->icon_size = 8;
    if (d->icon_size > 64) d->icon_size = 64;
    d->spacing = widget_opt_int(cfg, d->opt_type, "spacing", 4);
    if (d->spacing < 0) d->spacing = 0;
    d->bg_radius = widget_opt_int(cfg, d->opt_type, "bg_radius", 4);
    if (d->bg_radius < 0) d->bg_radius = 0;
    if (d->bg_radius > 32) d->bg_radius = 32;
    d->bg_margin_x = widget_opt_int(cfg, d->opt_type, "bg_margin_x", 0);
    if (d->bg_margin_x < 0) d->bg_margin_x = 0;
    if (d->bg_margin_x > 32) d->bg_margin_x = 32;
    d->bg_margin_y = widget_opt_int(cfg, d->opt_type, "bg_margin_y", 0);
    if (d->bg_margin_y < 0) d->bg_margin_y = 0;
    if (d->bg_margin_y > 32) d->bg_margin_y = 32;
    d->dd_hover = -1;
    d->dd_drag_item = -1;
    snprintf(d->dd_hover_bg, sizeof(d->dd_hover_bg), "%s",
             widget_opt_str(cfg, d->opt_type, "hover_bg", "#ffffff1a"));

    snprintf(w->name, sizeof(w->name), "lua:%s", name);
    w->bar = bar;
    w->data = d;
    /* Module loading happens in lw_init_op(), called by widget_create(). */
    w->next_tick = render_now_ms() + d->tick_ms;

    static const struct WidgetOps ops = {
        .init = lw_init_op,
        .measure = lw_measure_op,
        .draw = lw_draw,
        .click = lw_click,
        .scroll = lw_scroll,
        .tick = lw_tick,
        .dropdown_size = lw_dd_size,
        .dropdown_draw = lw_dd_draw,
        .dropdown_click = lw_dd_click,
        .dropdown_motion = lw_dd_motion,
        .dropdown_release = lw_dd_release,
        .dropdown_scroll = lw_dd_scroll,
        .dropdown_busy = lw_dd_busy,
        .dropdown_tick = lw_dd_tick,
        .dropdown_hover_id = lw_dd_hover_id,
        .dropdown_close = lw_dd_close,
        .destroy = lw_destroy,
    };
    w->ops = &ops;

    /* Register in the live-widget table so the main loop can map a ready
     * watch pipe fd back to this widget. */
    if (g_host.nwidgets >= g_host.widgets_cap) {
        int nc = g_host.widgets_cap ? g_host.widgets_cap * 2 : 16;
        LuaWidgetData **ng = realloc(g_host.widgets, (size_t)nc * sizeof(*ng));
        if (ng) {
            g_host.widgets = ng;
            g_host.widgets_cap = nc;
        }
    }
    if (g_host.nwidgets < g_host.widgets_cap) {
        g_host.widgets[g_host.nwidgets++] = d;
    } else {
        log_warn("[lua] widget '%s': out of memory registering widget; "
                 "panel.watch()/exec_async() polling disabled\n", name);
    }
    return w;
}
