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
 *   function M.tick_ms() return 1000 end    -- optional; default 1000, 100..60000
 *   function M.click(button, x, y, opts) end -- optional; true = changed
 *   function M.scroll(delta, opts) end      -- optional (delta only)
 *   function M.dropdown(opts) end           -- optional; nil or
 *                                           -- {width, height, lines = {...}}
 *   return M
 *
 * The `panel` table: panel.dispatch(cmd) -> bool, panel.query(cmd) ->
 * string|nil, panel.log(msg), panel.now() -> integer ms.
 */

#include "lua_widget.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dirent.h>
#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

#include "bar.h"
#include "ipc.h"
#include "render.h"
#include "widget.h"
#include "widgets/widget_int.h"

#define LUA_WIDGET_NAME_MAX 64
#define LUA_OPT_TYPE_MAX    96
#define LUA_DROPDOWN_MAX    32
#define LUA_DROPDOWN_LINE   128
#define LUA_MAX_OPTS        16

typedef struct {
    struct Bar *bar;
    const Config *cfg;
    char name[LUA_WIDGET_NAME_MAX];
    char opt_type[LUA_OPT_TYPE_MAX];
    int ref;            /* registry reference to the module table */
    int tick_ms;
    char fg[32];
    int padding;
    char text[256];     /* cached M.text() result */
    bool broken;        /* module errored: empty text, no more Lua calls */
    /* dropdown (filled from M.dropdown()) */
    bool has_dd;
    bool dd_known;
    int dd_w, dd_h;
    char dd_lines[LUA_DROPDOWN_MAX][LUA_DROPDOWN_LINE];
    int dd_nlines;
} LuaWidgetData;

static lua_State *L = NULL;
static Ipc *g_lua_ipc = NULL;

void lua_widget_set_ipc(Ipc *ipc) { g_lua_ipc = ipc; }

/* ------------------------------------------------------------------ */
/* panel.* C functions                                                 */
/* ------------------------------------------------------------------ */

static int l_panel_dispatch(lua_State *ls) {
    const char *cmd = luaL_checkstring(ls, 1);
    bool ok = g_lua_ipc ? ipc_dispatch(g_lua_ipc, cmd) : false;
    lua_pushboolean(ls, ok);
    return 1;
}

static int l_panel_query(lua_State *ls) {
    const char *cmd = luaL_checkstring(ls, 1);
    char *out = NULL;
    if (!g_lua_ipc || !ipc_query(g_lua_ipc, cmd, &out) || !out) {
        lua_pushnil(ls);
        return 1;
    }
    lua_pushstring(ls, out);
    free(out);
    return 1;
}

static int l_panel_log(lua_State *ls) {
    const char *msg = luaL_checkstring(ls, 1);
    fprintf(stderr, "lua: %s\n", msg);
    return 0;
}

static int l_panel_now(lua_State *ls) {
    lua_pushinteger(ls, (lua_Integer)render_now_ms());
    return 1;
}

static const luaL_Reg panel_funcs[] = {
    {"dispatch", l_panel_dispatch},
    {"query",    l_panel_query},
    {"log",      l_panel_log},
    {"now",      l_panel_now},
    {NULL, NULL},
};

static void register_panel(lua_State *ls) {
    luaL_newlib(ls, panel_funcs);
    /* Linux input button codes, so modules don't hard-code magic numbers. */
    lua_pushinteger(ls, 0x110u); lua_setfield(ls, -2, "BTN_LEFT");
    lua_pushinteger(ls, 0x111u); lua_setfield(ls, -2, "BTN_RIGHT");
    lua_pushinteger(ls, 0x112u); lua_setfield(ls, -2, "BTN_MIDDLE");
    lua_setglobal(ls, "panel");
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
    if (L) return true; /* already initialised */

    L = luaL_newstate();
    if (!L) {
        if (err && errlen)
            snprintf(err, errlen, "cannot create Lua state (out of memory?)");
        return false;
    }
    luaL_openlibs(L);
    register_panel(L);

    char dir[1024];
    expand_tilde(dir, sizeof(dir), cfg && cfg->lua_dir[0] ? cfg->lua_dir : "");
    bool found = false;
    if (dir[0] && dir_exists(dir)) { add_to_path(L, dir); found = true; }
    /* Installed modules (make install) and project modules (running from a
     * source checkout) are always available as fallbacks. */
    if (dir_exists("/usr/share/mbar/modules")) {
        add_to_path(L, "/usr/share/mbar/modules");
        found = true;
    }
    if (dir_exists("modules")) { add_to_path(L, "modules"); found = true; }
    if (!found) {
        if (err && errlen)
            snprintf(err, errlen, "Lua module directory not found: %s",
                     dir[0] ? dir : "(no [lua] dir configured, and neither "
                                    "/usr/share/mbar/modules nor ./modules "
                                    "exists)");
        lua_close(L);
        L = NULL;
        return false;
    }
    return true;
}

