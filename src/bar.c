/* bar.c — one layer-shell bar per (BarCfg, output): widget lifecycle, state
 * refresh, selective redraw/damage, pointer routing and auto-hide.
 * Layout geometry lives in bar_layout.c, the auto-hide state machine in
 * bar_autohide.c, and the drop-down surface in bar_dropdown.c. */

#include "log.h"
#include "bar.h"
#include "bar_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client-protocol.h>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

#include "core/statebus.h"
#include "render.h"
#include "wayland.h"
#include "widget.h"
#include "widgets/keyboard.h"
#include "widgets/widget_int.h"

/* ------------------------------------------------------------------ */
/* Accessors used by widgets                                           */
/* ------------------------------------------------------------------ */

const Config *bar_config(Bar *bar) { return bar->cfg; }
const BarCfg *bar_bcfg(Bar *bar) { return bar ? &bar->bcfg : NULL; }
CompositorBackend *bar_backend(Bar *bar) { return bar->backend; }
Wl *bar_wl(Bar *bar) { return bar->wl; }
WlSurface *bar_surface(Bar *bar) { return bar->surface; }
cairo_t *bar_cairo(Bar *bar) { return bar->cr; }
PangoLayout *bar_layout(Bar *bar) { return bar->layout; }
PangoFontDescription *bar_font(Bar *bar) { return bar->font; }
PangoFontDescription *bar_icon_font(Bar *bar) { return bar->icon_font; }
int bar_width(Bar *bar) { return bar->width; }
int bar_height(Bar *bar) { return bar->height; }
int bar_dd_opacity(Bar *bar, const Widget *owner) {
    if (!bar) return 100;
    if (owner == &bar->menu_widget)
        return config_quick_menu_opacity(bar->cfg, &bar->bcfg);
    return config_dropdown_opacity(bar->cfg, &bar->bcfg,
                                   owner ? owner->dropdown_opacity : OPACITY_UNSET);
}
int bar_dd_bg_opacity(Bar *bar, const Widget *owner) {
    if (!bar) return OPACITY_UNSET;
    if (owner == &bar->menu_widget)
        return config_quick_menu_bg_opacity(bar->cfg, &bar->bcfg);
    return config_dropdown_bg_opacity(bar->cfg, &bar->bcfg,
                                      owner ? owner->dropdown_bg_opacity : OPACITY_UNSET);
}
const BarState *bar_state(Bar *bar) { return &bar->state; }
void bar_redraw(Bar *bar) {
    if (!bar) return;
    bar->dirty = true;
    bar->dirty_all = true;
}
bool bar_configured(Bar *bar) { return bar && bar->configured; }
bool bar_dropdown_is_open(Bar *bar) { return bar && bar->dd.open; }

bool bar_widget_hovered(Bar *bar, Widget *w) { return bar && w && bar->hover == w; }

void bar_set_panel_ops(Bar *bar, const BarPanelOps *ops, void *ud) {
    if (!bar) return;
    if (ops) bar->panel_ops = *ops;
    else memset(&bar->panel_ops, 0, sizeof(bar->panel_ops));
    bar->panel_ops_ud = ops ? ud : NULL;
}

/* ------------------------------------------------------------------ */
/* Unused-space context menu + Quick settings submenu                  */
/* ------------------------------------------------------------------ */

#define MENU_PAD_Y 8
#define MENU_ROW_H 30
#define MENU_SEP_H 9
#define MENU_MIN_W 220
#define MENU_MAX_W 360

enum {
    MENU_ROW_SEP = 0,
    MENU_ROW_RELOAD,
    MENU_ROW_OPEN_SETTINGS,
    MENU_ROW_BACK,
    MENU_ROW_AUTOHIDE,
    MENU_ROW_THEME,
    MENU_ROW_WALLPAPER,
    MENU_ROW_EDIT_CONFIG,
    MENU_ROW_QUICK_CMD,
};

typedef struct {
    int kind;
    char label[128];
    char value[32];
    char cmd[512];
} MenuRow;

static void menu_spawn_exec(const char *cmd, const char *arg1) {
    if (!cmd || !cmd[0]) return;
    pid_t pid = fork();
    if (pid < 0) {
        log_warn("mbar: fork failed for '%s': %s\n", cmd, strerror(errno));
        return;
    }
    if (pid == 0) {
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGUSR1, SIG_DFL);
        setsid();
        int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        if (arg1)
            execl("/bin/sh", "sh", "-c", cmd, "sh", arg1, (char *)NULL);
        else
            execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
}

static void menu_open_config(const char *path) {
    if (!path || !path[0]) return;
    static const char *const script =
        "ed=\"${VISUAL:-$EDITOR}\"\n"
        "if [ -n \"$ed\" ]; then\n"
        "  bin=${ed%% *}\n"
        "  case \"$(basename \"$bin\")\" in\n"
        "    vi|vim|nvim|nano|emacs|hx|helix|micro|joe)\n"
        "      for term in foot kitty alacritty wezterm gnome-terminal xterm; do\n"
        "        if command -v \"$term\" >/dev/null 2>&1; then\n"
        "          exec \"$term\" -e $ed \"$1\"\n"
        "        fi\n"
        "      done\n"
        "      ;;\n"
        "    *)\n"
        "      exec $ed \"$1\"\n"
        "      ;;\n"
        "  esac\n"
        "fi\n"
        "if command -v xdg-open >/dev/null 2>&1; then\n"
        "  exec xdg-open \"$1\"\n"
        "fi\n";
    menu_spawn_exec(script, path);
}

static bool menu_push_row(MenuRow **rows, int *n, int *cap, const MenuRow *row) {
    if (*n >= *cap) {
        int nc = *cap ? *cap * 2 : 12;
        MenuRow *nr = realloc(*rows, (size_t)nc * sizeof(*nr));
        if (!nr) return false;
        *rows = nr;
        *cap = nc;
    }
    (*rows)[(*n)++] = *row;
    return true;
}

