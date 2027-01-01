/* lua_widget.c — custom Lua widgets for mbar ("lua:<name>" entries).
 *
 * One shared lua_State for the whole panel, created lazily on the first
 * lua_widget_create(). Each bar entry "lua:<name>" loads <lua_dir>/<name>.lua
 * via luaL_loadfile() with an isolated per-widget _ENV (while shared helper
 * modules may still be pulled in via require()). Per-widget options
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
 *    items = { {sep = true},                -- thin separator row (9 px)
 *              {label = "text",             -- clickable row (28 px)
 *               callback = function(opts) end }, ... }}
 * `items` rows are clickable: a click maps y to the row (title header 30 px,
 * row 28 px, separator 9 px; see LUA_DD_* in lua_widget_internal.h) and
 * invokes the Lua callback with (opts). After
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
#include "notify.h"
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

#include "core/vec.h"
#include "lua_widget_internal.h"

#define LUA_BAR_CTRL_GAP       4
#define LUA_BAR_CTRL_PAD       4

/* Single owned LuaHost instance; widgets live in g_host.widgets and every C
 * function exposed to Lua is a closure over its owning LuaWidgetCtx. */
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
 * immediately so event-driven widgets (tick_ms = 0) update without waiting.
 * Returns the number of subscriber callbacks invoked. */
static int lw_dispatch_topic(const char *topic, uint32_t bit,
                             bool has_payload, int payload_idx) {
    int total_notified = 0;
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
                total_notified++;
            }
        }
        if (notified && !d->broken && !d->refreshing && d->ref != LUA_NOREF) {
            if (refresh_text(d) && d->bar)
                bar_redraw(d->bar);
        }
    }
    return total_notified;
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
    if (!VEC_GROW(d->subs, d->subs_cap, d->nsubs + 1, 4)) {
        log_warn("[lua] widget '%s': mbar.subscribe(): out of memory\n", d->name);
        lua_pushnil(ls);
        return 1;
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
    (void)lw_dispatch_topic(topic, bit, has_payload, 2);
    lua_pushboolean(ls, ok);
    return 1;
}