void lua_widget_shutdown(void) {
    if (L) {
        lua_close(L);
        L = NULL;
    }
}

struct lua_State *lua_widget_state(void) { return L; }

/* ------------------------------------------------------------------ */
/* Widget ops                                                          */
/* ------------------------------------------------------------------ */

static void lw_log(const LuaWidgetData *d, const char *what, const char *err) {
    fprintf(stderr, "[lua] widget '%s': %s: %s\n", d->name, what,
            err && *err ? err : "error");
}

/* Push the opts table rebuilt from [widget.lua.<name>] config keys. */
static void push_opts(lua_State *ls, const LuaWidgetData *d) {
    const char *keys[LUA_MAX_OPTS];
    const char *vals[LUA_MAX_OPTS];
    lua_newtable(ls);
    int n = config_widget_keys(d->cfg, d->opt_type, keys, vals, LUA_MAX_OPTS);
    if (n < 0) n = 0;
    for (int i = 0; i < n; i++) {
        lua_pushstring(ls, vals[i] ? vals[i] : "");
        lua_setfield(ls, -2, keys[i]);
    }
}

/* Call M.text(opts); cache the result in d->text. */
static void refresh_text(LuaWidgetData *d) {
    if (d->broken) { d->text[0] = '\0'; return; }
    lua_State *ls = L;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, d->ref);
    lua_getfield(ls, -1, "text");
    if (!lua_isfunction(ls, -1)) {
        lua_pop(ls, 2);
        lw_log(d, "text", "missing or not a function");
        d->broken = true;
        d->text[0] = '\0';
        return;
    }
    push_opts(ls, d);
    if (lua_pcall(ls, 1, 1, 0) != LUA_OK) {
        const char *err = lua_tostring(ls, -1);
        lua_pop(ls, 2);
        lw_log(d, "text", err);
        d->broken = true;
        d->text[0] = '\0';
        return;
    }
    if (lua_isstring(ls, -1)) {
        lua_tostring(ls, -1);
        snprintf(d->text, sizeof(d->text), "%s", lua_tostring(ls, -1));
    } else {
        lw_log(d, "text", "did not return a string");
        d->broken = true;
        d->text[0] = '\0';
    }
    lua_pop(ls, 2); /* result + module table */
}

/* Call M.dropdown(opts) and cache {width, height, lines}. */
static void refresh_dropdown(LuaWidgetData *d) {
    d->has_dd = false;
    d->dd_known = true;
    d->dd_nlines = 0;
    if (d->broken || d->ref == LUA_NOREF) return;
    lua_State *ls = L;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, d->ref);
    lua_getfield(ls, -1, "dropdown");
    if (!lua_isfunction(ls, -1)) { lua_pop(ls, 2); return; }
    push_opts(ls, d);
    if (lua_pcall(ls, 1, 1, 0) != LUA_OK) {
        const char *err = lua_tostring(ls, -1);
        lua_pop(ls, 2);
        lw_log(d, "dropdown", err);
        return; /* keep the widget alive; just no drop-down */
    }
    if (lua_istable(ls, -1)) {
        int w = 0, h = 0;
        lua_getfield(ls, -1, "width");
        if (lua_isnumber(ls, -1)) w = (int)lua_tointeger(ls, -1);
        lua_pop(ls, 1);
        lua_getfield(ls, -1, "height");
        if (lua_isnumber(ls, -1)) h = (int)lua_tointeger(ls, -1);
        lua_pop(ls, 1);
        lua_getfield(ls, -1, "lines");
        if (lua_istable(ls, -1)) {
            lua_pushnil(ls);
            while (lua_next(ls, -2)) {
                if (lua_isstring(ls, -1) && d->dd_nlines < LUA_DROPDOWN_MAX)
                    snprintf(d->dd_lines[d->dd_nlines++],
                             LUA_DROPDOWN_LINE, "%s", lua_tostring(ls, -1));
                lua_pop(ls, 1); /* value; keep key for lua_next */
            }
        }
        lua_pop(ls, 1); /* lines field */
        if (w > 0 && h > 0 && d->dd_nlines > 0) {
            d->dd_w = w;
            d->dd_h = h;
            d->has_dd = true;
        }
    }
    lua_pop(ls, 2); /* result + module table */
}