static int menu_build_rows(Bar *bar, MenuRow **out) {
    *out = NULL;
    if (!bar) return 0;
    MenuRow *rows = NULL;
    int n = 0, cap = 0;
    MenuRow r;

    if (bar->menu.settings_view) {
        const char *theme = bar->panel_ops.theme
                                ? bar->panel_ops.theme(bar->panel_ops_ud)
                                : "none";
        bool wp_on = bar->panel_ops.wallpaper_enabled &&
                     bar->panel_ops.wallpaper_enabled(bar->panel_ops_ud);

        memset(&r, 0, sizeof(r));
        r.kind = MENU_ROW_BACK;
        snprintf(r.label, sizeof(r.label), "\xe2\x80\xb9 Back");
        menu_push_row(&rows, &n, &cap, &r);

        memset(&r, 0, sizeof(r));
        r.kind = MENU_ROW_SEP;
        menu_push_row(&rows, &n, &cap, &r);

        memset(&r, 0, sizeof(r));
        r.kind = MENU_ROW_AUTOHIDE;
        snprintf(r.label, sizeof(r.label), "Autohide");
        snprintf(r.value, sizeof(r.value), "%s", bar->ah.enabled ? "ON" : "OFF");
        menu_push_row(&rows, &n, &cap, &r);

        memset(&r, 0, sizeof(r));
        r.kind = MENU_ROW_THEME;
        snprintf(r.label, sizeof(r.label), "Theme");
        snprintf(r.value, sizeof(r.value), "%s", theme && theme[0] ? theme : "none");
        menu_push_row(&rows, &n, &cap, &r);

        memset(&r, 0, sizeof(r));
        r.kind = MENU_ROW_WALLPAPER;
        snprintf(r.label, sizeof(r.label), "Wallpaper");
        snprintf(r.value, sizeof(r.value), "%s", wp_on ? "ON" : "OFF");
        menu_push_row(&rows, &n, &cap, &r);

        memset(&r, 0, sizeof(r));
        r.kind = MENU_ROW_SEP;
        menu_push_row(&rows, &n, &cap, &r);

        memset(&r, 0, sizeof(r));
        r.kind = MENU_ROW_EDIT_CONFIG;
        snprintf(r.label, sizeof(r.label), "Edit config");
        menu_push_row(&rows, &n, &cap, &r);

        memset(&r, 0, sizeof(r));
        r.kind = MENU_ROW_RELOAD;
        snprintf(r.label, sizeof(r.label), "Reload config & Lua");
        menu_push_row(&rows, &n, &cap, &r);

        *out = rows;
        return n;
    }

    memset(&r, 0, sizeof(r));
    r.kind = MENU_ROW_RELOAD;
    snprintf(r.label, sizeof(r.label), "Reload config");
    menu_push_row(&rows, &n, &cap, &r);

    memset(&r, 0, sizeof(r));
    r.kind = MENU_ROW_OPEN_SETTINGS;
    snprintf(r.label, sizeof(r.label), "Quick settings");
    snprintf(r.value, sizeof(r.value), "\xe2\x96\xb8");
    menu_push_row(&rows, &n, &cap, &r);

    /* Insert a divider before the first valid quick_menu command and collapse
     * leading, trailing, or consecutive separators. */
    bool pending_sep = true;
    const QuickMenuCfg *qm = bar->cfg ? &bar->cfg->quick_menu : NULL;
    if (qm) {
        for (int i = 0; i < qm->nitems; i++) {
            char label[128], cmd[512];
            int kind = quick_menu_parse_item(qm->items[i], label, sizeof(label),
                                             cmd, sizeof(cmd));
            if (kind == QUICK_MENU_ITEM_SEP) {
                pending_sep = true;
                continue;
            }
            if (kind != QUICK_MENU_ITEM_CMD) continue;
            if (pending_sep) {
                memset(&r, 0, sizeof(r));
                r.kind = MENU_ROW_SEP;
                menu_push_row(&rows, &n, &cap, &r);
                pending_sep = false;
            }
            memset(&r, 0, sizeof(r));
            r.kind = MENU_ROW_QUICK_CMD;
            snprintf(r.label, sizeof(r.label), "%s", label);
            snprintf(r.cmd, sizeof(r.cmd), "%s", cmd);
            menu_push_row(&rows, &n, &cap, &r);
        }
    }

    *out = rows;
    return n;
}

static int menu_measure_text(Bar *bar, const char *text) {
    PangoLayout *layout = bar_dd_layout(bar);
    if (!layout) layout = bar_layout(bar);
    if (!layout || !text || !text[0]) return 0;
    pango_layout_set_font_description(layout, bar_font(bar));
    pango_layout_set_width(layout, -1);
    pango_layout_set_text(layout, text, -1);
    int tw = 0;
    pango_layout_get_pixel_size(layout, &tw, NULL);
    return tw;
}

static int menu_row_at(const MenuRow *rows, int n, int y) {
    if (!rows || y < MENU_PAD_Y) return -1;
    int cy = MENU_PAD_Y;
    for (int i = 0; i < n; i++) {
        int rh = rows[i].kind == MENU_ROW_SEP ? MENU_SEP_H : MENU_ROW_H;
        if (y >= cy && y < cy + rh)
            return rows[i].kind == MENU_ROW_SEP ? -1 : i;
        cy += rh;
    }
    return -1;
}

static void menu_dd_size(Widget *w, int *width, int *height) {
    Bar *bar = w->bar;
    MenuRow *rows = NULL;
    int n = menu_build_rows(bar, &rows);
    int max_w = 0;
    int h = MENU_PAD_Y * 2;
    for (int i = 0; i < n; i++) {
        if (rows[i].kind == MENU_ROW_SEP) {
            h += MENU_SEP_H;
            continue;
        }
        h += MENU_ROW_H;
        int rw = menu_measure_text(bar, rows[i].label);
        if (rows[i].value[0])
            rw += 24 + menu_measure_text(bar, rows[i].value);
        if (rw > max_w) max_w = rw;
    }
    free(rows);
    int dw = max_w + 28;
    if (dw < MENU_MIN_W) dw = MENU_MIN_W;
    if (dw > MENU_MAX_W) dw = MENU_MAX_W;
    *width = dw;
    *height = h;
}