int lua_widget_publish(const char *topic, const char *payload) {
    if (!topic || !topic[0]) return 0;
    uint32_t bit = (uint32_t)lw_topic_bit(topic);
    if (bit && g_host.bus) {
        g_host.publishing_lua = true;
        statebus_publish(g_host.bus, bit);
        g_host.publishing_lua = false;
    }
    if (!g_host.L) return 0;
    lua_State *ls = g_host.L;
    bool has_payload = (payload != NULL);
    int payload_idx = 0;
    if (has_payload) {
        lua_pushstring(ls, payload);
        payload_idx = lua_gettop(ls);
    }
    int count = lw_dispatch_topic(topic, bit, has_payload, payload_idx);
    if (has_payload)
        lua_pop(ls, 1);
    return count;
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
    /* add_to_path() prepends, so add lowest-priority fallback first and
     * highest-priority user dir last: [lua] dir > ./modules > /usr/share/mbar/modules. */
    if (dir_exists("/usr/share/mbar/modules")) {
        add_to_path(ls, "/usr/share/mbar/modules");
        found = true;
    }
    if (dir_exists("modules")) { add_to_path(ls, "modules"); found = true; }
    if (dir[0] && dir_exists(dir)) { add_to_path(ls, dir); found = true; }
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
    d->layout_valid = false;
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

/* Unified module-hook caller: looks up M[method], checks lua_isfunction,
 * places it beneath any `nargs` arguments already pushed by the caller,
 * optionally appends the cached opts table, runs lua_pcall(..., nres, 0),
 * and cleans the stack on missing/error. On LW_CALL_OK exactly `nres`
 * results remain on top of the stack (no stray module table). */
LwCallStatus lw_call_hook(LuaWidgetData *d, const char *method,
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

bool lw_has_hook(const LuaWidgetData *d, const char *method) {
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

    bool prev_markup = d->use_markup;
    bool prev_has_prog = d->has_progress;
    double prev_prog = d->progress_val;
    int prev_prog_w = d->progress_w;
    int prev_spark_n = d->spark_n;
    int prev_spark_w = d->spark_w;
    double prev_spark_vals[LUA_SPARK_MAX];
    if (prev_spark_n > 0)
        memcpy(prev_spark_vals, d->spark_vals,
               (size_t)prev_spark_n * sizeof(double));

    if (d->broken) {
        d->text[0] = '\0';
        d->use_markup = false;
        d->has_progress = false;
        d->spark_n = 0;
        lw_unref_controls(d);
        return prev_text[0] != '\0' || prev_nctrls != 0 ||
               prev_has_prog || prev_spark_n != 0;
    }
    d->refreshing = true;
    d->fg_style[0] = '\0';
    d->bg_style[0] = '\0';
    d->use_markup = d->markup_opt;
    d->has_progress = false;
    d->progress_val = 0.0;
    d->progress_w = 0;
    d->progress_color[0] = '\0';
    d->spark_n = 0;
    d->spark_w = 0;
    d->spark_color[0] = '\0';
    d->spark_has_range = false;
    d->spark_min = 0.0;
    d->spark_max = 0.0;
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
        lua_getfield(ls, tbl, "markup");
        if (lua_isboolean(ls, -1))
            d->use_markup = lua_toboolean(ls, -1);
        lua_pop(ls, 1);
        lua_getfield(ls, tbl, "progress");
        if (lua_isnumber(ls, -1)) {
            double pv = lua_tonumber(ls, -1);
            if (pv < 0.0) pv = 0.0;
            if (pv > 1.0) pv = 1.0;
            d->has_progress = true;
            d->progress_val = pv;
            d->progress_w = 44;
            got_text = true;
        }
        lua_pop(ls, 1);
        if (d->has_progress) {
            lua_getfield(ls, tbl, "progress_width");
            if (lua_isnumber(ls, -1)) {
                int pw = (int)lua_tointeger(ls, -1);
                if (pw < 12) pw = 12;
                if (pw > 160) pw = 160;
                d->progress_w = pw;
            }
            lua_pop(ls, 1);
            lua_getfield(ls, tbl, "progress_color");
            if (lua_isstring(ls, -1))
                snprintf(d->progress_color, sizeof(d->progress_color), "%s",
                         lua_tostring(ls, -1));
            lua_pop(ls, 1);
        }
        lua_getfield(ls, tbl, "sparkline");
        if (lua_istable(ls, -1)) {
            int stbl = lua_absindex(ls, -1);
            int sn = (int)lua_rawlen(ls, stbl);
            if (sn > LUA_SPARK_MAX) sn = LUA_SPARK_MAX;
            for (int i = 1; i <= sn; i++) {
                lua_rawgeti(ls, stbl, i);
                if (lua_isnumber(ls, -1))
                    d->spark_vals[d->spark_n++] = lua_tonumber(ls, -1);
                lua_pop(ls, 1);
            }
            if (d->spark_n > 0) {
                d->spark_w = 48;
                got_text = true;
            }
        }
        lua_pop(ls, 1);
        if (d->spark_n > 0) {
            lua_getfield(ls, tbl, "sparkline_width");
            if (lua_isnumber(ls, -1)) {
                int sw = (int)lua_tointeger(ls, -1);
                if (sw < 16) sw = 16;
                if (sw > 180) sw = 180;
                d->spark_w = sw;
            }
            lua_pop(ls, 1);
            lua_getfield(ls, tbl, "sparkline_color");
            if (lua_isstring(ls, -1))
                snprintf(d->spark_color, sizeof(d->spark_color), "%s",
                         lua_tostring(ls, -1));
            lua_pop(ls, 1);
            bool has_min = false, has_max = false;
            lua_getfield(ls, tbl, "sparkline_min");
            if (lua_isnumber(ls, -1)) { d->spark_min = lua_tonumber(ls, -1); has_min = true; }
            lua_pop(ls, 1);
            lua_getfield(ls, tbl, "sparkline_max");
            if (lua_isnumber(ls, -1)) { d->spark_max = lua_tonumber(ls, -1); has_max = true; }
            lua_pop(ls, 1);
            if (has_min && has_max && d->spark_max > d->spark_min)
                d->spark_has_range = true;
        }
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
                        (void)VEC_GROW_CAPPED(d->controls, d->controls_cap,
                                              d->ncontrols + 1,
                                              LUA_BAR_CTRL_MAX,
                                              LUA_BAR_CTRL_MAX);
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
    /* Preserve computed hitboxes when controls didn't change so a background
     * refresh_text() that returns false never zeroes out clickable geometry. */
    if (!ctrls_changed) {
        for (int i = 0; i < d->ncontrols; i++) {
            d->controls[i].x0 = prev_ctrls[i].x0;
            d->controls[i].w = prev_ctrls[i].w;
        }
    }
    bool spark_changed = (prev_spark_n != d->spark_n) || (prev_spark_w != d->spark_w);
    if (!spark_changed && d->spark_n > 0) {
        spark_changed = memcmp(prev_spark_vals, d->spark_vals,
                               (size_t)d->spark_n * sizeof(double)) != 0;
    }
    bool prog_changed = (prev_has_prog != d->has_progress) ||
                        (prev_prog_w != d->progress_w) ||
                        (d->has_progress && fabs(prev_prog - d->progress_val) > 1e-4);
    bool layout_changed = prev_broken != d->broken ||
                          prev_markup != d->use_markup ||
                          strcmp(prev_text, d->text) != 0 ||
                          strcmp(prev_icon, d->icon) != 0 ||
                          prev_has_prog != d->has_progress ||
                          prev_prog_w != d->progress_w ||
                          (prev_spark_n > 0) != (d->spark_n > 0) ||
                          prev_spark_w != d->spark_w ||
                          ctrls_changed;
    bool bg_changed = strcmp(prev_bg, d->bg_style) != 0;
    if (layout_changed) d->layout_valid = false;
    if (bg_changed) d->bg_rgba_valid = false;
    return layout_changed || bg_changed || prog_changed || spark_changed ||
           strcmp(prev_fg, d->fg_style) != 0;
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

static int lw_ctrl_width(LuaWidgetData *d, PangoLayout *layout,
                         const LuaBarControl *c) {
    int isz = d->icon_size > 0 ? d->icon_size : 16;
    int cw = 0;
    if (c->icon[0] && icon_named(c->icon, isz)) {
        cw = isz + LUA_BAR_CTRL_PAD * 2;
    } else if (c->label[0]) {
        pango_layout_set_width(layout, -1);
        pango_layout_set_text(layout, c->label, -1);
        int pw = 0, ph = 0;
        pango_layout_get_pixel_size(layout, &pw, &ph);
        cw = pw + LUA_BAR_CTRL_PAD * 2;
    }
    if (cw > 0 && cw < 18) cw = 18;
    return cw;
}

/* Compute exact widget-local x0/w for inline bar controls plus main icon+text
 * region. Reuses cached Pango measurements when text, icon, controls, and bar
 * font have not changed. Returns the total measured width. */
static int lw_layout_bar(LuaWidgetData *d, PangoLayout *layout,
                         const PangoFontDescription *font,
                         const char *txt, int avail_w,
                         int *out_main_x, int *out_main_w) {
    int nc = d->ncontrols;
    if (nc > LUA_BAR_CTRL_MAX) nc = LUA_BAR_CTRL_MAX;

    if (!d->layout_valid || d->layout_font != font) {
        pango_layout_set_font_description(layout, font);
        int iw = lw_icon_width(d);
        pango_layout_set_width(layout, -1);
        render_set_text_markup(layout, txt, d->use_markup && !d->broken);
        int pw = 0, ph2 = 0;
        pango_layout_get_pixel_size(layout, &pw, &ph2);
        pango_layout_set_attributes(layout, NULL);

        int extra_w = 0;
        if (!d->broken && d->has_progress && d->progress_w > 0) {
            if (pw > 0 || iw > 0) extra_w += d->spacing;
            extra_w += d->progress_w;
        }
        if (!d->broken && d->spark_n > 0 && d->spark_w > 0) {
            if (pw > 0 || iw > 0 || extra_w > 0) extra_w += d->spacing;
            extra_w += d->spark_w;
        }

        int nleft = 0, nright = 0;
        int left_group = 0, right_group = 0;
        memset(d->cached_ctrl_w, 0, sizeof(d->cached_ctrl_w));
        for (int i = 0; i < nc; i++) {
            int cw = lw_ctrl_width(d, layout, &d->controls[i]);
            d->cached_ctrl_w[i] = cw;
            if (cw <= 0) continue;
            if (d->controls[i].left) {
                if (nleft > 0) left_group += LUA_BAR_CTRL_GAP;
                left_group += cw;
                nleft++;
            } else {
                if (nright > 0) right_group += LUA_BAR_CTRL_GAP;
                right_group += cw;
                nright++;
            }
        }

        int main_content = iw + pw + extra_w;
        int left_total = left_group +
                         ((nleft > 0 && main_content > 0) ? LUA_BAR_CTRL_GAP : 0);
        int right_total =
            right_group +
            ((nright > 0 && (main_content > 0 || nleft > 0)) ? LUA_BAR_CTRL_GAP
                                                             : 0);
        d->cached_icon_w = iw;
        d->cached_text_w = pw;
        d->cached_left_total = left_total;
        d->cached_right_total = right_total;
        d->cached_right_group = right_group;
        d->cached_total_w = d->padding * 2 + left_total + main_content + right_total;
        d->layout_font = font;
        d->layout_valid = true;
    }

    int total = d->cached_total_w;
    int lx = d->padding;
    int rx = (avail_w > 0 ? avail_w : total) - d->padding - d->cached_right_group;
    for (int i = 0; i < nc; i++) {
        int cw = d->cached_ctrl_w[i];
        if (cw <= 0) {
            d->controls[i].x0 = 0;
            d->controls[i].w = 0;
            continue;
        }
        if (d->controls[i].left) {
            d->controls[i].x0 = lx;
            d->controls[i].w = cw;
            lx += cw + LUA_BAR_CTRL_GAP;
        } else {
            d->controls[i].x0 = rx;
            d->controls[i].w = cw;
            rx += cw + LUA_BAR_CTRL_GAP;
        }
    }
    int mw = (avail_w > 0 ? avail_w : total) - d->padding * 2 -
             d->cached_left_total - d->cached_right_total;
    if (mw < 0) mw = 0;
    if (out_main_x) *out_main_x = d->padding + d->cached_left_total;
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
    const PangoFontDescription *font = bar_font(w->bar);
    return lw_layout_bar(d, layout, font, txt, 0, NULL, NULL);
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
        unsigned int tgen = theme_generation();
        int eff_op = widget_eff_bg_opacity(w);
        if (!d->bg_rgba_valid || d->bg_theme_gen != tgen ||
            d->bg_cached_opacity != eff_op) {
            double r = 0, g = 0, b = 0, a = 0;
            d->bg_has_fill = parse_color_bg(bg, eff_op, &r, &g, &b, &a) && a > 0.0;
            d->bg_rgba.r = r;
            d->bg_rgba.g = g;
            d->bg_rgba.b = b;
            d->bg_rgba.a = a;
            d->bg_theme_gen = tgen;
            d->bg_cached_opacity = eff_op;
            d->bg_rgba_valid = true;
        }
        if (d->bg_has_fill) {
            double bx = x + d->bg_margin_x;
            double by = y + d->bg_margin_y;
            double bw = w->width - 2.0 * d->bg_margin_x;
            double bh = h - 2.0 * d->bg_margin_y;
            if (bw > 0 && bh > 0) {
                cairo_set_source_rgba(cr, d->bg_rgba.r, d->bg_rgba.g,
                                      d->bg_rgba.b, d->bg_rgba.a);
                draw_rounded_rect(cr, bx, by, bw, bh, d->bg_radius);
                cairo_fill(cr);
            }
        }
    }
    PangoLayout *layout = bar_layout(w->bar);
    const PangoFontDescription *font = bar_font(w->bar);
    pango_layout_set_font_description(layout, font);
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
        draw_text_ex(cr, layout, txt, tx, y, w->width - d->padding * 2 - iw, h,
                     fg, false, d->use_markup && !d->broken);
        return;
    }

    int main_x = 0, main_w = 0;
    lw_layout_bar(d, layout, font, txt, w->width, &main_x, &main_w);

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
    int rem_w = main_w - iw;
    int viz_w = 0;
    if (!d->broken && d->has_progress && d->progress_w > 0)
        viz_w += d->progress_w + ((d->cached_text_w > 0 || iw > 0) ? d->spacing : 0);
    if (!d->broken && d->spark_n > 0 && d->spark_w > 0)
        viz_w += d->spark_w + ((d->cached_text_w > 0 || iw > 0 || d->has_progress) ? d->spacing : 0);
    int txt_w = rem_w - viz_w;
    if (txt[0] && txt_w > 0) {
        draw_text_ex(cr, layout, txt, tx, y, txt_w, h, fg, false,
                     d->use_markup && !d->broken);
        int drawn_tw = d->cached_text_w < txt_w ? d->cached_text_w : txt_w;
        tx += drawn_tw;
    }
    if (!d->broken && d->has_progress && d->progress_w > 0) {
        if (d->cached_text_w > 0 || iw > 0) tx += d->spacing;
        double bh = 6.0;
        draw_inline_progress(cr, tx, y + (h - bh) * 0.5, d->progress_w, bh,
                             d->progress_val,
                             d->progress_color[0] ? d->progress_color : "@accent",
                             "@dd_track");
        tx += d->progress_w;
    }
    if (!d->broken && d->spark_n > 0 && d->spark_w > 0) {
        if (d->cached_text_w > 0 || iw > 0 || d->has_progress) tx += d->spacing;
        double sh = h > 12 ? (double)(h - 10) : (double)h * 0.65;
        if (sh > 18.0) sh = 18.0;
        draw_sparkline(cr, tx, y + (h - sh) * 0.5, d->spark_w, sh,
                       d->spark_vals, d->spark_n,
                       d->spark_has_range ? d->spark_min : 0.0,
                       d->spark_has_range ? d->spark_max : 0.0,
                       d->spark_color[0] ? d->spark_color : "@accent", true);
    }
}

bool lw_invoke_ref(LuaWidgetData *d, int ref, const char *what,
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

bool lw_invoke_slider_ref(LuaWidgetData *d, int ref, double val,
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
    if (button == 0x110u && !w->upright && d->ncontrols > 0) {
        if (w->bar) {
            PangoLayout *layout = bar_layout(w->bar);
            const PangoFontDescription *font = bar_font(w->bar);
            if (layout && font)
                lw_layout_bar(d, layout, font, d->text, w->width, NULL, NULL);
        }
        int first_left = -1, last_right = -1;
        for (int i = 0; i < d->ncontrols; i++) {
            if (d->controls[i].w <= 0) continue;
            if (d->controls[i].left && first_left < 0) first_left = i;
            if (!d->controls[i].left) last_right = i;
        }
        for (int i = 0; i < d->ncontrols; i++) {
            const LuaBarControl *c = &d->controls[i];
            if (c->w <= 0 || c->ref == LUA_NOREF) continue;
            int hit_x0 = (i == first_left) ? 0 : (c->x0 - 2);
            int hit_x1 = (i == last_right) ? w->width : (c->x0 + c->w + 2);
            if (x >= hit_x0 && x < hit_x1) {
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

static bool lw_tooltip(struct Widget *w, int x, int y, char *buf, size_t cap,
                       bool *is_markup) {
    (void)x;
    (void)y;
    if (!buf || cap == 0) return false;
    buf[0] = '\0';
    if (is_markup) *is_markup = false;
    if (!w || !w->data) return false;
    LuaWidgetData *d = w->data;
    if (d->broken || d->ref == LUA_NOREF || !g_host.L) return false;

    if (lw_call_hook(d, "tooltip", 0, true, 1, false) != LW_CALL_OK)
        return false;

    lua_State *ls = g_host.L;
    bool mk = d->markup_opt;
    if (lua_isstring(ls, -1)) {
        const char *s = lua_tostring(ls, -1);
        snprintf(buf, cap, "%s", s ? s : "");
    } else if (lua_istable(ls, -1)) {
        int tbl = lua_absindex(ls, -1);
        lua_getfield(ls, tbl, "text");
        if (lua_isstring(ls, -1)) {
            const char *s = lua_tostring(ls, -1);
            snprintf(buf, cap, "%s", s ? s : "");
        }
        lua_pop(ls, 1);
        lua_getfield(ls, tbl, "markup");
        if (lua_isboolean(ls, -1))
            mk = lua_toboolean(ls, -1);
        lua_pop(ls, 1);
    }
    lua_pop(ls, 1);
    if (is_markup) *is_markup = mk;
    return buf[0] != '\0';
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
    dirs[nd++] = "modules";
    dirs[nd++] = "/usr/share/mbar/modules";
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
    d->layout_valid = false;
    d->bg_rgba_valid = false;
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

/* Clear a single module key from package.loaded in the shared Lua state. */
static void lw_clear_package_loaded_one(lua_State *ls, const char *name) {
    if (!ls || !name || !name[0]) return;
    lua_getglobal(ls, "package");
    if (lua_istable(ls, -1)) {
        lua_getfield(ls, -1, "loaded");
        if (lua_istable(ls, -1)) {
            lua_pushnil(ls);
            lua_setfield(ls, -2, name);
        }
        lua_pop(ls, 1);
    }
    lua_pop(ls, 1);
}

/* Clear cached user helper modules (starting with '_') and any live widget
 * module entries from package.loaded. Setting existing keys to nil during
 * lua_next() traversal is explicitly permitted by Lua. */
static void lw_clear_package_loaded_all(lua_State *ls) {
    if (!ls) return;
    lua_getglobal(ls, "package");
    if (!lua_istable(ls, -1)) {
        lua_pop(ls, 1);
        return;
    }
    lua_getfield(ls, -1, "loaded");
    if (!lua_istable(ls, -1)) {
        lua_pop(ls, 2);
        return;
    }
    int loaded = lua_absindex(ls, -1);
    lua_pushnil(ls);
    while (lua_next(ls, loaded) != 0) {
        lua_pop(ls, 1); /* drop value, keep key */
        if (lua_type(ls, -1) == LUA_TSTRING) {
            const char *k = lua_tostring(ls, -1);
            bool clear = (k && k[0] == '_');
            if (!clear && k) {
                for (int i = 0; i < g_host.nwidgets; i++) {
                    LuaWidgetData *d = g_host.widgets[i];
                    if (!d) continue;
                    char wm[LUA_WIDGET_NAME_MAX + 8];
                    lw_modname(d, wm, sizeof(wm));
                    if (strcmp(k, wm) == 0 || strcmp(k, d->name) == 0) {
                        clear = true;
                        break;
                    }
                }
            }
            if (clear) {
                lua_pushvalue(ls, -1);
                lua_pushnil(ls);
                lua_settable(ls, loaded);
            }
        }
    }
    lua_pop(ls, 2); /* loaded, package */
}

/* Reload one live Lua widget instance in-place. Preserves/refreshes an open
 * dropdown if the reloaded module still provides M.dropdown(). */
static void lw_reload_one(LuaWidgetData *d, long long now_ms,
                          char *last_err, size_t last_err_sz) {
    if (!d || !g_host.L) return;
    struct Widget *w = d->widget;
    bool had_open_dd = (w && w->bar &&
                        bar_dropdown_is_open(w->bar) &&
                        bar_dropdown_owner(w->bar) == w);

    if (!d->broken && d->ref != LUA_NOREF)
        (void)lw_call_hook(d, "destroy", 0, true, 0, false);

    art_cache_cancel_user(d);
    lua_children_stop(d);
    lw_sub_unref_all(d);
    lw_unref_controls(d);
    dd_unref_items(d);

    if (d->ref != LUA_NOREF) {
        luaL_unref(g_host.L, LUA_REGISTRYINDEX, d->ref);
        d->ref = LUA_NOREF;
    }
    if (d->env_ref != LUA_NOREF) {
        luaL_unref(g_host.L, LUA_REGISTRYINDEX, d->env_ref);
        d->env_ref = LUA_NOREF;
    }
    if (d->opts_ref != LUA_NOREF) {
        luaL_unref(g_host.L, LUA_REGISTRYINDEX, d->opts_ref);
        d->opts_ref = LUA_NOREF;
    }

    char wm[LUA_WIDGET_NAME_MAX + 8];
    lw_modname(d, wm, sizeof(wm));
    lw_clear_package_loaded_one(g_host.L, wm);

    d->text[0] = '\0';
    d->icon[0] = '\0';
    d->fg_style[0] = '\0';
    d->bg_style[0] = '\0';
    d->use_markup = d->markup_opt;
    d->has_progress = false;
    d->progress_val = 0.0;
    d->progress_w = 0;
    d->progress_color[0] = '\0';
    d->spark_n = 0;
    d->spark_w = 0;
    d->spark_color[0] = '\0';
    d->spark_has_range = false;
    d->spark_min = 0.0;
    d->spark_max = 0.0;
    d->has_dd = false;
    d->dd_known = false;
    d->dd_open_fresh = false;
    d->dd_interactive = false;
    d->dd_content_h = 0;
    d->dd_scroll_y = 0;
    d->dd_stable_h = 0;
    d->dd_shrink_since = 0;
    d->dd_title[0] = '\0';
    d->dd_hover = -1;
    d->dd_drag_item = -1;
    d->dd_tick_ms = 0;
    d->tick_ms = 1000;
    d->broken = false;
    d->fail_count = 0;
    d->retry_at = 0;
    d->layout_valid = false;
    d->bg_rgba_valid = false;

    char err[256] = "";
    if (!load_module(d, err, sizeof(err))) {
        lw_fail(d, "reload", err);
        if (!last_err || strcmp(last_err, err) != 0) {
            notify_push_local(notify_global(), "mbar", "Lua widget reload failed",
                              err, 2, 8000);
            if (last_err && last_err_sz > 0)
                snprintf(last_err, last_err_sz, "%s", err);
        }
        if (had_open_dd && w && w->bar &&
            bar_dropdown_is_open(w->bar) && bar_dropdown_owner(w->bar) == w) {
            bar_dropdown_close(w->bar);
        }
        if (w) {
            if (w->bar) bar_redraw(w->bar);
            w->next_tick = d->retry_at;
        }
        return;
    }

    lw_build_opts(d);
    lw_call_init_and_tick(d);
    if (!d->broken) refresh_text(d);

    if (had_open_dd && w && w->bar &&
        bar_dropdown_is_open(w->bar) && bar_dropdown_owner(w->bar) == w) {
        if (!d->broken && lw_has_hook(d, "dropdown")) {
            lw_refresh_open_dropdown(d);
        } else {
            bar_dropdown_close(w->bar);
        }
    }

    if (w) {
        if (w->bar) bar_redraw(w->bar);
        w->next_tick = d->broken ? d->retry_at
                                 : (d->tick_ms > 0 ? now_ms + d->tick_ms : 0);
    }
}

int lua_widget_reload_module(const char *modname) {
    if (!g_host.L) return 0;
    long long now_ms = render_now_ms();
    int reloaded = 0;
    char last_err[256] = "";

    if (!modname || modname[0] == '\0' || modname[0] == '_') {
        lw_clear_package_loaded_all(g_host.L);
        for (int i = 0; i < g_host.nwidgets; i++) {
            LuaWidgetData *d = g_host.widgets[i];
            if (!d) continue;
            lw_reload_one(d, now_ms, last_err, sizeof(last_err));
            reloaded++;
        }
    } else {
        char norm[LUA_WIDGET_NAME_MAX + 16];
        snprintf(norm, sizeof(norm), "%s", modname);
        size_t len = strlen(norm);
        if (len > 4 && strcmp(norm + len - 4, ".lua") == 0)
            norm[len - 4] = '\0';
        for (char *p = norm; *p; p++)
            if (*p == '-') *p = '_';

        lw_clear_package_loaded_one(g_host.L, norm);
        if (strcmp(norm, modname) != 0)
            lw_clear_package_loaded_one(g_host.L, modname);

        for (int i = 0; i < g_host.nwidgets; i++) {
            LuaWidgetData *d = g_host.widgets[i];
            if (!d) continue;
            char wm[LUA_WIDGET_NAME_MAX + 8];
            lw_modname(d, wm, sizeof(wm));
            if (strcmp(wm, norm) == 0 || strcmp(d->name, modname) == 0) {
                lw_reload_one(d, now_ms, last_err, sizeof(last_err));
                reloaded++;
            }
        }
    }

    if (reloaded > 0 && g_host.L)
        lua_gc(g_host.L, LUA_GCSTEP, 16);
    return reloaded;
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
    d->markup_opt = widget_opt_bool(cfg, d->opt_type, "markup", false);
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
        .dropdown_key = lw_dd_key,
        .dropdown_busy = lw_dd_busy,
        .dropdown_tick = lw_dd_tick,
        .dropdown_hover_id = lw_dd_hover_id,
        .dropdown_close = lw_dd_close,
        .dynamic_dropdown_height = true,
        .tooltip = lw_tooltip,
        .destroy = lw_destroy,
    };
    w->ops = &ops;

    /* Register in the live-widget table so the main loop can map a ready
     * watch pipe fd back to this widget. */
    if (!VEC_PUSH(g_host.widgets, g_host.nwidgets, g_host.widgets_cap, 16, d)) {
        log_warn("[lua] widget '%s': out of memory registering widget; "
                 "panel.watch()/exec_async() polling disabled\n", name);
    }
    return w;
}