static int lw_measure_op(struct Widget *w, int h) {
    (void)h;
    LuaWidgetData *d = w->data;
    if (!d->text[0]) refresh_text(d);
    PangoLayout *layout = bar_layout(w->bar);
    pango_layout_set_font_description(layout, bar_font(w->bar));
    pango_layout_set_width(layout, -1);
    pango_layout_set_text(layout, d->text, -1);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    return pw + d->padding * 2;
}

static void lw_draw(struct Widget *w, cairo_t *cr, int x, int y, int h) {
    LuaWidgetData *d = w->data;
    if (!d->text[0]) refresh_text(d);
    PangoLayout *layout = bar_layout(w->bar);
    pango_layout_set_font_description(layout, bar_font(w->bar));
    draw_text(cr, layout, d->text, x + d->padding, y,
              w->width - d->padding * 2, h, d->fg, false);
}

static bool lw_click(struct Widget *w, uint32_t button, int x, int y) {
    LuaWidgetData *d = w->data;
    if (d->broken || d->ref == LUA_NOREF) return false;
    lua_State *ls = L;
    bool handled = false;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, d->ref);
    lua_getfield(ls, -1, "click");
    if (lua_isfunction(ls, -1)) {
        lua_pushinteger(ls, (lua_Integer)button);
        lua_pushinteger(ls, x);
        lua_pushinteger(ls, y);
        push_opts(ls, d);
        if (lua_pcall(ls, 4, 1, 0) != LUA_OK) {
            const char *err = lua_tostring(ls, -1);
            lua_pop(ls, 2);
            lw_log(d, "click", err);
            d->broken = true;
            return false;
        }
        handled = lua_toboolean(ls, -1);
        lua_pop(ls, 2); /* result + module table */
        if (handled) {
            refresh_text(d);
            bar_redraw(w->bar);
            return true;
        }
    } else {
        lua_pop(ls, 2);
    }
    /* No click handler (or it declined): a widget with M.dropdown() behaves
     * like the built-in clock — clicking toggles its drop-down. */
    if (!d->dd_known) { refresh_dropdown(d); d->dd_known = true; }
    if (d->has_dd) { bar_dropdown_toggle(w->bar, w); return true; }
    return false;
}

static void lw_scroll(struct Widget *w, int axis, int delta) {
    (void)axis;
    LuaWidgetData *d = w->data;
    if (d->broken || d->ref == LUA_NOREF) return;
    lua_State *ls = L;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, d->ref);
    lua_getfield(ls, -1, "scroll");
    if (!lua_isfunction(ls, -1)) { lua_pop(ls, 2); return; }
    lua_pushinteger(ls, delta);
    push_opts(ls, d);
    if (lua_pcall(ls, 2, 0, 0) != LUA_OK) {
        const char *err = lua_tostring(ls, -1);
        lua_pop(ls, 2);
        lw_log(d, "scroll", err);
        d->broken = true;
    } else {
        lua_pop(ls, 1); /* module table */
        refresh_text(d);
        bar_redraw(w->bar);
    }
}

static void lw_tick(struct Widget *w, long long now_ms) {
    LuaWidgetData *d = w->data;
    if (d->broken) return;
    refresh_text(d);
    w->next_tick = now_ms + d->tick_ms;
}

static void lw_dd_size(struct Widget *w, int *width, int *height) {
    LuaWidgetData *d = w->data;
    refresh_dropdown(d);
    *width = d->has_dd ? d->dd_w : 0;
    *height = d->has_dd ? d->dd_h : 0;
}

static void lw_dd_draw(struct Widget *w, cairo_t *cr, int width, int height) {
    LuaWidgetData *d = w->data;
    if (!d->has_dd) return;
    double r, g, b, a;
    if (parse_color("#201b14f2", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, 0, 0, width, height, 10);
        cairo_fill(cr);
    }
    PangoLayout *layout = bar_layout(w->bar);
    int line_h = height / (d->dd_nlines > 0 ? d->dd_nlines : 1);
    for (int i = 0; i < d->dd_nlines; i++)
        draw_text(cr, layout, d->dd_lines[i], 10, i * line_h,
                  width - 20, line_h, "#d4d4d4", false);
}

static bool lw_dd_click(struct Widget *w, uint32_t button, int x, int y) {
    (void)w; (void)button; (void)x; (void)y;
    return true; /* rows are informational for now */
}