static void menu_dd_draw(Widget *w, cairo_t *cr, int width, int height) {
    Bar *bar = w->bar;
    PangoLayout *layout = bar_dd_layout(bar);
    double r, g, b, a;
    int bg_op = bar_dd_bg_opacity(bar, w);

    if (parse_color_bg("#201b14f2", bg_op, &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, 0, 0, width, height, 10);
        cairo_fill(cr);
    }
    if (bg_op != 0 && parse_color("#ffffff18", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        cairo_set_line_width(cr, 1.0);
        draw_rounded_rect(cr, 0.5, 0.5, width - 1.0, height - 1.0, 10);
        cairo_stroke(cr);
    }

    pango_layout_set_font_description(layout, bar_font(bar));
    MenuRow *rows = NULL;
    int n = menu_build_rows(bar, &rows);
    int y = MENU_PAD_Y;
    for (int i = 0; i < n; i++) {
        if (rows[i].kind == MENU_ROW_SEP) {
            if (parse_color("#333333ff", &r, &g, &b, &a)) {
                cairo_set_source_rgba(cr, r, g, b, a);
                cairo_rectangle(cr, 12, y + MENU_SEP_H / 2, width - 24, 1);
                cairo_fill(cr);
            }
            y += MENU_SEP_H;
            continue;
        }
        if (i == bar->menu.hover_idx && width > 12 &&
            parse_color("#ffffff1a", &r, &g, &b, &a)) {
            cairo_set_source_rgba(cr, r, g, b, a);
            draw_rounded_rect(cr, 6, y + 1, width - 12, MENU_ROW_H - 2, 6);
            cairo_fill(cr);
        }
        int val_w = 0;
        if (rows[i].value[0]) {
            val_w = menu_measure_text(bar, rows[i].value);
            const char *vcol = "#a0a0a0";
            if (strcmp(rows[i].value, "ON") == 0) vcol = "#83e0f2";
            else if (strcmp(rows[i].value, "OFF") == 0) vcol = "#808080";
            else if (rows[i].kind == MENU_ROW_THEME)
                vcol = strcmp(rows[i].value, "none") == 0 ? "#808080" : "#83e0f2";
            draw_text(cr, layout, rows[i].value, width - 14 - val_w, y,
                      val_w + 4, MENU_ROW_H, vcol, false);
        }
        int label_w = width - 28 - (val_w > 0 ? val_w + 16 : 0);
        if (label_w < 16) label_w = 16;
        const char *lcol = rows[i].kind == MENU_ROW_BACK ? "#a0a0a0" : "#d4d4d4";
        draw_text(cr, layout, rows[i].label, 14, y, label_w, MENU_ROW_H,
                  lcol, false);
        y += MENU_ROW_H;
    }
    free(rows);
}

static const char *menu_next_theme(const char *cur) {
    if (!cur || strcmp(cur, "none") == 0) return "auto";
    if (strcmp(cur, "auto") == 0) return "gtk";
    if (strcmp(cur, "gtk") == 0) return "qt";
    return "none";
}

static bool menu_dd_click(Widget *w, uint32_t button, int x, int y) {
    (void)x;
    if (button != BTN_LEFT) return false;
    Bar *bar = w->bar;
    MenuRow *rows = NULL;
    int n = menu_build_rows(bar, &rows);
    int idx = menu_row_at(rows, n, y);
    if (idx < 0 || idx >= n) {
        free(rows);
        return false;
    }
    MenuRow chosen = rows[idx];
    free(rows);

    switch (chosen.kind) {
    case MENU_ROW_OPEN_SETTINGS:
        bar->menu.settings_view = true;
        bar->menu.hover_idx = -1;
        bar_dropdown_open_at(bar, &bar->menu_widget, bar->dd.anchor_x);
        return true;
    case MENU_ROW_BACK:
        bar->menu.settings_view = false;
        bar->menu.hover_idx = -1;
        bar_dropdown_open_at(bar, &bar->menu_widget, bar->dd.anchor_x);
        return true;
    case MENU_ROW_AUTOHIDE:
        bar->ah.enabled = !bar->ah.enabled;
        if (!bar->ah.enabled) {
            bar_autohide_show(&bar->ah);
            int thick = bar_cfg_thickness(&bar->bcfg);
            wayland_surface_set_margin(bar->surface, 0, 0);
            wayland_surface_set_exclusive(bar->surface,
                    bar->bcfg.exclusive ? thick : 0);
            bar_redraw(bar);
        }
        bar_dd_draw(bar);
        return true;
    case MENU_ROW_THEME:
        if (bar->panel_ops.set_theme) {
            const char *cur = bar->panel_ops.theme
                                  ? bar->panel_ops.theme(bar->panel_ops_ud)
                                  : "none";
            bar->panel_ops.set_theme(bar->panel_ops_ud, menu_next_theme(cur));
        }
        bar_dd_draw(bar);
        return true;
    case MENU_ROW_WALLPAPER:
        if (bar->panel_ops.set_wallpaper_enabled) {
            bool cur = bar->panel_ops.wallpaper_enabled &&
                       bar->panel_ops.wallpaper_enabled(bar->panel_ops_ud);
            bar->panel_ops.set_wallpaper_enabled(bar->panel_ops_ud, !cur);
        }
        bar_dd_draw(bar);
        return true;
    case MENU_ROW_EDIT_CONFIG: {
        const char *path = bar->panel_ops.config_path
                               ? bar->panel_ops.config_path(bar->panel_ops_ud)
                               : "";
        bar_dropdown_close(bar);
        menu_open_config(path);
        return true;
    }
    case MENU_ROW_RELOAD:
        bar_dropdown_close(bar);
        if (bar->panel_ops.reload)
            bar->panel_ops.reload(bar->panel_ops_ud);
        return true;
    case MENU_ROW_QUICK_CMD:
        bar_dropdown_close(bar);
        menu_spawn_exec(chosen.cmd, NULL);
        return true;
    default:
        return false;
    }
}

static void menu_dd_motion(Widget *w, int x, int y) {
    Bar *bar = w->bar;
    if (x < 0 || y < 0) {
        bar->menu.hover_idx = -1;
        return;
    }
    MenuRow *rows = NULL;
    int n = menu_build_rows(bar, &rows);
    bar->menu.hover_idx = menu_row_at(rows, n, y);
    free(rows);
}

static void menu_dd_close(Widget *w) {
    Bar *bar = w->bar;
    if (!bar) return;
    bar->menu.settings_view = false;
    bar->menu.hover_idx = -1;
}

static const struct WidgetOps g_menu_ops = {
    .dropdown_size = menu_dd_size,
    .dropdown_draw = menu_dd_draw,
    .dropdown_click = menu_dd_click,
    .dropdown_motion = menu_dd_motion,
    .dropdown_close = menu_dd_close,
};

/* Widget under a bar-local coordinate, or NULL when in a gap. */
static Widget *widget_at(Bar *bar, int x) {
    LayoutBox *b = bar_layout_hit(&bar->lay, x, 0);
    return b ? b->widget : NULL;
}

void bar_apply_keyboard_layout(Bar *bar, const char *layout) {
    if (!bar || !layout || !layout[0]) return;
    for (int i = 0; i < bar->nwidgets; i++)
        keyboard_widget_apply_layout(bar->widgets[i], layout);
}

/* Mark a set of state topics dirty. Bars only repaint the widgets that
 * subscribe to those topics (falls back to a full redraw when layout moves). */
void bar_state_changed(Bar *bar, uint32_t topics) {
    if (!bar || !topics) return;
    bar->dirty_topics |= topics;
    bar->dirty = true;
}

/* StateBus subscription callback. */
static void bar_on_state(void *ud, uint32_t topics) {
    bar_state_changed((Bar *)ud, topics);
}

static void bar_subscribe(Bar *bar) {
    if (!bar || !bar->bus || bar->state_sub > 0) return;
    bar->state_sub = statebus_subscribe(bar->bus,
            STATEBUS_TOPIC_MONITORS | STATEBUS_TOPIC_CLIENTS |
            STATEBUS_TOPIC_KEYBOARD | STATEBUS_TOPIC_TRAY |
            STATEBUS_TOPIC_NOTIFY, bar_on_state, bar);
}

/* ------------------------------------------------------------------ */
/* Layout + rendering                                                  */
/* ------------------------------------------------------------------ */

static bool bar_is_vertical(const Bar *bar) {
    return bar && bar_position_is_vertical(bar->bcfg.position);
}

static int bar_len(const Bar *bar) {
    return bar_is_vertical(bar) ? bar->height : bar->width;
}

static int bar_thick(const Bar *bar) {
    return bar_is_vertical(bar) ? bar->width : bar->height;
}

/* Vertical bar with content stacked upright in full-width rows (rotate=false). */
static bool bar_is_upright(const Bar *bar) {
    return bar_is_vertical(bar) && !bar->bcfg.rotate;
}

static void bar_pointer_logical(const Bar *bar, int sx, int sy,
                                int *lx, int *ly) {
    if (bar_is_upright(bar)) {
        *lx = sy;
        *ly = sx;
        return;
    }
    bar_surface_to_logical(bar_is_vertical(bar), bar->width, sx, sy, lx, ly);
}

static void bar_widget_local(const Bar *bar, const Widget *w,
                             int sx, int sy, int lx, int ly,
                             int *wx, int *wy) {
    if (bar_is_upright(bar)) {
        *wx = sx;
        *wy = sy - w->x;
    } else {
        *wx = lx - w->x;
        *wy = ly;
    }
}

static void bar_compute_layout(Bar *bar) {
    BarLayoutSpec spec = {
        .width = bar_len(bar),
        .height = bar_thick(bar),
        .padding = bar->bcfg.padding,
        .spacing = bar->bcfg.spacing,
    };
    bool upright = bar_is_upright(bar);
    for (int i = 0; i < bar->nwidgets; i++)
        bar->widgets[i]->upright = upright;
    Widget **left = bar->widgets;
    Widget **center = bar->widgets + bar->nleft;
    Widget **right = bar->widgets + bar->nleft + bar->ncenter;
    int ncenter_actual = bar->nwidgets - bar->nleft - bar->ncenter;
    if (bar_layout_compute(&bar->lay, &spec, left, bar->nleft,
                           center, bar->ncenter, right, ncenter_actual) != 0)
        log_warn("bar: layout computation failed for output %s\n",
                 bar->output_name);
}

/* Rounded highlight behind the hovered interactive widget. */
static void bar_draw_hover_pill(Bar *bar, Widget *w) {
    bool hover_on = bar->bcfg.hover_set ? bar->bcfg.hover : true;
    if (!hover_on || bar->hover != w || w->opacity <= 0) return;
    bool interactive = w->ops->click || w->ops->dropdown_size ||
                       w->ops->scroll;
    if (!interactive) return;
    double hr, hg, hb, ha;
    if (!parse_color(bar->bcfg.hover_bg, &hr, &hg, &hb, &ha)) return;
    cairo_set_source_rgba(bar->cr, hr, hg, hb, ha);
    int rad = bar->bcfg.hover_radius;
    if (rad < 0) rad = 0;
    int thick = bar_thick(bar);
    int hx, hy, hw, hh;
    if (w->upright) {
        int extent = w->width;
        hx = bar->bcfg.hover_margin_x;
        hy = w->x + bar->bcfg.hover_margin_y;
        hw = thick - 2 * bar->bcfg.hover_margin_x;
        hh = extent - 2 * bar->bcfg.hover_margin_y;
        if (hw < 1) hw = 1;
        if (hh < 1) hh = 1;
        if (hx + hw > thick) hw = thick - hx;
        if (hx < 0) hx = 0;
        if (hy + hh > w->x + extent) hh = w->x + extent - hy;
        if (hy < w->x) hy = w->x;
    } else {
        hx = w->x + bar->bcfg.hover_margin_x;
        hy = bar->bcfg.hover_margin_y;
        hw = w->width - 2 * bar->bcfg.hover_margin_x;
        hh = thick - 2 * bar->bcfg.hover_margin_y;
        if (hx < w->x) hx = w->x;
        if (hw < 1) hw = 1;
        if (hx + hw > w->x + w->width) hw = w->x + w->width - hx;
        if (hh < 1) hh = 1;
    }
    draw_rounded_rect(bar->cr, hx, hy, hw, hh, rad);
    cairo_fill(bar->cr);
}

static void bar_draw_borders_region(Bar *bar, int x, int w) {
    BarBorderLayout bl = bar_border_layout(bar_thick(bar), bar->bcfg.border_top,
                                           bar->bcfg.border_bottom,
                                           bar->bcfg.border_width);
    if (!bl.top && !bl.bottom) return;
    double br, bg, bb, ba;
    if (!parse_color(bar->bcfg.border_color, &br, &bg, &bb, &ba)) return;
    cairo_set_source_rgba(bar->cr, br, bg, bb, ba);
    if (bl.top) {
        cairo_rectangle(bar->cr, x, bl.top_y, w, bl.top_h);
        cairo_fill(bar->cr);
    }
    if (bl.bottom) {
        cairo_rectangle(bar->cr, x, bl.bottom_y, w, bl.bottom_h);
        cairo_fill(bar->cr);
    }
}

/* Upright vertical bars: border_top/bottom draw across the screen top/bottom
 * ends of the bar (full bar thickness). */
static void bar_draw_borders_upright(Bar *bar) {
    BarBorderLayout bl = bar_border_layout(bar->height, bar->bcfg.border_top,
                                           bar->bcfg.border_bottom,
                                           bar->bcfg.border_width);
    if (!bl.top && !bl.bottom) return;
    double br, bg, bb, ba;
    if (!parse_color(bar->bcfg.border_color, &br, &bg, &bb, &ba)) return;
    cairo_set_source_rgba(bar->cr, br, bg, bb, ba);
    if (bl.top) {
        cairo_rectangle(bar->cr, 0, bl.top_y, bar->width, bl.top_h);
        cairo_fill(bar->cr);
    }
    if (bl.bottom) {
        cairo_rectangle(bar->cr, 0, bl.bottom_y, bar->width, bl.bottom_h);
        cairo_fill(bar->cr);
    }
}

static void bar_fill_background(Bar *bar, int x, int y, int w, int h) {
    double r = 0.12, g = 0.10, b = 0.08, a = 0.90;
    int bg_op = config_bar_bg_opacity(bar->cfg, &bar->bcfg);
    if (!parse_color_bg(bar->bcfg.background, bg_op, &r, &g, &b, &a))
        parse_color_bg("#201b14e6", bg_op, &r, &g, &b, &a);
    if (a <= 0.0) return;
    cairo_set_source_rgba(bar->cr, r, g, b, a);
    cairo_rectangle(bar->cr, x, y, w, h);
    cairo_fill(bar->cr);
}

/* Clip and draw one widget, applying its whole-widget opacity (0..100). */
static void bar_draw_widget(Bar *bar, Widget *w, int clip_x, int clip_y,
                            int clip_w, int clip_h, int dx, int dy, int dh) {
    if (!w || !w->ops->draw || w->opacity <= 0) return;
    cairo_save(bar->cr);
    cairo_rectangle(bar->cr, clip_x, clip_y, clip_w, clip_h);
    cairo_clip(bar->cr);
    if (w->opacity < 100) cairo_push_group(bar->cr);
    w->ops->draw(w, bar->cr, dx, dy, dh);
    if (w->opacity < 100) {
        cairo_pop_group_to_source(bar->cr);
        cairo_paint_with_alpha(bar->cr, opacity_to_alpha(w->opacity));
    }
    cairo_restore(bar->cr);
}

static void bar_draw_content(Bar *bar) {
    bar_compute_layout(bar);

    cairo_set_operator(bar->cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(bar->cr, 0, 0, 0, 0);
    cairo_paint(bar->cr);
    cairo_set_operator(bar->cr, CAIRO_OPERATOR_OVER);

    bar->dmg_x = 0;
    bar->dmg_y = 0;
    bar->dmg_w = bar->width;
    bar->dmg_h = bar->height;

    /* Hidden autohide bars keep only a 3px input sliver at the screen edge
     * (so the pointer can reveal them) but are drawn fully transparent: no
     * background, no widgets, no visible line. */
    if (bar->ah.hidden) return;

    int bar_op = config_bar_opacity(bar->cfg, &bar->bcfg);
    if (bar_op <= 0) return;
    bool use_group = bar_op < 100;
    if (use_group) cairo_push_group(bar->cr);

    bar_fill_background(bar, 0, 0, bar->width, bar->height);

    bool vert = bar_is_vertical(bar);
    int len = bar_len(bar);
    int thick = bar_thick(bar);

    if (bar_is_upright(bar)) {
        int row_h = bar_upright_row_height(&bar->bcfg);
        for (int i = 0; i < bar->nwidgets; i++) {
            Widget *w = bar->widgets[i];
            int extent = w->width;
            w->height = row_h;
            bar_draw_hover_pill(bar, w);
            if (w->ops->draw) {
                int saved_w = w->width;
                w->width = thick;
                bar_draw_widget(bar, w, 0, w->x, thick, extent, 0, w->x, row_h);
                w->width = saved_w;
            }
        }
        bar_draw_borders_upright(bar);
        if (use_group) {
            cairo_pop_group_to_source(bar->cr);
            cairo_paint_with_alpha(bar->cr, opacity_to_alpha(bar_op));
        }
        return;
    }

    cairo_save(bar->cr);
    if (vert) {
        cairo_translate(bar->cr, (double)bar->width, 0.0);
        cairo_rotate(bar->cr, M_PI / 2.0);
        if (bar->layout) pango_cairo_update_layout(bar->cr, bar->layout);
    }

    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        w->height = thick;
        bar_draw_hover_pill(bar, w);
        bar_draw_widget(bar, w, w->x, 0, w->width, thick, w->x, 0, thick);
    }

    bar_draw_borders_region(bar, 0, len);
    cairo_restore(bar->cr);
    if (vert && bar->layout) pango_cairo_update_layout(bar->cr, bar->layout);
    if (use_group) {
        cairo_pop_group_to_source(bar->cr);
        cairo_paint_with_alpha(bar->cr, opacity_to_alpha(bar_op));
    }
}

/* Repaint only the widgets subscribed to the dirty topics. Returns false when
 * the layout would change (measured width differs) and a full redraw is
 * required. Sets bar->dmg_* to the union of repainted widget rectangles. */
bool bar_draw_topics(Bar *bar) {
    bar->dmg_w = 0;
    bar->dmg_h = 0;
    if (!bar->dirty_topics) return true;
    if (bar->ah.hidden) return false; /* hidden bar: full redraw is a cheap clear */
    if (bar->dd.open) return false; /* keep popup/anchor visuals consistent */
    if (bar_is_upright(bar)) return false; /* no partial repaint path */
    int bar_op = config_bar_opacity(bar->cfg, &bar->bcfg);
    if (bar_op <= 0) return true; /* fully transparent bar */

    bool vert = bar_is_vertical(bar);
    int len = bar_len(bar);
    int thick = bar_thick(bar);

    /* Geometry check first: any subscribed widget that changed width moves
     * its neighbours, so the whole bar must be laid out again. */
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (!(w->ops->topics & bar->dirty_topics)) continue;
        int mw = w->ops->measure ? w->ops->measure(w, thick) : 0;
        if (mw < w->width_min) mw = w->width_min;
        if (mw != w->width) return false;
    }

    cairo_save(bar->cr);
    if (vert) {
        cairo_translate(bar->cr, (double)bar->width, 0.0);
        cairo_rotate(bar->cr, M_PI / 2.0);
        if (bar->layout) pango_cairo_update_layout(bar->cr, bar->layout);
    }

    int dx0 = -1, dx1 = -1;
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (!(w->ops->topics & bar->dirty_topics)) continue;
        int rx = w->x;
        int rw = w->width;
        if (rx < 0) { rw += rx; rx = 0; }
        if (rx + rw > len) rw = len - rx;
        if (rw <= 0) continue;
        if (dx1 < 0) { dx0 = rx; dx1 = rx + rw; }
        else {
            if (rx < dx0) dx0 = rx;
            if (rx + rw > dx1) dx1 = rx + rw;
        }

        cairo_save(bar->cr);
        cairo_rectangle(bar->cr, rx, 0, rw, thick);
        cairo_clip(bar->cr);

        cairo_set_operator(bar->cr, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_rgba(bar->cr, 0, 0, 0, 0);
        cairo_paint(bar->cr);
        cairo_set_operator(bar->cr, CAIRO_OPERATOR_OVER);

        if (bar_op < 100) cairo_push_group(bar->cr);
        bar_fill_background(bar, rx, 0, rw, thick);
        bar_draw_hover_pill(bar, w);
        bar_draw_widget(bar, w, rx, 0, rw, thick, w->x, 0, thick);
        bar_draw_borders_region(bar, rx, rw);
        if (bar_op < 100) {
            cairo_pop_group_to_source(bar->cr);
            cairo_paint_with_alpha(bar->cr, opacity_to_alpha(bar_op));
        }
        cairo_restore(bar->cr);
    }

    cairo_restore(bar->cr);
    if (vert && bar->layout) pango_cairo_update_layout(bar->cr, bar->layout);

    if (dx1 < 0) return true;
    bar_logical_to_surface_rect(vert, bar->width, dx0, 0, dx1 - dx0, thick,
                                &bar->dmg_x, &bar->dmg_y,
                                &bar->dmg_w, &bar->dmg_h);
    return true;
}

