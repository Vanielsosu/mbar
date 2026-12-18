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
#include <poll.h>
#include <stdbool.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

#include "bar.h"
#include "icon.h"
#include "ipc.h"
#include "render.h"
#include "widget.h"
#include "widgets/widget_int.h"

#include "lua_widget_internal.h"

lua_State *L = NULL;
static Ipc *g_lua_ipc = NULL;
void refresh_text(LuaWidgetData *d); /* defined with the widget ops */
static bool load_module(LuaWidgetData *d, char *err, size_t errlen);
static void lw_retry(LuaWidgetData *d, struct Widget *w, long long now_ms);
static void lw_fail(LuaWidgetData *d, const char *what, const char *err);
/* Live widgets, so the main loop can map a ready watch pipe fd back to its
 * owner. Widgets register on create and unregister on destroy. */
/* Live widgets, grown dynamically (no fixed widget-count cap). */
LuaWidgetData **g_widgets = NULL;
int g_nwidgets = 0;
static int g_widgets_cap = 0;
/* The widget whose module function is currently on the Lua stack: panel.watch()
 * registers its pipe against this widget. Set around every Lua call into a
 * module (init/text/icon/dropdown/click/scroll/dropdown item callbacks) and
 * watch callbacks; NULL outside those calls. */
LuaWidgetData *g_current = NULL;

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
    log_warn("lua: %s\n", msg);
    return 0;
}

static int l_panel_now(lua_State *ls) {
    lua_pushinteger(ls, (lua_Integer)render_now_ms());
    return 1;
}

static const luaL_Reg panel_funcs[] = {
    {"dispatch", l_panel_dispatch},
    {"query",    l_panel_query},
    {"exec",     l_panel_exec},
    {"log",      l_panel_log},
    {"now",      l_panel_now},
    {"watch",    l_panel_watch},
    {"exec_async", l_panel_exec_async},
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

long lua_widget_memory_kb(void) {
    if (!L) return 0;
    return (long)lua_gc(L, LUA_GCCOUNT, 0);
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

static void refresh_icon(LuaWidgetData *d);

/* Call M.text(opts); cache the result in d->text. */
void refresh_text(LuaWidgetData *d) {
    if (d->broken) { d->text[0] = '\0'; return; }
    d->fg_style[0] = '\0';
    d->bg_style[0] = '\0';
    lua_State *ls = L;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, d->ref);
    lua_getfield(ls, -1, "text");
    if (!lua_isfunction(ls, -1)) {
        lua_pop(ls, 2);
        lw_fail(d, "text", "missing or not a function");
        d->text[0] = '\0';
        return;
    }
    push_opts(ls, d);
    g_current = d;
    int rc = lua_pcall(ls, 1, 1, 0);
    g_current = NULL;
    if (rc != LUA_OK) {
        const char *err = lua_tostring(ls, -1);
        lua_pop(ls, 2);
        lw_fail(d, "text", err);
        d->text[0] = '\0';
        return;
    }
    bool got_text = false;
    if (lua_isstring(ls, -1)) {
        snprintf(d->text, sizeof(d->text), "%s", lua_tostring(ls, -1));
        got_text = true;
    } else if (lua_istable(ls, -1)) {
        /* Dynamic styling: return { text = "...", fg = "#rrggbb[aa]",
         * bg = "#rrggbb[aa]" }.  fg/bg are optional; text may be "". */
        lua_getfield(ls, -1, "text");
        if (lua_isstring(ls, -1)) {
            snprintf(d->text, sizeof(d->text), "%s", lua_tostring(ls, -1));
            got_text = true;
        }
        lua_pop(ls, 1);
        lua_getfield(ls, -1, "fg");
        if (lua_isstring(ls, -1)) {
            const char *f = lua_tostring(ls, -1);
            double r, g, b, a;
            if (f && parse_color(f, &r, &g, &b, &a))
                snprintf(d->fg_style, sizeof(d->fg_style), "%s", f);
        }
        lua_pop(ls, 1);
        lua_getfield(ls, -1, "bg");
        if (lua_isstring(ls, -1)) {
            const char *f = lua_tostring(ls, -1);
            double r, g, b, a;
            if (f && parse_color(f, &r, &g, &b, &a))
                snprintf(d->bg_style, sizeof(d->bg_style), "%s", f);
        }
        lua_pop(ls, 1);
    }
    if (!got_text) {
        lw_fail(d, "text", "did not return a string or {text=...} table");
        d->text[0] = '\0';
    }
    if (got_text) {
        d->broken = false;
        d->fail_count = 0;
        d->retry_at = 0;
    }
    lua_pop(ls, 2); /* result + module table */
    refresh_icon(d);
}

/* Call M.icon(opts); cache the icon file name in d->icon. */
static void refresh_icon(LuaWidgetData *d) {
    d->icon[0] = '\0';
    if (d->broken) return;
    lua_State *ls = L;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, d->ref);
    lua_getfield(ls, -1, "icon");
    if (!lua_isfunction(ls, -1)) {
        lua_pop(ls, 2);
        return;
    }
    push_opts(ls, d);
    g_current = d;
    int rc = lua_pcall(ls, 1, 1, 0);
    g_current = NULL;
    if (rc != LUA_OK) {
        const char *err = lua_tostring(ls, -1);
        lua_pop(ls, 2);
        lw_log(d, "icon", err);
        return;
    }
    if (lua_isstring(ls, -1)) {
        const char *s = lua_tostring(ls, -1);
        if (s && s[0]) snprintf(d->icon, sizeof(d->icon), "%s", s);
    }
    lua_pop(ls, 2); /* result + module table */
}