static void lw_destroy(struct Widget *w) {
    LuaWidgetData *d = w->data;
    if (!d) return;
    if (d->ref != LUA_NOREF && L) luaL_unref(L, LUA_REGISTRYINDEX, d->ref);
    free(d);
}

/* ------------------------------------------------------------------ */
/* Module loading / creation                                           */
/* ------------------------------------------------------------------ */

static bool load_module(LuaWidgetData *d, char *err, size_t errlen) {
    lua_State *ls = L;
    char modname[LUA_WIDGET_NAME_MAX + 8];
    snprintf(modname, sizeof(modname), "%s", d->name);
    for (char *p = modname; *p; p++) if (*p == '-') *p = '_';

    lua_getglobal(ls, "require");
    lua_pushstring(ls, modname);
    if (lua_pcall(ls, 1, 1, 0) != LUA_OK) {
        const char *e = lua_tostring(ls, -1);
        lua_pop(ls, 1);
        if (err && errlen)
            snprintf(err, errlen, "cannot load module '%s': %s", modname,
                     e ? e : "unknown error");
        return false;
    }
    if (!lua_istable(ls, -1)) {
        lua_pop(ls, 1);
        if (err && errlen)
            snprintf(err, errlen, "module '%s' did not return a table",
                     modname);
        return false;
    }
    d->ref = luaL_ref(ls, LUA_REGISTRYINDEX);
    return true;
}

struct Widget *lua_widget_create(struct Bar *bar, const Config *cfg,
                                 const char *name) {
    if (!name || !name[0]) return NULL;
    char init_err[256] = "";
    if (!L && !lua_widget_init(cfg, init_err, sizeof(init_err))) {
        fprintf(stderr, "[lua] widget '%s': %s\n", name, init_err);
        return NULL;
    }

    LuaWidgetData *d = calloc(1, sizeof(*d));
    struct Widget *w = calloc(1, sizeof(*w));
    if (!d || !w) { free(d); free(w); return NULL; }

    snprintf(d->name, sizeof(d->name), "%s", name);
    snprintf(d->opt_type, sizeof(d->opt_type), "lua.%s", name);
    d->bar = bar;
    d->cfg = cfg;
    d->ref = LUA_NOREF;
    d->tick_ms = 1000;
    d->padding = 10;
    snprintf(d->fg, sizeof(d->fg), "%s",
             widget_opt_str(cfg, d->opt_type, "fg", "#d4d4d4"));
    d->padding = widget_opt_int(cfg, d->opt_type, "padding", 10);

    char err[256] = "";
    if (!load_module(d, err, sizeof(err))) {
        fprintf(stderr, "[lua] widget '%s': %s\n", name, err);
        free(d); free(w);
        return NULL;
    }

    lua_State *ls = L;

    /* M.init(opts) — optional, called once. */
    lua_rawgeti(ls, LUA_REGISTRYINDEX, d->ref);
    lua_getfield(ls, -1, "init");
    if (lua_isfunction(ls, -1)) {
        push_opts(ls, d);
        if (lua_pcall(ls, 1, 0, 0) != LUA_OK) {
            const char *e = lua_tostring(ls, -1);
            lua_pop(ls, 2);
            fprintf(stderr, "[lua] widget '%s': init: %s\n", name,
                    e ? e : "error");
            d->broken = true;
        } else {
            lua_pop(ls, 1); /* module table */
        }
    } else {
        lua_pop(ls, 2);
    }

    /* M.tick_ms() — optional, evaluated once, clamped to 100..60000. */
    lua_rawgeti(ls, LUA_REGISTRYINDEX, d->ref);
    lua_getfield(ls, -1, "tick_ms");
    if (lua_isfunction(ls, -1)) {
        if (lua_pcall(ls, 0, 1, 0) == LUA_OK && lua_isnumber(ls, -1)) {
            int t = (int)lua_tointeger(ls, -1);
            if (t < 100) t = 100;
            if (t > 60000) t = 60000;
            d->tick_ms = t;
        }
        lua_pop(ls, 1);
    }
    lua_pop(ls, 1); /* module table */

    snprintf(w->name, sizeof(w->name), "lua:%s", name);
    w->bar = bar;
    w->data = d;
    w->next_tick = render_now_ms() + d->tick_ms;

    static const struct WidgetOps ops = {
        .measure = lw_measure_op,
        .draw = lw_draw,
        .click = lw_click,
        .scroll = lw_scroll,
        .tick = lw_tick,
        .dropdown_size = lw_dd_size,
        .dropdown_draw = lw_dd_draw,
        .dropdown_click = lw_dd_click,
        .destroy = lw_destroy,
    };
    w->ops = &ops;
    return w;
}