static bool bar_blit_damage(Bar *bar, int x, int y, int w, int h) {
    if (!bar->cs || cairo_surface_status(bar->cs) != CAIRO_STATUS_SUCCESS)
        return false;
    void *pixels = NULL;
    int32_t stride = 0;
    struct wl_buffer *buf = wayland_surface_acquire(bar->surface,
            (uint32_t)bar->width, (uint32_t)bar->height, &pixels, &stride);
    if (!buf || !pixels) return false;
    unsigned char *src = cairo_image_surface_get_data(bar->cs);
    int src_stride = cairo_image_surface_get_stride(bar->cs);
    if (!src || src_stride <= 0) return false;
    if (stride == src_stride && stride == bar->width * 4) {
        memcpy(pixels, src, (size_t)bar->height * (size_t)stride);
    } else {
        for (int row = 0; row < bar->height; row++)
            memcpy((unsigned char *)pixels + (size_t)row * stride,
                   src + (size_t)row * src_stride, (size_t)bar->width * 4);
    }
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > bar->width) w = bar->width - x;
    if (y + h > bar->height) h = bar->height - y;
    if (w > 0 && h > 0)
        wayland_surface_commit_damage(bar->surface, buf, x, y, w, h);
    else
        wayland_surface_commit(bar->surface, buf);
    bar->dirty = false;
    return true;
}