static int lw_icon_width(LuaWidgetData *d) {
    if (!d->icon[0]) return 0;
    int isz = d->icon_size > 0 ? d->icon_size : 16;
    if (!icon_named(d->icon, isz)) return 0;
    return isz + (d->text[0] ? d->spacing : 0);
}

/* Release every cached dropdown item callback reference. */
static void dd_unref_items(LuaWidgetData *d) {
    for (int i = 0; i < d->dd_nitems; i++) {
        if (d->dd_item[i].ref != LUA_NOREF && L)
            luaL_unref(L, LUA_REGISTRYINDEX, d->dd_item[i].ref);
        d->dd_item[i].ref = LUA_NOREF;
    }
    d->dd_nitems = 0;
}

/* Call M.dropdown(opts) and cache {width, height, title, lines|items}.
 * Old style (`lines`) renders as before (non-clickable). New style (`items`)
 * caches clickable rows; each callback is stored with luaL_ref() and the
 * previous references are released first, so nothing leaks on refresh. */
static void refresh_dropdown(LuaWidgetData *d) {
    dd_unref_items(d);
    d->has_dd = false;
    d->dd_known = true;
    d->dd_items = false;
    d->dd_nlines = 0;
    d->dd_title[0] = '\0';
    d->dd_hover = -1; /* rows are rebuilt below; drop any old hover row */
    if (d->broken || d->ref == LUA_NOREF) return;
    lua_State *ls = L;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, d->ref);
    lua_getfield(ls, -1, "dropdown");
    if (!lua_isfunction(ls, -1)) { lua_pop(ls, 2); return; }
    push_opts(ls, d);
    g_current = d;
    int rc = lua_pcall(ls, 1, 1, 0);
    g_current = NULL;
    if (rc != LUA_OK) {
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
        lua_getfield(ls, -1, "title");
        if (lua_isstring(ls, -1))
            snprintf(d->dd_title, sizeof(d->dd_title), "%s",
                     lua_tostring(ls, -1));
        lua_pop(ls, 1);

        /* Interactive rows: items = { {sep=true} | {label=..., callback=} } */
        lua_getfield(ls, -1, "items");
        if (lua_istable(ls, -1)) {
            d->dd_items = true;
            lua_pushnil(ls);
            while (lua_next(ls, -2)) {
                if (lua_istable(ls, -1) && d->dd_nitems < LUA_DROPDOWN_MAX) {
                    LuaDDItem *it = &d->dd_item[d->dd_nitems];
                    it->label[0] = '\0';
                    it->icon[0] = '\0';
                    it->ref = LUA_NOREF;
                    it->sep = false;
                    lua_getfield(ls, -1, "sep");
                    it->sep = lua_toboolean(ls, -1);
                    lua_pop(ls, 1);
                    lua_getfield(ls, -1, "label");
                    if (lua_isstring(ls, -1))
                        snprintf(it->label, sizeof(it->label), "%s",
                                 lua_tostring(ls, -1));
                    lua_pop(ls, 1);
                    lua_getfield(ls, -1, "icon");
                    if (lua_isstring(ls, -1))
                        snprintf(it->icon, sizeof(it->icon), "%s",
                                 lua_tostring(ls, -1));
                    lua_pop(ls, 1);
                    if (!it->sep) {
                        lua_getfield(ls, -1, "callback");
                        if (lua_isfunction(ls, -1))
                            it->ref = luaL_ref(ls, LUA_REGISTRYINDEX);
                        else
                            lua_pop(ls, 1);
                    }
                    d->dd_nitems++;
                }
                lua_pop(ls, 1); /* value; keep key for lua_next */
            }
            lua_pop(ls, 1); /* items field */
        } else {
            lua_pop(ls, 1); /* items field (nil) */
            /* Legacy style: lines = { "text", ... } */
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
        }

        if (w > 0 && d->dd_items) {
            /* Interactive height is derived from the rows unless given. */
            if (h <= 0) {
                h = (d->dd_title[0] ? LUA_DD_TITLE_H : 0) +
                    d->dd_nitems * LUA_DD_ITEM_H;
                if (h < 40) h = 40;
            }
            d->dd_w = w;
            d->dd_h = h;
            d->has_dd = d->dd_nitems > 0;
        } else if (w > 0 && h > 0 && d->dd_nlines > 0) {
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
    if (!d->text[0] && !d->broken) refresh_text(d);
    char ph[64];
    const char *txt = d->text;
    if (!txt[0] && d->broken) {
        snprintf(ph, sizeof(ph), "!%.56s", d->name);
        txt = ph;
    }
    PangoLayout *layout = bar_layout(w->bar);
    pango_layout_set_font_description(layout, bar_font(w->bar));
    pango_layout_set_width(layout, -1);
    pango_layout_set_text(layout, txt, -1);
    int pw = 0, ph2 = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph2);
    return lw_icon_width(d) + pw + d->padding * 2;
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
    if (d->bg_style[0]) {
        double r, g, b, a;
        if (parse_color(d->bg_style, &r, &g, &b, &a)) {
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
    int tx = x + d->padding;
    if (iw > 0) {
        int isz = d->icon_size > 0 ? d->icon_size : 16;
        icon_draw(cr, d->icon, isz, tx, y + (h - isz) / 2, fg);
        tx += iw;
    }
    draw_text(cr, layout, txt, tx, y, w->width - d->padding * 2 - iw, h,
              fg, false);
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
        g_current = d;
        int rc = lua_pcall(ls, 4, 1, 0);
        g_current = NULL;
        if (rc != LUA_OK) {
            const char *err = lua_tostring(ls, -1);
            lua_pop(ls, 2);
            lw_fail(d, "click", err);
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
    /* Opening the drop-down always re-fetches M.dropdown() so device lists
     * and volume labels are current; the dd_known flag only avoids a second
     * refresh within the same open (lw_dd_size refreshes as before). */
    refresh_dropdown(d);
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
    g_current = d;
    int rc = lua_pcall(ls, 2, 0, 0);
    g_current = NULL;
    if (rc != LUA_OK) {
        const char *err = lua_tostring(ls, -1);
        lua_pop(ls, 2);
        lw_fail(d, "scroll", err);
    } else {
        lua_pop(ls, 1); /* module table */
        refresh_text(d);
        bar_redraw(w->bar);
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
    refresh_text(d);
    w->next_tick = d->broken ? d->retry_at : now_ms + d->tick_ms;
}

static void lw_dd_size(struct Widget *w, int *width, int *height) {
    LuaWidgetData *d = w->data;
    refresh_dropdown(d);
    *width = d->has_dd ? d->dd_w : 0;
    *height = d->has_dd ? d->dd_h : 0;
}

/* Row index under drop-down-local (x, y), or -1 for the title header,
 * separator rows and coordinates outside the drop-down. Shared by the draw
 * loop, lw_dd_click and lw_dd_motion so hover and click agree exactly. */
static int lw_dd_row_at(const LuaWidgetData *d, int x, int y) {
    if (!d->has_dd || !d->dd_items) return -1;
    if (x < 0 || x >= d->dd_w || y < 0 || y >= d->dd_h) return -1;
    int ry = d->dd_title[0] ? LUA_DD_TITLE_H : 0;
    if (y < ry) return -1;
    for (int i = 0; i < d->dd_nitems; i++) {
        int h = d->dd_item[i].sep ? LUA_DD_SEP_H : LUA_DD_ITEM_H;
        if (y < ry + h) return d->dd_item[i].sep ? -1 : i;
        ry += h;
    }
    return -1;
}

static void lw_dd_motion(Widget *w, int x, int y) {
    LuaWidgetData *d = w->data;
    int row = (x < 0 || y < 0) ? -1 : lw_dd_row_at(d, x, y);
    /* Only rows with a callback are highlighted/clickable. */
    if (row >= 0 && (d->dd_item[row].sep || d->dd_item[row].ref == LUA_NOREF))
        row = -1;
    d->dd_hover = row;
}

static void lw_dd_close(Widget *w) {
    LuaWidgetData *d = w->data;
    if (d) d->dd_hover = -1;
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
    pango_layout_set_font_description(layout, bar_font(w->bar));

    if (!d->dd_items) {
        /* Legacy style: plain non-clickable lines. */
        int line_h = height / (d->dd_nlines > 0 ? d->dd_nlines : 1);
        for (int i = 0; i < d->dd_nlines; i++)
            draw_text(cr, layout, d->dd_lines[i], 10, i * line_h,
                      width - 20, line_h, "#d4d4d4", false);
        return;
    }

    /* Interactive style: optional title header, then rows. */
    int y = 0;
    if (d->dd_title[0]) {
        draw_text(cr, layout, d->dd_title, 12, 0, width - 24, LUA_DD_TITLE_H,
                  "#83e0f2", false);
        y = LUA_DD_TITLE_H;
    }
    for (int i = 0; i < d->dd_nitems; i++) {
        const LuaDDItem *it = &d->dd_item[i];
        if (it->sep) {
            if (parse_color("#333333ff", &r, &g, &b, &a)) {
                cairo_set_source_rgba(cr, r, g, b, a);
                cairo_rectangle(cr, 12, y + LUA_DD_SEP_H / 2.0,
                                width - 24, 1);
                cairo_fill(cr);
            }
            y += LUA_DD_SEP_H;
            continue;
        }
        /* Hover highlight behind the clickable row under the pointer. */
        if (i == d->dd_hover && it->ref != LUA_NOREF && width > 16 &&
            parse_color(d->dd_hover_bg, &r, &g, &b, &a)) {
            cairo_set_source_rgba(cr, r, g, b, a);
            draw_rounded_rect(cr, 8, y + 1, width - 16, LUA_DD_ITEM_H - 2, 6);
            cairo_fill(cr);
        }
        if (it->icon[0]) {
            int isz = 16;
            icon_draw(cr, it->icon, isz, 12,
                      y + (LUA_DD_ITEM_H - isz) / 2, "#d4d4d4");
            draw_text(cr, layout, it->label, 12 + isz + 8, y,
                      width - (12 + isz + 8) - 12, LUA_DD_ITEM_H,
                      "#d4d4d4", false);
        } else {
            draw_text(cr, layout, it->label, 12, y, width - 24, LUA_DD_ITEM_H,
                      "#d4d4d4", false);
        }
        y += LUA_DD_ITEM_H;
    }
}

static bool lw_dd_click(struct Widget *w, uint32_t button, int x, int y) {
    LuaWidgetData *d = w->data;
    (void)button;
    if (!d->has_dd || !d->dd_items) return true; /* legacy rows: informational */

    /* Same geometry as lw_dd_draw / lw_dd_motion: title header, then
     * rows/separators. */
    int row = lw_dd_row_at(d, x, y);
    if (row < 0 || row >= d->dd_nitems) return true;
    const LuaDDItem *it = &d->dd_item[row];
    if (it->sep || it->ref == LUA_NOREF || !L) return true;
    lua_State *ls = L;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, it->ref);
    push_opts(ls, d);
    g_current = d;
    int rc = lua_pcall(ls, 1, 0, 0);
    g_current = NULL;
    if (rc != LUA_OK) {
        const char *err = lua_tostring(ls, -1);
        lua_pop(ls, 1);
        lw_fail(d, "dropdown callback", err);
        return true; /* keep the menu alive; retry reload on the next tick */
    }
    /* Re-fetch the menu so device lists/volume labels refresh live, and
     * refresh the bar text too: dropdown actions (e.g. volume +5%) change
     * the value M.text() reports, and the bar should update immediately. */
    refresh_text(d);
    refresh_dropdown(d);
    bar_redraw(w->bar);
    return true;
}

static void lw_destroy(struct Widget *w) {
    LuaWidgetData *d = w->data;
    if (!d) return;
    /* Unregister from the live-widget table first so the main loop can never
     * hand a freed watch to a Lua callback. */
    for (int i = 0; i < g_nwidgets; i++) {
        if (g_widgets[i] == d) {
            g_widgets[i] = g_widgets[g_nwidgets - 1];
            g_widgets[g_nwidgets - 1] = NULL;
            g_nwidgets--;
            break;
        }
    }
    lua_children_stop(d);
    dd_unref_items(d);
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

/* Module name used by require() (dashes become underscores). */
static void lw_modname(const LuaWidgetData *d, char *out, size_t outlen) {
    snprintf(out, outlen, "%s", d->name);
    for (char *p = out; *p; p++) if (*p == '-') *p = '_';
}

/* Drop package.loaded[name] so a reload re-reads the .lua file from disk. */
static void lw_forget_module(const LuaWidgetData *d) {
    if (!L) return;
    char modname[LUA_WIDGET_NAME_MAX + 8];
    lw_modname(d, modname, sizeof(modname));
    lua_getglobal(L, "package");
    if (!lua_istable(L, -1)) { lua_pop(L, 1); return; }
    lua_getfield(L, -1, "loaded");
    if (lua_istable(L, -1)) {
        lua_pushnil(L);
        lua_setfield(L, -2, modname);
    }
    lua_pop(L, 2);
}

/* Call M.init(opts) and M.tick_ms() for a freshly loaded module. */
static void lw_call_init_and_tick(LuaWidgetData *d) {
    lua_State *ls = L;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, d->ref);
    lua_getfield(ls, -1, "init");
    if (lua_isfunction(ls, -1)) {
        push_opts(ls, d);
        g_current = d;
        int rc = lua_pcall(ls, 1, 0, 0);
        g_current = NULL;
        if (rc != LUA_OK) {
            const char *e = lua_tostring(ls, -1);
            lua_pop(ls, 2);
            lw_fail(d, "init", e);
        } else {
            lua_pop(ls, 1);
        }
    } else {
        lua_pop(ls, 2);
    }

    if (d->broken) return;
    lua_rawgeti(ls, LUA_REGISTRYINDEX, d->ref);
    lua_getfield(ls, -1, "tick_ms");
    if (lua_isfunction(ls, -1)) {
        g_current = d;
        int rc = lua_pcall(ls, 0, 1, 0);
        g_current = NULL;
        if (rc == LUA_OK && lua_isnumber(ls, -1)) {
            int t = (int)lua_tointeger(ls, -1);
            if (t < 100) t = 100;
            if (t > 60000) t = 60000;
            d->tick_ms = t;
        }
        lua_pop(ls, 1);
    }
    lua_pop(ls, 1);
}

/* Reload the module from disk after an error and retry M.text(). If the file
 * is still broken, lw_fail() keeps the backoff running (1s..30s). */
static void lw_retry(LuaWidgetData *d, struct Widget *w, long long now_ms) {
    if (d->ref != LUA_NOREF && L) {
        luaL_unref(L, LUA_REGISTRYINDEX, d->ref);
        d->ref = LUA_NOREF;
    }
    lua_children_stop(d);
    dd_unref_items(d);
    lw_forget_module(d);
    d->has_dd = false;
    d->dd_known = false;
    d->dd_nlines = 0;
    d->dd_nitems = 0;
    d->dd_title[0] = '\0';
    d->dd_hover = -1;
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
    lw_call_init_and_tick(d);
    if (!d->broken) refresh_text(d);
    if (w) {
        if (w->bar) bar_redraw(w->bar);
        w->next_tick = d->broken ? d->retry_at : now_ms + d->tick_ms;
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
    w->next_tick = d->broken ? d->retry_at : render_now_ms() + d->tick_ms;
}

struct Widget *lua_widget_create(struct Bar *bar, const Config *cfg,
                                 const char *name) {
    if (!name || !name[0]) return NULL;
    char init_err[256] = "";
    if (!L && !lua_widget_init(cfg, init_err, sizeof(init_err))) {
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
    d->tick_ms = 1000;
    d->padding = 10;
    snprintf(d->fg, sizeof(d->fg), "%s",
             widget_opt_str(cfg, d->opt_type, "fg", "#d4d4d4"));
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
        .dropdown_close = lw_dd_close,
        .destroy = lw_destroy,
    };
    w->ops = &ops;

    /* Register in the live-widget table so the main loop can map a ready
     * watch pipe fd back to this widget. */
    if (g_nwidgets >= g_widgets_cap) {
        int nc = g_widgets_cap ? g_widgets_cap * 2 : 16;
        LuaWidgetData **ng = realloc(g_widgets, (size_t)nc * sizeof(*ng));
        if (ng) {
            g_widgets = ng;
            g_widgets_cap = nc;
        }
    }
    if (g_nwidgets < g_widgets_cap) {
        g_widgets[g_nwidgets++] = d;
    } else {
        log_warn("[lua] widget '%s': out of memory registering widget; "
                 "panel.watch()/exec_async() polling disabled\n", name);
    }
    return w;
}