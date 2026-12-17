/* lua_widget_internal.h — shared state between lua_widget.c (widget,
 * styling, dropdown, module lifecycle) and lua_children.c (panel.exec,
 * panel.watch, panel.exec_async child-process plumbing). */
#ifndef LUA_WIDGET_INTERNAL_H
#define LUA_WIDGET_INTERNAL_H

#include <poll.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include <lua.h>

#include "config.h"
#include "lua_widget.h"

struct Bar;
struct Widget;

#define LUA_WIDGET_NAME_MAX 64
#define LUA_OPT_TYPE_MAX    96
#define LUA_DROPDOWN_MAX    32
#define LUA_DROPDOWN_LINE   128
#define LUA_MAX_OPTS        16
#define LUA_DD_TITLE_H      30   /* title/header row height (interactive dd) */
#define LUA_DD_ITEM_H       26   /* clickable row height */
#define LUA_DD_SEP_H        8    /* separator row height */
#define LUA_EXEC_MAX        (64 * 1024) /* panel.exec stdout cap */
#define LUA_WATCH_BUF       512  /* partial-line buffer per watch */
#define LUA_WATCH_RESPAWN_MS 2000 /* respawn delay after the child exits */

typedef struct {
    char label[LUA_DROPDOWN_LINE];
    char icon[64];         /* optional icon name, "" = none */
    int ref;               /* luaL_ref of the callback, or LUA_NOREF */
    bool sep;              /* true = separator row (no callback) */
} LuaDDItem;

/* One panel.watch() child process per widget (dynamic array). */
typedef struct {
    int fd;                /* read end of the stdout pipe, -1 when dead */
    pid_t pid;             /* child pid (SIGCHLD is SIG_IGN: auto-reaped) */
    int ref;               /* luaL_ref of the Lua callback, or LUA_NOREF */
    char *cmd;             /* strdup of the command string */
    char buf[LUA_WATCH_BUF]; /* partial line not yet terminated by '\n' */
    size_t len;            /* bytes in buf */
    long long respawn_at;  /* render_now_ms() when a dead watch respawns */
} LuaWatch;

/* One pending panel.exec_async() job per widget: `/bin/sh -c cmd` with
 * stdout accumulated into buf; the callback fires once at EOF. */
typedef struct {
    int fd;                /* read end of the stdout pipe, -1 when finished */
    pid_t pid;             /* child pid (SIGCHLD is SIG_IGN: auto-reaped) */
    int ref;               /* luaL_ref of the Lua callback, or LUA_NOREF */
    char *cmd;             /* strdup of the command string */
    char buf[LUA_EXEC_MAX + 1]; /* accumulated stdout (capped, NUL room) */
    size_t len;            /* bytes in buf */
} LuaExecAsync;

typedef struct {
    struct Bar *bar;
    const Config *cfg;
    char name[LUA_WIDGET_NAME_MAX];
    char opt_type[LUA_OPT_TYPE_MAX];
    int ref;            /* registry reference to the module table */
    int tick_ms;
    char fg[32];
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
    bool dd_items;      /* true = interactive items style, false = lines style */
    int dd_w, dd_h;
    char dd_title[LUA_DROPDOWN_LINE];
    char dd_lines[LUA_DROPDOWN_MAX][LUA_DROPDOWN_LINE];
    int dd_nlines;
    LuaDDItem dd_item[LUA_DROPDOWN_MAX];
    int dd_nitems;
    int dd_hover;              /* hovered clickable row, -1 = none */
    char dd_hover_bg[32];      /* row hover fill ([widget.lua.<name>] hover_bg) */
    /* panel.watch() children (dynamic array, max LUA_WATCH_MAX entries) */
    LuaWatch *watches;
    int nwatches;
    int watches_cap;
    /* panel.exec_async() jobs (dynamic array, max LUA_EXEC_ASYNC_MAX) */
    LuaExecAsync *execs;
    int nexecs;
    int execs_cap;
    struct Widget *widget;     /* owning bar widget, for bar_redraw() */
} LuaWidgetData;


/* Shared globals defined in lua_widget.c. */
extern lua_State *L;
extern LuaWidgetData **g_widgets;
extern int g_nwidgets;
extern LuaWidgetData *g_current;

/* Shared helpers defined in lua_widget.c. */
void lw_log(const LuaWidgetData *d, const char *what, const char *err);
void refresh_text(LuaWidgetData *d);

/* panel.* child-process C functions implemented in lua_children.c. */
int l_panel_exec(lua_State *ls);
int l_panel_watch(lua_State *ls);
int l_panel_exec_async(lua_State *ls);

/* Stop and free all panel.watch()/panel.exec_async() children of d. */
void lua_children_stop(LuaWidgetData *d);

/* Count of currently pollable watch/exec_async pipes (for sizing pollfd). */
int lua_widget_watch_fd_count(void);

#endif