void bar_render_if_dirty(Bar *bar) {
    if (!bar || !bar->configured || !bar->dirty) return;
    bool full = bar->dirty_all || bar->dirty_topics == 0;
    if (!full) {
        if (!bar_draw_topics(bar)) full = true;
    }
    if (full) bar_draw_content(bar);
    cairo_surface_flush(bar->cs);
    bool committed;
    if (!full && bar->dmg_w > 0 && bar->dmg_h > 0) {
        committed = bar_blit_damage(bar, bar->dmg_x, bar->dmg_y,
                                    bar->dmg_w, bar->dmg_h);
    } else {
        committed = bar_blit_damage(bar, 0, 0, bar->width, bar->height);
    }
    if (committed) {
        bar->dirty = false;
        bar->dirty_all = false;
        bar->dirty_topics = 0;
    }
    /* Repaint an open drop-down in the same frame as the bar so interactive
     * widgets (calendar navigation, sysmon, notification list) update at the
     * speed of the click instead of the bar refresh interval. */
    if (bar->dd.open) bar_dd_draw(bar);
}

/* ------------------------------------------------------------------ */
/* Pointer/keyboard callbacks (bar surface only; drop-down callbacks   */
/* live in bar_dropdown.c)                                             */
/* ------------------------------------------------------------------ */

