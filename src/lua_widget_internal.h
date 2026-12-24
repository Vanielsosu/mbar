/* lua_widget_internal.h — shared state between lua_widget.c (widget,
 * styling, dropdown, module lifecycle, mbar.subscribe/publish) and
 * lua_children.c (panel.exec, panel.watch, panel.exec_async child-process
 * plumbing).
 *
 * Phase 3: the former globals (L, g_widgets, g_nwidgets, g_current) are gone.
 * All host state lives in a single LuaHost owned by lua_widget.c; each widget
 * has a LuaWidgetCtx and every C function exposed to Lua is a closure with
 * the widget's ctx as its upvalue, so module callbacks always know their
 * owning widget without any "current widget" global. */
#ifndef LUA_WIDGET_INTERNAL_H
#define LUA_WIDGET_INTERNAL_H

#include <poll.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include <lua.h>

#include "config.h"
#include "core/bytebuf.h"
#include "core/statebus.h"
#include "lua_widget.h"

struct Bar;
struct Widget;

#define LUA_WIDGET_NAME_MAX 64
#define LUA_OPT_TYPE_MAX    96
#define LUA_DROPDOWN_LINE   128
#define LUA_DD_TITLE_H      30   /* title/header row height (interactive dd) */
#define LUA_DD_ITEM_H       26   /* clickable row height */
#define LUA_DD_SEP_H        8    /* separator row height */
#define LUA_EXEC_MAX        (64 * 1024) /* panel.exec stdout cap */
#define LUA_WATCH_BUF       512  /* partial-line buffer per watch */
#define LUA_WATCH_RESPAWN_MS 2000 /* respawn delay after the child exits */

/* One dropdown row: interactive items and legacy plain lines share this
 * dynamic vector (ref = LUA_NOREF for static/non-clickable rows, sep = true
 * for separator rows). */
typedef struct {
    char label[LUA_DROPDOWN_LINE];
    char icon[64];         /* optional icon name, "" = none */
    int ref;               /* luaL_ref of the callback, or LUA_NOREF */
    bool sep;              /* true = separator row (no callback) */
} LuaDDItem;

/* One widget subscription attached to a SharedWatch. */
typedef struct {
    struct LuaWidgetData *owner;
    int cb_ref;            /* luaL_ref of the Lua callback, or LUA_NOREF */
} SharedWatchSub;

/* One deduplicated panel.watch() OS child process pooled on LuaHost, keyed by
 * exact `cmd` string and shared across all widgets watching the same command. */
typedef struct {
    char *cmd;             /* strdup of the command string (pool key) */
    int fd;                /* read end of the stdout pipe, -1 when dead */
    pid_t pid;             /* child pid (SIGCHLD is SIG_IGN: auto-reaped) */
    char buf[LUA_WATCH_BUF]; /* partial line not yet terminated by '\n' */
    size_t len;            /* bytes in buf */
    long long respawn_at;  /* render_now_ms() when a dead watch respawns */
    SharedWatchSub *subs;  /* attached widget subscribers (dynamic array) */
    int nsubs;
    int subs_cap;
    bool in_drain;         /* true while lw_watch_drain() is fanning out */
    bool dead_pending;     /* true when last sub detached during drain */
} SharedWatch;

/* One pending panel.exec_async() job per widget: `/bin/sh -c cmd` with
 * stdout accumulated into a heap-grown ByteBuf; the callback fires once at
 * EOF (output capped at LUA_EXEC_MAX bytes). */
typedef struct {
    int fd;                /* read end of the stdout pipe, -1 when finished */
    pid_t pid;             /* child pid (SIGCHLD is SIG_IGN: auto-reaped) */
    int ref;               /* luaL_ref of the Lua callback, or LUA_NOREF */
    char *cmd;             /* strdup of the command string */
    ByteBuf out;           /* accumulated stdout (heap-grown, capped) */
} LuaExecAsync;

/* One mbar.subscribe(topic, fn) registration per widget. */
typedef struct {
    char *topic;           /* strdup of the topic name */
    uint32_t bit;          /* STATEBUS_TOPIC_* bit, or 0 for custom topics */
    int ref;               /* luaL_ref of the callback */
} LuaSub;

typedef struct LuaWidgetData LuaWidgetData;

/* Per-widget context bound as the upvalue of every panel.* and mbar.* closure. */
typedef struct LuaWidgetCtx {
    LuaWidgetData *data;
} LuaWidgetCtx;

