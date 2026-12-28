/* lua_widget_internal.h — shared state between lua_widget.c (widget,
 * styling, module lifecycle, mbar.subscribe/publish), lua_dropdown.c
 * (declarative card drop-down model, layout, rendering and input), and
 * lua_children.c (panel.exec, panel.watch, panel.exec_async child-process
 * plumbing).
 *
 * All host state lives in a single LuaHost owned by lua_widget.c; each widget
 * has a LuaWidgetCtx and every C function exposed to Lua is a closure with
 * the widget's ctx as its upvalue, so module callbacks always know their
 * owning widget without any global "current widget" pointer. */
#ifndef LUA_WIDGET_INTERNAL_H
#define LUA_WIDGET_INTERNAL_H

#include <poll.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include <cairo/cairo.h>
#include <lua.h>
#include <pango/pango.h>

#include "config.h"
#include "core/bytebuf.h"
#include "core/statebus.h"
#include "lua_widget.h"
#include "theme.h"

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
#define LUA_BAR_CTRL_MAX    8    /* max inline bar controls per widget */
#define LUA_SPARK_MAX       64   /* max samples in an inline/dropdown sparkline */
#define LUA_EXEC_MAX        (64 * 1024) /* panel.exec stdout cap */
#define LUA_WATCH_MAX       (64 * 1024) /* max partial-line buffer per watch */
#define LUA_WATCH_RESPAWN_MS 2000 /* respawn delay after the child exits */

typedef enum {
    LUA_DD_ROW = 0,
    LUA_DD_SEP,
    LUA_DD_HEADER,
    LUA_DD_SLIDER,
    LUA_DD_IMAGE,
    LUA_DD_ACTION_ROW,
    LUA_DD_SPARKLINE,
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
    char *image_uri;       /* heap-allocated for LUA_DD_IMAGE (path/url/data:) */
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
    bool markup;           /* opt-in Pango markup for label/subtitle/value_text */
    double value, min_v, max_v, mark_v;
    double spark_vals[LUA_SPARK_MAX];
    int spark_n;
    int spark_h;
    char spark_color[32];
    bool spark_has_range;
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
    ByteBuf buf;           /* partial line not yet terminated by '\n' */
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
    bool markup_opt;    /* [widget.lua.<name>] markup = true */
    bool use_markup;    /* effective markup flag for current d->text */
    bool has_progress;
    double progress_val;
    int progress_w;
    char progress_color[32];
    int spark_n;
    double spark_vals[LUA_SPARK_MAX];
    int spark_w;
    char spark_color[32];
    bool spark_has_range;
    double spark_min, spark_max;
    LuaBarControl *controls; /* optional inline clickable bar controls */
    int ncontrols;
    int controls_cap;
    /* Cached Pango bar measurements (invalidated on text/icon/controls/broken
     * or bar font change) so measure and draw don't re-shape unchanged text. */
    bool layout_valid;
    const PangoFontDescription *layout_font;
    int cached_icon_w;
    int cached_text_w;
    int cached_ctrl_w[LUA_BAR_CTRL_MAX];
    int cached_total_w;
    int cached_left_total;
    int cached_right_total;
    int cached_right_group;
    /* Pre-parsed background RGBA keyed by theme_generation() + bg_opacity. */
    bool bg_rgba_valid;
    unsigned int bg_theme_gen;
    int bg_cached_opacity;
    bool bg_has_fill;
    Rgba bg_rgba;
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
    int dd_stable_h;           /* debounced height to avoid transient shrink blink */
    long long dd_shrink_since; /* monotonic ms when a smaller height was first seen */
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

typedef enum {
    LW_CALL_OK = 0,       /* hook ran cleanly; `nres` values left on stack */
    LW_CALL_MISSING = 1,  /* hook field absent or not a function; stack clean */
    LW_CALL_ERR = -1,     /* lua_pcall errored (logged/failed); stack clean */
} LwCallStatus;

/* Shared helpers defined in lua_widget.c. */
void lw_log(const LuaWidgetData *d, const char *what, const char *err);
LwCallStatus lw_call_hook(LuaWidgetData *d, const char *method,
                          int nargs, bool with_opts, int nres,
                          bool fail_on_err);
bool lw_has_hook(const LuaWidgetData *d, const char *method);
bool lw_invoke_ref(LuaWidgetData *d, int ref, const char *what,
                   bool fail_on_err);
bool lw_invoke_slider_ref(LuaWidgetData *d, int ref, double val,
                          const char *what, bool fail_on_err);
bool refresh_text(LuaWidgetData *d);

/* Dropdown engine implemented in lua_dropdown.c. */
void dd_unref_items(LuaWidgetData *d);
void refresh_dropdown(LuaWidgetData *d);
void lw_refresh_open_dropdown(LuaWidgetData *d);
void lw_dd_size(struct Widget *w, int *width, int *height);
void lw_dd_draw(struct Widget *w, cairo_t *cr, int width, int height);
bool lw_dd_click(struct Widget *w, uint32_t button, int x, int y);
void lw_dd_motion(struct Widget *w, int x, int y);
void lw_dd_release(struct Widget *w, uint32_t button, int x, int y);
void lw_dd_scroll(struct Widget *w, int axis, int delta);
bool lw_dd_key(struct Widget *w, uint32_t key, uint32_t state,
               const char *utf8, uint32_t sym, uint32_t mods);
bool lw_dd_busy(struct Widget *w);
void lw_dd_tick(struct Widget *w, long long now_ms);
int lw_dd_hover_id(struct Widget *w, int x, int y);
void lw_dd_close(struct Widget *w);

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