static void bar_configure(WlSurface *s, int32_t w, int32_t h, void *ud) {
    (void)s;
    Bar *bar = ud;
    if (w <= 0 || h <= 0) return;
    if (bar->cs) cairo_surface_destroy(bar->cs);
    if (bar->cr) cairo_destroy(bar->cr);
    bar->width = w;
    bar->height = h;
    bar->cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(bar->cs) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(bar->cs);
        bar->cs = NULL;
        bar->cr = NULL;
        bar->configured = false;
        return;
    }
    bar->cr = cairo_create(bar->cs);
    if (!bar->layout) bar->layout = pango_cairo_create_layout(bar->cr);
    cairo_font_options_t *fo = cairo_font_options_create();
    cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_NONE);
    cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
    cairo_set_font_options(bar->cr, fo);
    cairo_font_options_destroy(fo);
    if (bar->layout) pango_cairo_update_layout(bar->cr, bar->layout);
    bar->configured = true;
    bar->dirty = true;
    bar->dirty_all = true;
    /* Autohide bars start visible, then hide after hide_delay_ms even if the
     * pointer never enters them (the first leave event would otherwise be
     * required to arm the timer). */
    bar_autohide_arm(&bar->ah, render_now_ms(), bar->cfg->hide_delay_ms);
}

static void bar_button(WlSurface *s, uint32_t button, uint32_t state,
                       int32_t x, int32_t y, void *ud) {
    (void)s;
    Bar *bar = ud;
    int lx = 0, ly = 0;
    bar_pointer_logical(bar, x, y, &lx, &ly);
    /* Keep the pointer position fresh even for release events. */
    bar->ptr_inside = true;
    bar->ptr_x = lx;
    bar->ptr_y = ly;
    bar_autohide_on_motion(&bar->ah, render_now_ms());
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    /* Clicking the owner widget toggles its drop-down; any other bar click
     * closes an open drop-down first. */
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (lx >= w->x && lx < w->x + w->width) {
            if (bar->dd.open && bar->dd.owner == w) {
                if (!w->ops->multi_item_dropdown) {
                    bar_dropdown_close(bar);
                    return;
                }
            } else if (bar->dd.open) {
                bar_dropdown_close(bar);
            }
            /* Widget ops receive coordinates local to the widget. */
            if (w->ops->click) {
                int wx = 0, wy = 0;
                bar_widget_local(bar, w, x, y, lx, ly, &wx, &wy);
                w->ops->click(w, button, wx, wy);
            }
            return;
        }
    }
    if (button == BTN_RIGHT) {
        if (bar->dd.open && bar->dd.owner == &bar->menu_widget) {
            bar_dropdown_close(bar);
            return;
        }
        if (bar->dd.open) bar_dropdown_close(bar);
        bar->menu.settings_view = false;
        bar->menu.hover_idx = -1;
        bar_dropdown_open_at(bar, &bar->menu_widget, lx);
        return;
    }
    if (bar->dd.open) bar_dropdown_close(bar);
}

static void bar_motion(WlSurface *s, int32_t x, int32_t y, void *ud) {
    (void)s;
    Bar *bar = ud;
    int lx = 0, ly = 0;
    bar_pointer_logical(bar, x, y, &lx, &ly);
    bar_autohide_on_motion(&bar->ah, render_now_ms());
    bar->ptr_inside = true;
    bar->ptr_x = lx;
    bar->ptr_y = ly;
    /* Track which widget the pointer is over and notify widgets on changes,
     * so a widget can open its drop-down on hover (taskbar preview) and
     * repaint a hover highlight. */
    Widget *hit = widget_at(bar, lx);
    if (hit != bar->hover) {
        if (bar->hover) {
            bar->hover->hovered = false;
            if (bar->hover->ops->hover_leave)
                bar->hover->ops->hover_leave(bar->hover);
        }
        bar->hover = hit;
        if (hit) {
            hit->hovered = true;
            if (hit->ops->hover_enter) {
                int wx = 0, wy = 0;
                bar_widget_local(bar, hit, x, y, lx, ly, &wx, &wy);
                hit->ops->hover_enter(hit, wx, wy);
            }
        }
        bar->dirty = true;
        bar->dirty_all = true;
    }
    /* Every motion inside the widget, with widget-local coordinates. */
    if (hit && hit->ops->motion) {
        int wx = 0, wy = 0;
        bar_widget_local(bar, hit, x, y, lx, ly, &wx, &wy);
        hit->ops->motion(hit, wx, wy);
    }
}

