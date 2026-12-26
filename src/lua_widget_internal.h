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
#define LUA_DD_ITEM_H       28   /* clickable row height */
#define LUA_DD_SEP_H        9    /* separator row height */
#define LUA_DD_HEADER_H     22   /* card/section header row height */
#define LUA_DD_SLIDER_H     46   /* slider row height (with label) */
#define LUA_DD_SLIDER_SM_H  28   /* compact slider row height (no label) */
#define LUA_DD_ACTION_H     32   /* action_row button strip height */
#define LUA_DD_BTN_MAX      8    /* max buttons in one action_row */
#define LUA_EXEC_MAX        (64 * 1024) /* panel.exec stdout cap */
#define LUA_WATCH_BUF       512  /* partial-line buffer per watch */
#define LUA_WATCH_RESPAWN_MS 2000 /* respawn delay after the child exits */

typedef enum {
    LUA_DD_ROW = 0,
    LUA_DD_SEP,
    LUA_DD_HEADER,
    LUA_DD_SLIDER,
    LUA_DD_IMAGE,
    LUA_DD_ACTION_ROW,
} LuaDDItemKind;

typedef struct {
    char label[64];
    char icon[64];
    int ref;               /* luaL_ref of button callback, or LUA_NOREF */
    bool active;
    bool danger;
    bool disabled;
    /* computed hit rect (content coords, before scroll) */
    int rx, ry, rw, rh;
} LuaDDButton;

typedef struct {
    char title[LUA_DROPDOWN_LINE];
    int x, y, w, h;        /* computed card rect in content coords */
} LuaDDCard;

/* One inline clickable bar control returned in M.text().controls. */
typedef struct {
    char label[32];
    char icon[64];
    int ref;               /* luaL_ref of callback, or LUA_NOREF */
    bool left;             /* true = before label/icon, false = after */
    int x0, w;             /* widget-local hit rect computed in measure/draw */
} LuaBarControl;

/* One dropdown item: supports legacy rows/seps/lines plus declarative
 * header, slider, image, and action_row items grouped inside optional cards. */
typedef struct {
    LuaDDItemKind kind;
    int card_idx;          /* -1 = standalone, >=0 = index into dd_cards */
    char label[LUA_DROPDOWN_LINE];
    char subtitle[LUA_DROPDOWN_LINE];
    char value_text[64];
    char icon[64];         /* optional icon name / fallback icon */
    char image_uri[1024];  /* for LUA_DD_IMAGE (path or url) */
    char action_label[48]; /* optional right-side button on LUA_DD_SLIDER */
    int image_size;        /* px square for LUA_DD_IMAGE */
    int ref;               /* callback / on_commit ref */
    int change_ref;        /* on_change ref (LUA_DD_SLIDER) */
    int mute_ref;          /* on_mute ref (LUA_DD_SLIDER) */
    int action_ref;        /* action_callback ref (LUA_DD_SLIDER) */
    bool sep;              /* true = separator row (compat flag) */
    bool active;
    bool muted;
    bool danger;
    bool disabled;
    bool warn_above;
    bool action_active;
    bool has_mark;
    double value, min_v, max_v, mark_v;
    LuaDDButton buttons[LUA_DD_BTN_MAX];
    int nbuttons;
    /* computed layout rects in content coords (before scroll offset) */
    int ry, rh;
    int track_x, track_y, track_w, track_h;
    int mute_x, mute_y, mute_w, mute_h;
    int act_x, act_y, act_w, act_h;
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
    LuaBarControl *controls; /* optional inline clickable bar controls */
    int ncontrols;
    int controls_cap;
    bool broken;        /* module errored: placeholder shown, retry scheduled */
    int fail_count;     /* consecutive failures, drives the retry backoff */
    long long retry_at; /* render_now_ms() when the next reload attempt is due */
    /* dropdown (filled from M.dropdown()) */
    bool has_dd;
    bool dd_known;
    bool dd_open_fresh; /* set by lw_click so lw_dd_size skips duplicate fetch */
    bool dd_interactive;/* true = items style, false = legacy lines style */
    int dd_w, dd_h;
    int dd_content_h;
    int dd_scroll_y;
    char dd_title[LUA_DROPDOWN_LINE];
    LuaDDItem *dd_items; /* unified dynamic item vector */
    int dd_nitems;
    int dd_items_cap;
    LuaDDCard *dd_cards; /* grouped card containers */
    int dd_ncards;
    int dd_cards_cap;
    int dd_hover;              /* hovered row/target id, -1 = none */
    int dd_drag_item;          /* slider item index being dragged, -1 = none */
    double dd_drag_val;        /* live dragged slider value */
    long long dd_drag_last_ms; /* last throttled on_change timestamp */
    long long dd_tick_ms;      /* dropdown_tick interval (0 = disabled) */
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
void lw_refresh_open_dropdown(LuaWidgetData *d);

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