struct LuaWidgetData {
    struct Bar *bar;
    const Config *cfg;
    char name[LUA_WIDGET_NAME_MAX];
    char opt_type[LUA_OPT_TYPE_MAX];
    int ref;            /* registry reference to the module table */
    int env_ref;        /* registry reference to the widget environment table */
    int opts_ref;       /* registry reference to the cached opts table */
    LuaWidgetCtx ctx;   /* upvalue object for this widget's closures */
    bool refreshing;    /* re-entrancy guard for refresh_text() */
    int tick_ms;
    char fg[32];
    char bg[32];        /* optional static [widget.lua.<name>] bg */
    char fg_style[32];  /* dynamic [widget.lua.<name>] fg from M.text() table */
    char bg_style[32];  /* dynamic bg from M.text() table (pill fill) */
    int bg_radius;      /* pill corner radius for dynamic bg */
    int bg_margin_x;    /* pill horizontal inset from the widget slot */
    int bg_margin_y;    /* pill vertical inset from the bar height */
    int padding;
    int icon_size;      /* M.icon() icon size (default 16) */
    int spacing;        /* gap between icon and text (default 4) */
    char icon[64];      /* cached M.icon() result (icon file name), "" = none */
    char text[256];     /* cached M.text() result */
    bool broken;        /* module errored: placeholder shown, retry scheduled */
    int fail_count;     /* consecutive failures, drives the retry backoff */
    long long retry_at; /* render_now_ms() when the next reload attempt is due */
    /* dropdown (filled from M.dropdown()) */
    bool has_dd;
    bool dd_known;
    bool dd_interactive;/* true = items style, false = legacy lines style */
    int dd_w, dd_h;
    char dd_title[LUA_DROPDOWN_LINE];
    LuaDDItem *dd_items; /* unified dynamic row vector (items or lines) */
    int dd_nitems;
    int dd_items_cap;
    int dd_hover;              /* hovered clickable row, -1 = none */
    char dd_hover_bg[32];      /* row hover fill ([widget.lua.<name>] hover_bg) */
    /* panel.exec_async() jobs (dynamic array, no fixed cap) */
    LuaExecAsync *execs;
    int nexecs;
    int execs_cap;
    /* mbar.subscribe() registrations (dynamic array) */
    LuaSub *subs;
    int nsubs;
    int subs_cap;
    struct Widget *widget;     /* owning bar widget, for bar_redraw() */
};

/* Host state owned by lua_widget.c (single instance, no extern globals). */
typedef struct LuaHost {
    lua_State *L;
    LuaWidgetData **widgets; /* live widgets (dynamic array) */
    int nwidgets;
    int widgets_cap;
    SharedWatch **shared_watches; /* deduplicated panel.watch() pool */
    int nshared_watches;
    int shared_watches_cap;
    const IpcMonitor *monitors; /* borrowed compositor monitor snapshot */
    int monitor_count;
    StateBus *bus;           /* optional StateBus for mbar.subscribe() */
    int bus_sub;             /* StateBus subscription id, 0 = none */
    bool publishing_lua;     /* true while mbar.publish() fans out */
} LuaHost;

LuaHost *lua_host(void);

/* Upvalue-bound context of a panel.* / mbar.* C closure. */
static inline LuaWidgetData *lw_ctx_data(lua_State *ls) {
    LuaWidgetCtx *ctx = (LuaWidgetCtx *)lua_touserdata(ls, lua_upvalueindex(1));
    return ctx ? ctx->data : NULL;
}

/* Shared helpers defined in lua_widget.c. */
void lw_log(const LuaWidgetData *d, const char *what, const char *err);
bool refresh_text(LuaWidgetData *d);

/* panel.* child-process C functions implemented in lua_children.c. They are
 * closures with the owning LuaWidgetCtx as upvalue 1. */
int l_panel_exec(lua_State *ls);
int l_panel_watch(lua_State *ls);
int l_panel_exec_async(lua_State *ls);

/* Detach d's panel.watch() subscriptions and stop its panel.exec_async() jobs. */
void lua_children_stop(LuaWidgetData *d);

/* Stop and free any remaining shared watches and pool storage on shutdown. */
void lua_children_shutdown(void);

/* Count of currently pollable watch/exec_async pipes (for sizing pollfd). */
int lua_widget_watch_fd_count(void);

#endif