static void bar_axis(WlSurface *s, int32_t axis, int32_t value, void *ud) {
    (void)s;
    Bar *bar = ud;
    /* Scroll goes only to the widget under the pointer; ignore gaps.
     * bar_scroll_delta() maps Wayland's positive-down axis value onto the
     * documented widget convention: delta > 0 = scroll up, delta < 0 = down. */
    Widget *target = bar->ptr_inside ? widget_at(bar, bar->ptr_x) : bar->hover;
    if (target && target->ops->scroll)
        target->ops->scroll(target, axis, bar_scroll_delta(value));
}

static void bar_enter(WlSurface *s, void *ud) {
    (void)s;
    Bar *bar = ud;
    bool was_hidden = bar->ah.hidden;
    /* The pointer is on the bar again: do not hide underneath it. */
    bar_autohide_on_enter(&bar->ah, render_now_ms());
    if (was_hidden) {
        int thick = bar_cfg_thickness(&bar->bcfg);
        wayland_surface_set_margin(bar->surface, 0, 0);
        wayland_surface_set_exclusive(bar->surface,
                bar->bcfg.exclusive ? thick : 0);
        bar->dirty = true;
        bar->dirty_all = true;
    }
}

static void bar_leave(WlSurface *s, void *ud) {
    (void)s;
    Bar *bar = ud;
    bar->ptr_inside = false;
    if (bar->hover) {
        bar->hover->hovered = false;
        if (bar->hover->ops->hover_leave) bar->hover->ops->hover_leave(bar->hover);
        bar->hover = NULL;
        bar->dirty = true;
        bar->dirty_all = true;
    }
    /* Do not arm hiding while the pointer has only moved into this bar's open
     * drop-down: the drop-down itself keeps the bar visible, and
     * bar_dropdown_close() re-arms hiding once it closes. */
    bool ptr_in_dd = bar->dd.open && bar->dd.surface &&
                     wayland_surface_pointer_inside(bar->dd.surface);
    bar_autohide_on_leave(&bar->ah, render_now_ms(), bar->cfg->hide_delay_ms,
                          ptr_in_dd);
}

/* ------------------------------------------------------------------ */
/* Lifecycle                                                           */
/* ------------------------------------------------------------------ */

static void bar_add_widget(Bar *bar, Widget *w) {
    if (!w) return;
    if (bar->nwidgets >= bar->widgets_cap) {
        int nc = bar->widgets_cap ? bar->widgets_cap * 2 : 16;
        Widget **nw = realloc(bar->widgets, (size_t)nc * sizeof(Widget *));
        if (!nw) return;
        bar->widgets = nw;
        bar->widgets_cap = nc;
    }
    bar->widgets[bar->nwidgets++] = w;
}

Bar *bar_create(const Config *cfg, const BarCfg *bcfg, const char *output,
                CompositorBackend *backend, Wl *wl, StateBus *bus) {
    Bar *bar = calloc(1, sizeof(*bar));
    if (!bar) return NULL;
    bar->cfg = cfg;
    bar->bcfg = *bcfg;
    bar->backend = backend;
    bar->wl = wl;
    bar->bus = bus;
    snprintf(bar->output_name, sizeof(bar->output_name), "%s", output);
    snprintf(bar->monitor_name, sizeof(bar->monitor_name), "%s", output);
    bar->state.monitor_name = bar->monitor_name;
    snprintf(bar->menu_widget.name, sizeof(bar->menu_widget.name), "panel-menu");
    bar->menu_widget.bar = bar;
    bar->menu_widget.ops = &g_menu_ops;
    bar->menu_widget.opacity = 100;
    bar->menu_widget.bg_opacity = OPACITY_UNSET;
    bar->menu_widget.dropdown_opacity = OPACITY_UNSET;
    bar->menu_widget.dropdown_bg_opacity = OPACITY_UNSET;
    bar->menu.hover_idx = -1;
    bar_autohide_init(&bar->ah,
                      bcfg->autohide_set ? bcfg->autohide : cfg->autohide);
    bar->dirty = true;
    bar->dirty_all = true;

    /* fonts */
    char fd[160];
    snprintf(fd, sizeof(fd), "%s", cfg->font);
    bar->font = pango_font_description_from_string(fd);
    snprintf(fd, sizeof(fd), "%s", cfg->font_icon);
    bar->icon_font = pango_font_description_from_string(fd);

    /* widgets: left, center, right (dynamic list, no fixed cap) */
    for (int i = 0; i < bcfg->nleft; i++) {
        Widget *w = widget_create(bcfg->left[i], bar);
        if (w) bar_add_widget(bar, w);
    }
    bar->nleft = bar->nwidgets;
    for (int i = 0; i < bcfg->ncenter; i++) {
        Widget *w = widget_create(bcfg->center[i], bar);
        if (w) { w->align_center = true; bar_add_widget(bar, w); }
    }
    bar->ncenter = bar->nwidgets - bar->nleft;
    for (int i = 0; i < bcfg->nright; i++) {
        Widget *w = widget_create(bcfg->right[i], bar);
        if (w) bar_add_widget(bar, w);
    }

    int layer = 2;
    if (strcmp(bcfg->layer, "bottom") == 0) layer = 1;
    else if (strcmp(bcfg->layer, "overlay") == 0) layer = 3;
    else if (strcmp(bcfg->layer, "background") == 0) layer = 0;

    bool vertical = bar_position_is_vertical(bcfg->position);
    bool anchor_right = strcmp(bcfg->position, "right") == 0;
    int thick = bar_cfg_thickness(bcfg);

    WlSurfaceCfg sc = {
        .ns = "mbar",
        .output = output,
        .layer = layer,
        .anchor_top = vertical ? true : (strcmp(bcfg->position, "bottom") != 0),
        .anchor_x = (vertical && anchor_right) ? 1 : 0,
        .full_width = !vertical,
        .full_height = vertical,
        .width = vertical ? thick : 0,
        .height = vertical ? 0 : thick,
        .exclusive = bcfg->exclusive ? thick : 0,
        .margin_x = 0,
        .margin_y = 0,
        .keyboard = false,
    };
    WlCallbacks cb = {
        .configure = bar_configure,
        .button = bar_button,
        .motion = bar_motion,
        .axis = bar_axis,
        .enter = bar_enter,
        .leave = bar_leave,
        .ud = bar,
    };
    bar->surface = wayland_surface_create(wl, &sc, &cb);
    if (!bar->surface) {
        log_warn("bar: cannot create surface for output %s\n", output);
        bar_destroy(bar);
        return NULL;
    }

    bar->state.monitor_count = 0;
    bar->state.client_count = 0;
    bar->state.monitors = NULL;
    bar->state.monitors_cap = 0;
    bar->state.clients = NULL;
    bar->state.clients_cap = 0;
    bar_subscribe(bar);
    return bar;
}

void bar_destroy(Bar *bar) {
    if (!bar) return;
    if (bar->bus && bar->state_sub > 0)
        statebus_unsubscribe(bar->bus, bar->state_sub);
    bar->state_sub = 0;
    bar_dropdown_close(bar);
    bar_dd_destroy(bar);
    for (int i = 0; i < bar->nwidgets; i++) widget_free(bar->widgets[i]);
    free(bar->widgets);
    free(bar->state.monitors);
    free(bar->state.clients);
    bar_layout_free(&bar->lay);
    if (bar->cs) cairo_surface_destroy(bar->cs);
    if (bar->cr) cairo_destroy(bar->cr);
    if (bar->layout) g_object_unref(bar->layout);
    if (bar->font) pango_font_description_free(bar->font);
    if (bar->icon_font) pango_font_description_free(bar->icon_font);
    if (bar->surface) wayland_surface_destroy(bar->surface);
    free(bar);
}

/* ------------------------------------------------------------------ */
/* Refresh / tick                                                      */
/* ------------------------------------------------------------------ */

static bool bar_state_grow(void **ptr, int *cap, int need, size_t elem) {
    if (need <= *cap) return true;
    int nc = *cap ? *cap : 8;
    while (nc < need) nc *= 2;
    void *np = realloc(*ptr, (size_t)nc * elem);
    if (!np) return false;
    *ptr = np;
    *cap = nc;
    return true;
}

void bar_apply_state(Bar *bar, const IpcMonitor *monitors, int monitor_count,
                     const IpcClient *clients, int client_count, long long now_ms) {
    if (!bar) return;
    bar->state.now_ms = now_ms;
    bool mon_changed = false, cli_changed = false;
    if (monitor_count < 0) monitor_count = 0;
    if (client_count < 0) client_count = 0;
    if (monitor_count != bar->state.monitor_count ||
        (monitor_count > 0 &&
         memcmp(bar->state.monitors, monitors,
                sizeof(monitors[0]) * (size_t)monitor_count) != 0)) {
        if (bar_state_grow((void **)&bar->state.monitors,
                           &bar->state.monitors_cap, monitor_count,
                           sizeof(monitors[0])) &&
            monitor_count >= 0) {
            if (monitor_count > 0)
                memcpy(bar->state.monitors, monitors,
                       sizeof(monitors[0]) * (size_t)monitor_count);
            bar->state.monitor_count = monitor_count;
            mon_changed = true;
        }
    }
    if (client_count != bar->state.client_count ||
        (client_count > 0 &&
         memcmp(bar->state.clients, clients,
                sizeof(clients[0]) * (size_t)client_count) != 0)) {
        if (bar_state_grow((void **)&bar->state.clients,
                           &bar->state.clients_cap, client_count,
                           sizeof(clients[0])) &&
            client_count >= 0) {
            if (client_count > 0)
                memcpy(bar->state.clients, clients,
                       sizeof(clients[0]) * (size_t)client_count);
            bar->state.client_count = client_count;
            cli_changed = true;
        }
    }
    if (mon_changed) bar_state_changed(bar, STATEBUS_TOPIC_MONITORS);
    if (cli_changed) bar_state_changed(bar, STATEBUS_TOPIC_CLIENTS);
}

void bar_refresh(Bar *bar, long long now_ms) {
    if (!bar || !bar->backend) return;
    IpcMonitor *mon = NULL;
    int nmon = 0, mon_cap = 0;
    char *json = NULL;
    if (backend_query(bar->backend, "get all-monitors", &json)) {
        backend_parse_monitors(bar->backend, json, &mon, &nmon, &mon_cap);
        free(json);
    }
    IpcClient *cli = NULL;
    int ncli = 0, cli_cap = 0;
    json = NULL;
    if (backend_query(bar->backend, "get all-clients", &json)) {
        backend_parse_clients(bar->backend, json, &cli, &ncli, &cli_cap);
        free(json);
    }
    bar_apply_state(bar, mon, nmon, cli, ncli, now_ms);
    free(mon);
    free(cli);
}

bool bar_should_autohide(const Bar *bar, long long now) {
    if (!bar) return false;
    bool ptr_in_dd = bar->dd.ptr_inside ||
                     (bar->dd.open && bar->dd.surface &&
                      wayland_surface_pointer_inside(bar->dd.surface));
    return bar_autohide_should_hide(&bar->ah, now, bar->dd.open, ptr_in_dd);
}

void bar_tick(Bar *bar, long long now_ms) {
    if (!bar) return;
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (w->next_tick && now_ms >= w->next_tick) {
            w->next_tick = 0;
            /* Only redraw when the widget's tick actually requests one
             * (widgets call bar_redraw() when their content changed). */
            bool prev_dirty = bar->dirty;
            bar->dirty = false;
            if (w->ops->tick) w->ops->tick(w, now_ms);
            bool tick_dirty = bar->dirty;
            if (tick_dirty) bar->dirty_all = true;
            bar->dirty = prev_dirty || tick_dirty;
        }
    }
    if (bar->dd.open && bar->dd.close_at && now_ms >= bar->dd.close_at) {
        bar_dropdown_close(bar);
    }
    /* While a drop-down is open the bar must stay visible: drop any pending
     * hide timer instead of hiding and losing the popup's anchor. */
    if (bar->dd.open && bar->ah.hide_at) bar->ah.hide_at = 0;
    if (bar_should_autohide(bar, now_ms)) {
        bar_autohide_hide(&bar->ah);
        wayland_surface_set_exclusive(bar->surface, 0);
        /* Keep a 3px *input* sliver at the edge so the pointer can reveal
         * the bar again; the sliver itself is drawn transparent, so the bar
         * is visually fully hidden. */
        int thick = bar_cfg_thickness(&bar->bcfg);
        int mx = 0, my = 0;
        bar_autohide_hidden_margin(bar->bcfg.position, thick, &mx, &my);
        wayland_surface_set_margin(bar->surface, mx, my);
        bar->dirty = true;
        bar->dirty_all = true;
    }
}

long long bar_next_deadline(Bar *bar, long long now_ms) {
    (void)now_ms;
    long long best = 0;
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (w->next_tick && (!best || w->next_tick < best)) best = w->next_tick;
    }
    if (bar->dd.open && bar->dd.close_at &&
        (!best || bar->dd.close_at < best)) best = bar->dd.close_at;
    if (bar->ah.enabled && !bar->ah.hidden && bar->ah.hide_at &&
        (!best || bar->ah.hide_at < best)) best = bar->ah.hide_at;
    return best;
}

struct Widget **bar_widgets(Bar *bar, int *count) {
    if (count) *count = bar->nwidgets;
    return bar->widgets;
}
