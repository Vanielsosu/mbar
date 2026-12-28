/* bar.c — one layer-shell bar per (BarCfg, output): widget lifecycle, state
 * refresh, selective redraw/damage, pointer routing and auto-hide.
 * Layout geometry lives in bar_layout.c, the auto-hide state machine in
 * bar_autohide.c, and the drop-down surface in bar_dropdown.c. */

#include "log.h"
#include "bar.h"
#include "bar_internal.h"
#include "core/vec.h"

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
const char *bar_output_name(const Bar *bar) {
    return bar ? bar->output_name : "";
}
bool bar_is_hidden(const Bar *bar) {
    return bar && (bar->manual_hidden || bar->ah.hidden);
}
static void bar_start_slide(Bar *bar, bool hiding, long long now_ms);
void bar_set_hidden(Bar *bar, bool hidden) {
    if (!bar) return;
    if (hidden) {
        bar->manual_hidden = true;
        bar_dropdown_close(bar);
        bar_tip_hide(bar);
        bar_start_slide(bar, true, render_now_ms());
    } else {
        bool was = bar->manual_hidden || bar->ah.hidden ||
                   (bar->ah_animating && bar->ah_hiding);
        bar->manual_hidden = false;
        if (was) bar_start_slide(bar, false, render_now_ms());
    }
}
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

bool bar_widget_hovered(Bar *bar, Widget *w) {
    return bar && w && (bar->hover == w || w->hovered);
}

void bar_set_panel_ops(Bar *bar, const BarPanelOps *ops, void *ud) {
    if (!bar) return;
    if (ops) bar->panel_ops = *ops;
    else memset(&bar->panel_ops, 0, sizeof(bar->panel_ops));
    bar->panel_ops_ud = ops ? ud : NULL;
}

/* ------------------------------------------------------------------ */
/* Unused-space context menu + Quick settings submenu                  */
/* ------------------------------------------------------------------ */

#define MENU_CARD_PAD_Y 4
#define MENU_MIN_W 228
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

struct MenuRow {
    int kind;
    char label[128];
    char value[32];
    char cmd[512];
};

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
    return VEC_PUSH(*rows, *n, *cap, 12, *row);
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

typedef struct {
    int start;
    int end;
    int y;
    int h;
} MenuCard;

static bool menu_next_card(const MenuRow *rows, int n, int *pos, int *cy,
                           MenuCard *out) {
    int i = *pos;
    while (i < n && rows[i].kind == MENU_ROW_SEP) i++;
    if (i >= n) {
        *pos = n;
        return false;
    }
    int start = i;
    while (i < n && rows[i].kind != MENU_ROW_SEP) i++;
    int y = (*cy > DD_PAD) ? (*cy + DD_CARD_GAP) : DD_PAD;
    int h = MENU_CARD_PAD_Y * 2 + (i - start) * DD_ROW_H;
    out->start = start;
    out->end = i;
    out->y = y;
    out->h = h;
    *cy = y + h;
    *pos = i;
    return true;
}

static int menu_row_at(const MenuRow *rows, int n, int width, int x, int y) {
    if (!rows || n <= 0 || x < 0 || y < DD_PAD) return -1;
    if (width > 0 && (x < DD_PAD + 4 || x >= width - DD_PAD - 4)) return -1;
    int pos = 0, cy = DD_PAD;
    MenuCard c;
    while (menu_next_card(rows, n, &pos, &cy, &c)) {
        int rtop = c.y + MENU_CARD_PAD_Y;
        int rbot = c.y + c.h - MENU_CARD_PAD_Y;
        if (y >= rtop && y < rbot) {
            int idx = c.start + (y - rtop) / DD_ROW_H;
            return idx < c.end ? idx : -1;
        }
    }
    return -1;
}

static void menu_free_rows(Bar *bar) {
    if (!bar) return;
    free(bar->menu.rows);
    bar->menu.rows = NULL;
    bar->menu.nrows = 0;
}

static void menu_rebuild_rows(Bar *bar) {
    if (!bar) return;
    MenuRow *rows = NULL;
    int n = menu_build_rows(bar, &rows);
    free(bar->menu.rows);
    bar->menu.rows = rows;
    bar->menu.nrows = n;
}

static void menu_dd_size(Widget *w, int *width, int *height) {
    Bar *bar = w->bar;
    menu_rebuild_rows(bar);
    const MenuRow *rows = bar->menu.rows;
    int n = bar->menu.nrows;
    int max_w = 0;
    int pos = 0, cy = DD_PAD;
    MenuCard c;
    while (menu_next_card(rows, n, &pos, &cy, &c)) {
        for (int i = c.start; i < c.end; i++) {
            int rw = menu_measure_text(bar, rows[i].label);
            if (rows[i].value[0])
                rw += 24 + menu_measure_text(bar, rows[i].value);
            if (rw > max_w) max_w = rw;
        }
    }
    int dw = max_w + (DD_PAD + DD_CARD_PAD) * 2;
    if (dw < MENU_MIN_W) dw = MENU_MIN_W;
    if (dw > MENU_MAX_W) dw = MENU_MAX_W;
    int h = cy + DD_PAD;
    int min_h = DD_PAD * 2 + MENU_CARD_PAD_Y * 2 + DD_ROW_H;
    if (h < min_h) h = min_h;
    *width = dw;
    *height = h;
}

static void menu_dd_draw(Widget *w, cairo_t *cr, int width, int height) {
    Bar *bar = w->bar;
    PangoLayout *layout = bar_dd_layout(bar);
    dd_draw_popup_bg(cr, width, height, bar_dd_bg_opacity(bar, w));

    pango_layout_set_font_description(layout, bar_font(bar));
    if (!bar->menu.rows) menu_rebuild_rows(bar);
    const MenuRow *rows = bar->menu.rows;
    int n = bar->menu.nrows;
    int card_w = width - DD_PAD * 2;
    if (card_w <= 0) return;

    int pos = 0, cy = DD_PAD;
    MenuCard c;
    while (menu_next_card(rows, n, &pos, &cy, &c)) {
        dd_draw_card(cr, DD_PAD, c.y, card_w, c.h);
        for (int i = c.start; i < c.end; i++) {
            int ry = c.y + MENU_CARD_PAD_Y + (i - c.start) * DD_ROW_H;
            if (i > c.start && i != bar->menu.hover_idx &&
                (i - 1) != bar->menu.hover_idx) {
                dd_draw_sep(cr, DD_PAD + DD_CARD_PAD, ry,
                            card_w - DD_CARD_PAD * 2);
            }
            if (i == bar->menu.hover_idx && card_w > 8) {
                dd_draw_hover_rect(cr, DD_PAD + 4, ry + 1,
                                   card_w - 8, DD_ROW_H - 2, 6.0);
            }
            int val_w = 0;
            if (rows[i].value[0]) {
                val_w = menu_measure_text(bar, rows[i].value);
                const char *vcol = "@dd_header";
                if (strcmp(rows[i].value, "ON") == 0) vcol = "@accent";
                else if (strcmp(rows[i].value, "OFF") == 0) vcol = "@dd_text_dim";
                else if (rows[i].kind == MENU_ROW_THEME)
                    vcol = strcmp(rows[i].value, "none") == 0
                               ? "@dd_text_dim" : "@accent";
                draw_text(cr, layout, rows[i].value,
                          width - DD_PAD - DD_CARD_PAD - val_w, ry,
                          val_w + 4, DD_ROW_H, vcol, false);
            }
            int label_w = card_w - DD_CARD_PAD * 2 -
                          (val_w > 0 ? val_w + 16 : 0);
            if (label_w < 16) label_w = 16;
            const char *lcol = rows[i].kind == MENU_ROW_BACK
                                   ? "@accent" : "@dd_text";
            draw_text(cr, layout, rows[i].label,
                      DD_PAD + DD_CARD_PAD, ry, label_w, DD_ROW_H,
                      lcol, false);
        }
    }
}

static const char *menu_next_theme(const char *cur) {
    if (!cur || strcmp(cur, "none") == 0) return "auto";
    if (strcmp(cur, "auto") == 0) return "gtk";
    if (strcmp(cur, "gtk") == 0) return "qt";
    return "none";
}

static bool menu_activate_row(Bar *bar, int idx) {
    if (!bar || idx < 0 || idx >= bar->menu.nrows) return false;
    MenuRow chosen = bar->menu.rows[idx];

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
            int outer_margin = bar_position_is_vertical(bar->bcfg.position)
                                   ? bar->bcfg.margin_x : bar->bcfg.margin_y;
            wayland_surface_set_margin(bar->surface,
                                       bar->bcfg.margin_x, bar->bcfg.margin_y);
            wayland_surface_set_exclusive(bar->surface,
                    bar_effective_exclusive(thick, outer_margin,
                                            bar->bcfg.exclusive));
            bar_redraw(bar);
        }
        menu_rebuild_rows(bar);
        bar_dropdown_redraw(bar);
        return true;
    case MENU_ROW_THEME:
        if (bar->panel_ops.set_theme) {
            const char *cur = bar->panel_ops.theme
                                  ? bar->panel_ops.theme(bar->panel_ops_ud)
                                  : "none";
            bar->panel_ops.set_theme(bar->panel_ops_ud, menu_next_theme(cur));
        }
        menu_rebuild_rows(bar);
        bar_dropdown_redraw(bar);
        return true;
    case MENU_ROW_WALLPAPER:
        if (bar->panel_ops.set_wallpaper_enabled) {
            bool cur = bar->panel_ops.wallpaper_enabled &&
                       bar->panel_ops.wallpaper_enabled(bar->panel_ops_ud);
            bar->panel_ops.set_wallpaper_enabled(bar->panel_ops_ud, !cur);
        }
        menu_rebuild_rows(bar);
        bar_dropdown_redraw(bar);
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

static bool menu_dd_click(Widget *w, uint32_t button, int x, int y) {
    if (button != BTN_LEFT) return false;
    Bar *bar = w->bar;
    if (!bar->menu.rows) menu_rebuild_rows(bar);
    int idx = menu_row_at(bar->menu.rows, bar->menu.nrows,
                          bar_dropdown_width(bar), x, y);
    return menu_activate_row(bar, idx);
}

static bool menu_dd_key(Widget *w, uint32_t key, uint32_t state,
                        const char *utf8, uint32_t sym, uint32_t mods) {
    (void)utf8; (void)sym;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return false;
    Bar *bar = w->bar;
    if (!bar->menu.rows) menu_rebuild_rows(bar);
    int n = bar->menu.nrows;
    if (n <= 0) return false;

    if ((key == KEY_LEFT || key == KEY_BACKSPACE) && bar->menu.settings_view) {
        bar->menu.settings_view = false;
        bar->menu.hover_idx = -1;
        bar_dropdown_open_at(bar, &bar->menu_widget, bar->dd.anchor_x);
        return true;
    }
    int dir = 0;
    if (key == KEY_DOWN || key == KEY_J ||
        (key == KEY_TAB && !(mods & WL_MOD_SHIFT))) {
        dir = 1;
    } else if (key == KEY_UP || key == KEY_K ||
               (key == KEY_TAB && (mods & WL_MOD_SHIFT))) {
        dir = -1;
    }
    if (dir != 0) {
        int cur = bar->menu.hover_idx;
        for (int step = 0; step < n; step++) {
            if (cur < 0 || cur >= n) cur = (dir > 0) ? 0 : (n - 1);
            else cur = (cur + dir + n) % n;
            if (bar->menu.rows[cur].kind != MENU_ROW_SEP) {
                bar->menu.hover_idx = cur;
                return true;
            }
        }
        return false;
    }
    if (key == KEY_ENTER || key == KEY_KPENTER || key == KEY_SPACE) {
        if (bar->menu.hover_idx >= 0 && bar->menu.hover_idx < n)
            return menu_activate_row(bar, bar->menu.hover_idx);
        return false;
    }
    return false;
}

static int menu_dd_hover_id(Widget *w, int x, int y) {
    Bar *bar = w->bar;
    if (!bar || x < 0 || y < 0) return -1;
    int dd_w = bar_dropdown_width(bar);
    int dd_h = bar_dropdown_height(bar);
    if ((dd_w > 0 && x >= dd_w) || (dd_h > 0 && y >= dd_h)) return -1;
    return menu_row_at(bar->menu.rows, bar->menu.nrows, dd_w, x, y);
}

static void menu_dd_motion(Widget *w, int x, int y) {
    Bar *bar = w->bar;
    bar->menu.hover_idx = menu_dd_hover_id(w, x, y);
}

static void menu_dd_close(Widget *w) {
    Bar *bar = w->bar;
    if (!bar) return;
    bar->menu.settings_view = false;
    bar->menu.hover_idx = -1;
    menu_free_rows(bar);
}

static const struct WidgetOps g_menu_ops = {
    .dropdown_size = menu_dd_size,
    .dropdown_draw = menu_dd_draw,
    .dropdown_click = menu_dd_click,
    .dropdown_motion = menu_dd_motion,
    .dropdown_key = menu_dd_key,
    .dropdown_hover_id = menu_dd_hover_id,
    .dropdown_close = menu_dd_close,
    .dynamic_dropdown_height = true,
};

/* Widget under a bar-local coordinate, or NULL when in a gap. */
static Widget *widget_at(Bar *bar, int x) {
    LayoutBox *b = bar_layout_hit(&bar->lay, x, 0);
    return b ? b->widget : NULL;
}

void bar_apply_keyboard_layout(Bar *bar, const char *layout) {
    if (!bar || !layout || !layout[0]) return;
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (w->ops && w->ops->child_count && w->ops->child_at) {
            int nc = w->ops->child_count(w);
            for (int j = 0; j < nc; j++) {
                Widget *ch = w->ops->child_at(w, j);
                if (ch) keyboard_widget_apply_layout(ch, layout);
            }
        } else {
            keyboard_widget_apply_layout(w, layout);
        }
    }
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

static int bar_outer_margin(const BarCfg *bcfg) {
    if (!bcfg) return 0;
    return bar_position_is_vertical(bcfg->position)
               ? bcfg->margin_x : bcfg->margin_y;
}

static bool bar_widget_owns(Widget *w, const Widget *target) {
    if (!w || !target) return false;
    if (w == target) return true;
    return w->ops && w->ops->owns_widget && w->ops->owns_widget(w, target);
}

static void bar_update_cursor(Bar *bar, Widget *w, int wx, int wy) {
    if (!bar || !bar->surface) return;
    WlCursorShape shape = WL_CURSOR_DEFAULT;
    if (w && w->ops && w->ops->cursor) {
        WidgetCursor wc = w->ops->cursor(w, wx, wy);
        if ((int)wc >= (int)WL_CURSOR_DEFAULT &&
            (int)wc <= (int)WL_CURSOR_GRABBING)
            shape = (WlCursorShape)wc;
    }
    if (shape != bar->last_cursor) {
        bar->last_cursor = shape;
        wayland_surface_set_cursor(bar->surface, shape);
    }
}

static void bar_mark_widget_dirty_ptr(Bar *bar, Widget *w);

static bool bar_widget_has_hover_pill(const Widget *w) {
    if (!w || !w->ops || w->ops->hit_child) return false;
    return w->ops->click || w->ops->dropdown_size ||
           w->ops->scroll || w->ops->press;
}

static void bar_hover_set_target(Bar *bar, Widget *new_hover, long long now_ms) {
    if (!bar) return;
    if (!bar->cfg || !bar->cfg->animations) {
        if (bar->hover_anim_w && bar->hover_anim_w != new_hover)
            bar_mark_widget_dirty_ptr(bar, bar->hover_anim_w);
        bar->hover_anim_w = new_hover;
        bar->hover_alpha = new_hover ? 1.0 : 0.0;
        bar->hover_anim_start = 0;
        return;
    }
    if (new_hover && bar_widget_has_hover_pill(new_hover)) {
        if (bar->hover_anim_w == new_hover) {
            bar->hover_from = bar->hover_alpha;
        } else {
            if (bar->hover_anim_w)
                bar_mark_widget_dirty_ptr(bar, bar->hover_anim_w);
            bar->hover_anim_w = new_hover;
            bar->hover_from = 0.0;
            bar->hover_alpha = 0.0;
        }
        bar->hover_to = 1.0;
        bar->hover_anim_start = now_ms;
    } else if (bar->hover_anim_w) {
        bar->hover_from = bar->hover_alpha;
        bar->hover_to = 0.0;
        bar->hover_anim_start = now_ms;
    }
}

static void bar_draw_hover_pill(Bar *bar, Widget *w) {
    bool hover_on = bar->bcfg.hover_set ? bar->bcfg.hover : true;
    if (!hover_on || w->opacity <= 0) return;
    if (!bar_widget_has_hover_pill(w)) return;
    double anim_mul = 1.0;
    if (bar->cfg && bar->cfg->animations) {
        if (bar->hover_anim_w != w || bar->hover_alpha <= 0.001) return;
        anim_mul = bar->hover_alpha;
    } else {
        if (bar->hover != w) return;
    }
    double hr, hg, hb, ha;
    if (!parse_color(bar->bcfg.hover_bg, &hr, &hg, &hb, &ha)) return;
    cairo_set_source_rgba(bar->cr, hr, hg, hb, ha * anim_mul);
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
    if (bar->ah.hidden || (bar->manual_hidden && !bar->ah_animating)) return;

    int bar_op = config_bar_opacity(bar->cfg, &bar->bcfg);
    if (bar_op <= 0) return;
    bool use_group = bar_op < 100;
    if (use_group) cairo_push_group(bar->cr);

    bool has_round = bar->bcfg.round > 0;
    if (has_round) {
        cairo_save(bar->cr);
        draw_rounded_rect(bar->cr, 0, 0, bar->width, bar->height,
                          bar->bcfg.round);
        cairo_clip(bar->cr);
    }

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
        if (has_round) cairo_restore(bar->cr);
        if (bar->bcfg.border && bar->bcfg.border_width > 0) {
            draw_rounded_rect_stroke(bar->cr, 0, 0, bar->width, bar->height,
                                     bar->bcfg.round, bar->bcfg.border_width,
                                     bar->bcfg.border_color, OPACITY_UNSET);
        }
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
    if (has_round) cairo_restore(bar->cr);
    if (bar->bcfg.border && bar->bcfg.border_width > 0) {
        draw_rounded_rect_stroke(bar->cr, 0, 0, bar->width, bar->height,
                                 bar->bcfg.round, bar->bcfg.border_width,
                                 bar->bcfg.border_color, OPACITY_UNSET);
    }
    if (use_group) {
        cairo_pop_group_to_source(bar->cr);
        cairo_paint_with_alpha(bar->cr, opacity_to_alpha(bar_op));
    }
}

static void bar_mark_widget_dirty_idx(Bar *bar, int idx) {
    if (!bar || idx < 0 || idx >= bar->nwidgets) return;
    bar->dirty = true;
    if (!bar->dirty_widgets || !bar->configured) {
        bar->dirty_all = true;
        return;
    }
    bar->dirty_widgets[idx] = true;
    bar->has_dirty_widgets = true;
}

static void bar_mark_widget_dirty_ptr(Bar *bar, Widget *w) {
    if (!bar || !w) return;
    for (int i = 0; i < bar->nwidgets; i++) {
        if (bar_widget_owns(bar->widgets[i], w)) {
            bar_mark_widget_dirty_idx(bar, i);
            return;
        }
    }
    bar->dirty = true;
    bar->dirty_all = true;
}

static void bar_clear_dirty_widgets(Bar *bar) {
    if (!bar) return;
    if (bar->has_dirty_widgets && bar->dirty_widgets && bar->nwidgets > 0)
        memset(bar->dirty_widgets, 0, (size_t)bar->nwidgets * sizeof(bool));
    bar->has_dirty_widgets = false;
}

static bool bar_widget_is_dirty(const Bar *bar, int idx) {
    const Widget *w = bar->widgets[idx];
    if (w->topics & bar->dirty_topics) return true;
    return bar->has_dirty_widgets && bar->dirty_widgets && bar->dirty_widgets[idx];
}

/* Repaint only the widgets matched by dirty_topics or dirty_widgets. Returns
 * false when the layout would change (measured width differs) and a full
 * redraw is required. Sets bar->dmg_* to the surface-coordinate union of
 * repainted widget rectangles. */
bool bar_draw_topics(Bar *bar) {
    bar->dmg_w = 0;
    bar->dmg_h = 0;
    if (!bar->dirty_topics && !bar->has_dirty_widgets) return true;
    if (bar->ah.hidden || (bar->manual_hidden && !bar->ah_animating)) return false; /* hidden bar: full redraw is a cheap clear */
    int bar_op = config_bar_opacity(bar->cfg, &bar->bcfg);
    if (bar_op <= 0) return true; /* fully transparent bar */

    bool vert = bar_is_vertical(bar);
    bool upright = bar_is_upright(bar);
    int len = bar_len(bar);
    int thick = bar_thick(bar);

    /* Geometry check first: any dirty widget that changed width moves its
     * neighbours, so the whole bar must be laid out again. Also fall back to
     * a full redraw when a dirty slice could touch a rounded corner or panel
     * border, avoiding clipped-corner or erased-border artifacts. */
    bool has_border4 = bar->bcfg.border && bar->bcfg.border_width > 0;
    int rad = bar->bcfg.round > 0 ? bar->bcfg.round : 0;
    for (int i = 0; i < bar->nwidgets; i++) {
        if (!bar_widget_is_dirty(bar, i)) continue;
        Widget *w = bar->widgets[i];
        if (has_border4) return false;
        if (rad > 0 && (w->x < rad || w->x + w->width > len - rad))
            return false;
        int mw = w->ops->measure ? w->ops->measure(w, thick) : 0;
        if (mw < w->width_min) mw = w->width_min;
        if (mw != w->width) return false;
    }

    if (upright) {
        int row_h = bar_upright_row_height(&bar->bcfg);
        int dy0 = -1, dy1 = -1;
        for (int i = 0; i < bar->nwidgets; i++) {
            if (!bar_widget_is_dirty(bar, i)) continue;
            Widget *w = bar->widgets[i];
            int ry = w->x;
            int rh = w->width;
            if (ry < 0) { rh += ry; ry = 0; }
            if (ry + rh > bar->height) rh = bar->height - ry;
            if (rh <= 0) continue;
            if (dy1 < 0) { dy0 = ry; dy1 = ry + rh; }
            else {
                if (ry < dy0) dy0 = ry;
                if (ry + rh > dy1) dy1 = ry + rh;
            }

            cairo_save(bar->cr);
            cairo_rectangle(bar->cr, 0, ry, bar->width, rh);
            cairo_clip(bar->cr);

            cairo_set_operator(bar->cr, CAIRO_OPERATOR_SOURCE);
            cairo_set_source_rgba(bar->cr, 0, 0, 0, 0);
            cairo_paint(bar->cr);
            cairo_set_operator(bar->cr, CAIRO_OPERATOR_OVER);

            if (bar_op < 100) cairo_push_group(bar->cr);
            bar_fill_background(bar, 0, ry, bar->width, rh);
            w->height = row_h;
            bar_draw_hover_pill(bar, w);
            if (w->ops->draw) {
                int saved_w = w->width;
                w->width = thick;
                bar_draw_widget(bar, w, 0, ry, thick, rh, 0, w->x, row_h);
                w->width = saved_w;
            }
            bar_draw_borders_upright(bar);
            if (bar_op < 100) {
                cairo_pop_group_to_source(bar->cr);
                cairo_paint_with_alpha(bar->cr, opacity_to_alpha(bar_op));
            }
            cairo_restore(bar->cr);
        }
        if (dy1 < 0) return true;
        bar->dmg_x = 0;
        bar->dmg_y = dy0;
        bar->dmg_w = bar->width;
        bar->dmg_h = dy1 - dy0;
        return true;
    }

    cairo_save(bar->cr);
    if (vert) {
        cairo_translate(bar->cr, (double)bar->width, 0.0);
        cairo_rotate(bar->cr, M_PI / 2.0);
        if (bar->layout) pango_cairo_update_layout(bar->cr, bar->layout);
    }

    int dx0 = -1, dx1 = -1;
    for (int i = 0; i < bar->nwidgets; i++) {
        if (!bar_widget_is_dirty(bar, i)) continue;
        Widget *w = bar->widgets[i];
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

static bool rect_empty(BarRect r) { return r.w <= 0 || r.h <= 0; }

static BarRect rect_clamp(BarRect r, int max_w, int max_h) {
    if (r.x < 0) { r.w += r.x; r.x = 0; }
    if (r.y < 0) { r.h += r.y; r.y = 0; }
    if (r.x + r.w > max_w) r.w = max_w - r.x;
    if (r.y + r.h > max_h) r.h = max_h - r.y;
    if (r.w <= 0 || r.h <= 0) return (BarRect){0, 0, 0, 0};
    return r;
}

static BarRect rect_union(BarRect a, BarRect b) {
    if (rect_empty(a)) return b;
    if (rect_empty(b)) return a;
    int x0 = a.x < b.x ? a.x : b.x;
    int y0 = a.y < b.y ? a.y : b.y;
    int ax1 = a.x + a.w, bx1 = b.x + b.w;
    int ay1 = a.y + a.h, by1 = b.y + b.h;
    int x1 = ax1 > bx1 ? ax1 : bx1;
    int y1 = ay1 > by1 ? ay1 : by1;
    return (BarRect){x0, y0, x1 - x0, y1 - y0};
}

static bool rect_overlaps(BarRect a, BarRect b) {
    if (rect_empty(a) || rect_empty(b)) return false;
    return a.x <= b.x + b.w && b.x <= a.x + a.w &&
           a.y <= b.y + b.h && b.y <= a.y + a.h;
}

static void bar_copy_rect(unsigned char *dst, int dst_stride,
                          const unsigned char *src, int src_stride,
                          int surf_w, BarRect r) {
    if (rect_empty(r)) return;
    if (r.x == 0 && r.w == surf_w &&
        dst_stride == src_stride && dst_stride == surf_w * 4) {
        memcpy(dst + (size_t)r.y * (size_t)dst_stride,
               src + (size_t)r.y * (size_t)src_stride,
               (size_t)r.h * (size_t)dst_stride);
        return;
    }
    size_t xoff = (size_t)r.x * 4;
    size_t row_bytes = (size_t)r.w * 4;
    for (int row = r.y; row < r.y + r.h; row++) {
        memcpy(dst + (size_t)row * (size_t)dst_stride + xoff,
               src + (size_t)row * (size_t)src_stride + xoff,
               row_bytes);
    }
}

static bool bar_blit_damage(Bar *bar, int x, int y, int w, int h) {
    if (!bar->cs || cairo_surface_status(bar->cs) != CAIRO_STATUS_SUCCESS)
        return false;
    BarRect full_rect = {0, 0, bar->width, bar->height};
    BarRect dmg = rect_clamp((BarRect){x, y, w, h}, bar->width, bar->height);
    bool full_frame = rect_empty(dmg) ||
                      (dmg.x == 0 && dmg.y == 0 &&
                       dmg.w == bar->width && dmg.h == bar->height);
    if (full_frame) dmg = full_rect;

    void *pixels = NULL;
    int32_t stride = 0;
    struct wl_buffer *buf = wayland_surface_acquire(bar->surface,
            (uint32_t)bar->width, (uint32_t)bar->height, &pixels, &stride);
    if (!buf || !pixels) {
        /* bar->cs was already updated; propagate this damage to any tracked
         * SHM buffers so a subsequent partial blit stays coherent. */
        for (int i = 0; i < 2; i++) {
            if (!bar->shm_slots[i].buf) continue;
            if (full_frame)
                bar->shm_slots[i].full_sync = true;
            else if (!bar->shm_slots[i].full_sync)
                bar->shm_slots[i].dirty =
                    rect_union(bar->shm_slots[i].dirty, dmg);
        }
        return false;
    }
    unsigned char *src = cairo_image_surface_get_data(bar->cs);
    int src_stride = cairo_image_surface_get_stride(bar->cs);
    if (!src || src_stride <= 0) return false;

    /* Track each of Wayland's double-buffered SHM buffers independently: a
     * newly seen buffer requires a full initial copy, while a reused buffer
     * only needs its missed damage (from prior frame(s) on the other buffer)
     * plus the current frame's damage rect. */
    int idx = -1;
    for (int i = 0; i < 2; i++) {
        if (bar->shm_slots[i].buf == buf) { idx = i; break; }
    }
    if (idx < 0) {
        idx = bar->shm_slots[0].buf == NULL ? 0
            : bar->shm_slots[1].buf == NULL ? 1 : 0;
        bar->shm_slots[idx].buf = buf;
        bar->shm_slots[idx].full_sync = true;
        bar->shm_slots[idx].dirty = (BarRect){0, 0, 0, 0};
    }

    unsigned char *dst = (unsigned char *)pixels;
    if (full_frame || bar->shm_slots[idx].full_sync) {
        bar_copy_rect(dst, stride, src, src_stride, bar->width, full_rect);
    } else {
        BarRect missed = rect_clamp(bar->shm_slots[idx].dirty,
                                    bar->width, bar->height);
        if (rect_empty(missed)) {
            bar_copy_rect(dst, stride, src, src_stride, bar->width, dmg);
        } else if (rect_overlaps(missed, dmg)) {
            bar_copy_rect(dst, stride, src, src_stride, bar->width,
                          rect_union(missed, dmg));
        } else {
            bar_copy_rect(dst, stride, src, src_stride, bar->width, missed);
            bar_copy_rect(dst, stride, src, src_stride, bar->width, dmg);
        }
    }

    bar->shm_slots[idx].full_sync = false;
    bar->shm_slots[idx].dirty = (BarRect){0, 0, 0, 0};
    int other = 1 - idx;
    if (bar->shm_slots[other].buf) {
        if (full_frame)
            bar->shm_slots[other].full_sync = true;
        else if (!bar->shm_slots[other].full_sync)
            bar->shm_slots[other].dirty =
                rect_union(bar->shm_slots[other].dirty, dmg);
    }

    if (!rect_empty(dmg))
        wayland_surface_commit_damage(bar->surface, buf,
                                      dmg.x, dmg.y, dmg.w, dmg.h);
    else
        wayland_surface_commit(bar->surface, buf);
    bar->dirty = false;
    return true;
}

void bar_render_if_dirty(Bar *bar) {
    if (!bar) return;
    bool bar_painted = false;
    if (bar->configured && bar->dirty) {
        bool full = bar->dirty_all ||
                    (bar->dirty_topics == 0 && !bar->has_dirty_widgets);
        if (!full) {
            if (!bar_draw_topics(bar)) full = true;
        }
        if (full) bar_draw_content(bar);
        if (!full && (bar->dmg_w <= 0 || bar->dmg_h <= 0)) {
            /* No widget on this bar matched the dirty set: skip blit/commit. */
            bar->dirty = false;
            bar->dirty_all = false;
            bar->dirty_topics = 0;
            bar_clear_dirty_widgets(bar);
        } else {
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
                bar_clear_dirty_widgets(bar);
                bar_painted = true;
            }
        }
    }
    /* Repaint an open drop-down either in lockstep with a bar repaint or when
     * marked dirty, always paced to wl_surface.frame (33 ms fallback) so rapid
     * ticks/events never double-commit onto busy SHM buffers. */
    if (bar->dd.open && bar->dd.configured && (bar_painted || bar->dd.dirty)) {
        if (!bar->dd.frame_pending ||
            render_now_ms() - bar->dd.last_draw_ms >= 33) {
            bar_dd_draw(bar);
        } else {
            bar->dd.dirty = true;
        }
    }
    bar_tip_draw_if_dirty(bar);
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
    memset(bar->shm_slots, 0, sizeof(bar->shm_slots));
    /* Autohide bars start visible, then hide after hide_delay_ms even if the
     * pointer never enters them (the first leave event would otherwise be
     * required to arm the timer). */
    bar_autohide_arm(&bar->ah, render_now_ms(), bar->cfg->hide_delay_ms);
}

static void bar_update_hover(Bar *bar, int sx, int sy, int lx, int ly) {
    Widget *hit = widget_at(bar, lx);
    if (hit != bar->hover) {
        Widget *prev = bar->hover;
        bool prev_dirty = bar->dirty;
        bool prev_dirty_all = bar->dirty_all;
        bar->dirty = false;
        bar->dirty_all = false;
        if (prev) {
            prev->hovered = false;
            if (prev->ops->hover_leave)
                prev->ops->hover_leave(prev);
        }
        bar->hover = hit;
        if (hit) {
            hit->hovered = true;
            if (hit->ops->hover_enter) {
                int wx = 0, wy = 0;
                bar_widget_local(bar, hit, sx, sy, lx, ly, &wx, &wy);
                hit->ops->hover_enter(hit, wx, wy);
            }
        }
        bar->dirty = prev_dirty;
        bar->dirty_all = prev_dirty_all;
        bar_hover_set_target(bar, hit, render_now_ms());
        if (prev) bar_mark_widget_dirty_ptr(bar, prev);
        if (hit) bar_mark_widget_dirty_ptr(bar, hit);
    }
    int wx = 0, wy = 0;
    if (hit) {
        bar_widget_local(bar, hit, sx, sy, lx, ly, &wx, &wy);
        if (hit->ops->motion) {
            bool prev_dirty = bar->dirty;
            bool prev_dirty_all = bar->dirty_all;
            bar->dirty = false;
            bar->dirty_all = false;
            hit->ops->motion(hit, wx, wy);
            bool motion_dirty = bar->dirty;
            bar->dirty = prev_dirty;
            bar->dirty_all = prev_dirty_all;
            if (motion_dirty)
                bar_mark_widget_dirty_ptr(bar, hit);
        }
        bar_tip_arm(bar, hit, lx, wx, wy, render_now_ms());
    } else {
        bar_tip_hide(bar);
    }
    bar_update_cursor(bar, hit, wx, wy);
}

static void bar_button(WlSurface *s, uint32_t button, uint32_t state,
                       int32_t x, int32_t y, void *ud) {
    (void)s;
    Bar *bar = ud;
    int lx = 0, ly = 0;
    bar_pointer_logical(bar, x, y, &lx, &ly);
    bar->ptr_x = lx;
    bar->ptr_y = ly;

    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
        if (bar->grab_widget && button == bar->grab_button) {
            Widget *gw = bar->grab_widget;
            bar->grab_widget = NULL;
            bar->grab_button = 0;
            int wx = 0, wy = 0;
            bar_widget_local(bar, gw, x, y, lx, ly, &wx, &wy);
            bool inside = bar->ptr_inside &&
                          x >= 0 && x < bar->width &&
                          y >= 0 && y < bar->height;
            if (gw->ops && gw->ops->release)
                gw->ops->release(gw, button, wx, wy, inside);
            if (bar->ptr_inside) {
                bar_update_hover(bar, x, y, lx, ly);
            } else {
                if (bar->hover) {
                    Widget *prev = bar->hover;
                    bool prev_dirty = bar->dirty;
                    bool prev_dirty_all = bar->dirty_all;
                    bar->dirty = false;
                    bar->dirty_all = false;
                    prev->hovered = false;
                    if (prev->ops->hover_leave) prev->ops->hover_leave(prev);
                    bar->hover = NULL;
                    bar->dirty = prev_dirty;
                    bar->dirty_all = prev_dirty_all;
                    bar_mark_widget_dirty_ptr(bar, prev);
                }
                bar_update_cursor(bar, NULL, 0, 0);
                bool ptr_in_dd = bar->dd.open && bar->dd.surface &&
                                 wayland_surface_pointer_inside(bar->dd.surface);
                bar_autohide_on_leave(&bar->ah, render_now_ms(),
                                      bar->cfg->hide_delay_ms, ptr_in_dd);
            }
        }
        return;
    }

    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    bar->ptr_inside = true;
    bar_tip_hide(bar);
    bar_autohide_on_motion(&bar->ah, render_now_ms());
    /* Clicking the owner widget (or the same child inside a container) toggles
     * its drop-down; any other bar click closes an open drop-down first. */
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (lx >= w->x && lx < w->x + w->width) {
            int wx = 0, wy = 0;
            bar_widget_local(bar, w, x, y, lx, ly, &wx, &wy);
            Widget *target = (w->ops && w->ops->hit_child)
                                 ? w->ops->hit_child(w, wx, wy)
                                 : w;
            if (!target) target = w;
            if (bar->dd.open && bar->dd.owner == target) {
                if (!target->ops->multi_item_dropdown) {
                    bar_dropdown_close(bar);
                    return;
                }
            } else if (bar->dd.open) {
                bar_dropdown_close(bar);
            }
            /* Widget ops receive coordinates local to the widget. */
            if (w->ops && w->ops->press) {
                if (w->ops->press(w, button, wx, wy)) {
                    bar->grab_widget = w;
                    bar->grab_button = button;
                    bar_update_cursor(bar, w, wx, wy);
                    return;
                }
            }
            if (w->ops && w->ops->click)
                w->ops->click(w, button, wx, wy);
            bar_update_cursor(bar, w, wx, wy);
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
    if (bar->grab_widget) {
        Widget *gw = bar->grab_widget;
        int wx = 0, wy = 0;
        bar_widget_local(bar, gw, x, y, lx, ly, &wx, &wy);
        if (gw->ops && gw->ops->drag_motion) {
            bool prev_dirty = bar->dirty;
            bool prev_dirty_all = bar->dirty_all;
            bar->dirty = false;
            bar->dirty_all = false;
            gw->ops->drag_motion(gw, wx, wy);
            bool drag_dirty = bar->dirty;
            bool drag_dirty_all = bar->dirty_all;
            bar->dirty = prev_dirty;
            bar->dirty_all = prev_dirty_all;
            if (drag_dirty_all) {
                bar->dirty = true;
                bar->dirty_all = true;
            } else if (drag_dirty) {
                bar_mark_widget_dirty_ptr(bar, gw);
            }
        }
        bar_update_cursor(bar, gw, wx, wy);
        return;
    }
    /* Track which widget the pointer is over and notify widgets on changes,
     * so a widget can open its drop-down on hover (taskbar preview) and
     * repaint a hover highlight. */
    bar_update_hover(bar, x, y, lx, ly);
}

static void bar_axis(WlSurface *s, int32_t axis, int32_t value, void *ud) {
    (void)s;
    Bar *bar = ud;
    bar_tip_hide(bar);
    /* Scroll goes only to the widget under the pointer; ignore gaps.
     * bar_scroll_delta() maps Wayland's positive-down axis value onto the
     * documented widget convention: delta > 0 = scroll up, delta < 0 = down. */
    Widget *target = bar->ptr_inside ? widget_at(bar, bar->ptr_x) : bar->hover;
    if (target && target->ops->scroll)
        target->ops->scroll(target, axis, bar_scroll_delta(value));
}

static void bar_start_slide(Bar *bar, bool hiding, long long now_ms) {
    if (!bar || !bar->surface) return;
    int thick = bar_cfg_thickness(&bar->bcfg);
    int outer_margin = bar_outer_margin(&bar->bcfg);
    int hx = 0, hy = 0;
    bar_autohide_hidden_margin(bar->bcfg.position, thick, &hx, &hy);
    int vx = bar->bcfg.margin_x;
    int vy = bar->bcfg.margin_y;

    if (!bar->cfg || !bar->cfg->animations) {
        bar->ah_animating = false;
        if (hiding) {
            bar_autohide_hide(&bar->ah);
            wayland_surface_set_exclusive(bar->surface, 0);
            wayland_surface_set_margin(bar->surface, hx, hy);
        } else {
            bar_autohide_show(&bar->ah);
            wayland_surface_set_margin(bar->surface, vx, vy);
            wayland_surface_set_exclusive(bar->surface,
                    bar_effective_exclusive(thick, outer_margin,
                                            bar->bcfg.exclusive));
        }
        bar->dirty = true;
        bar->dirty_all = true;
        return;
    }

    int sx = bar->ah_animating ? bar->ah_cur_x : (hiding ? vx : hx);
    int sy = bar->ah_animating ? bar->ah_cur_y : (hiding ? vy : hy);
    bar->ah_animating = true;
    bar->ah_hiding = hiding;
    bar->ah_anim_start = now_ms;
    bar->ah_from_x = sx;
    bar->ah_from_y = sy;
    bar->ah_cur_x = sx;
    bar->ah_cur_y = sy;
    bar->ah_to_x = hiding ? hx : vx;
    bar->ah_to_y = hiding ? hy : vy;
    bar->ah.hide_at = 0;
    if (hiding) {
        wayland_surface_set_exclusive(bar->surface, 0);
    } else {
        bar_autohide_show(&bar->ah);
        wayland_surface_set_exclusive(bar->surface,
                bar_effective_exclusive(thick, outer_margin,
                                        bar->bcfg.exclusive));
        bar->dirty = true;
        bar->dirty_all = true;
    }
}

static void bar_enter(WlSurface *s, void *ud) {
    (void)s;
    Bar *bar = ud;
    if (bar->manual_hidden) return;
    bool was_hidden = bar->ah.hidden || (bar->ah_animating && bar->ah_hiding);
    /* The pointer is on the bar again: do not hide underneath it. */
    bar_autohide_on_enter(&bar->ah, render_now_ms());
    if (was_hidden)
        bar_start_slide(bar, false, render_now_ms());
}

static void bar_leave(WlSurface *s, void *ud) {
    (void)s;
    Bar *bar = ud;
    bar->ptr_inside = false;
    bar_tip_hide(bar);
    if (bar->grab_widget) {
        /* Keep grab active and autohide suspended until button release. */
        return;
    }
    bar->last_cursor = WL_CURSOR_DEFAULT;
    if (bar->hover) {
        Widget *prev = bar->hover;
        bool prev_dirty = bar->dirty;
        bool prev_dirty_all = bar->dirty_all;
        bar->dirty = false;
        bar->dirty_all = false;
        prev->hovered = false;
        if (prev->ops->hover_leave) prev->ops->hover_leave(prev);
        bar->hover = NULL;
        bar->dirty = prev_dirty;
        bar->dirty_all = prev_dirty_all;
        bar_hover_set_target(bar, NULL, render_now_ms());
        bar_mark_widget_dirty_ptr(bar, prev);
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
        int prev_cap = bar->widgets_cap;
        if (!VEC_GROW(bar->widgets, bar->widgets_cap, bar->nwidgets + 1, 16))
            return;
        bool *nd = realloc(bar->dirty_widgets,
                           (size_t)bar->widgets_cap * sizeof(bool));
        if (nd) {
            memset(nd + prev_cap, 0,
                   (size_t)(bar->widgets_cap - prev_cap) * sizeof(bool));
            bar->dirty_widgets = nd;
        } else {
            free(bar->dirty_widgets);
            bar->dirty_widgets = NULL;
        }
    }
    if (bar->dirty_widgets) bar->dirty_widgets[bar->nwidgets] = false;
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
    int outer_margin = bar_outer_margin(bcfg);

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
        .exclusive = bar_effective_exclusive(thick, outer_margin,
                                             bcfg->exclusive),
        .margin_x = bcfg->margin_x,
        .margin_y = bcfg->margin_y,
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
    bar_tip_destroy(bar);
    menu_free_rows(bar);
    bar->grab_widget = NULL;
    bar->grab_button = 0;
    bar->hover = NULL;
    bar->hover_anim_w = NULL;
    bar->hover_anim_start = 0;
    for (int i = 0; i < bar->nwidgets; i++) widget_free(bar->widgets[i]);
    free(bar->widgets);
    free(bar->dirty_widgets);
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
    return vec_grow(ptr, cap, elem, need, 8);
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

static void bar_tick_widget(Bar *bar, Widget *owner, int owner_idx,
                            Widget *target, long long now_ms) {
    if (!target || !target->next_tick || now_ms < target->next_tick) return;
    target->next_tick = 0;
    /* Only redraw when the widget's tick actually requests one
     * (widgets call bar_redraw() when their content changed).
     * Measure the owner slot first so unchanged-width ticks (clock, sysmon,
     * Lua, or children inside pills) only repaint their own slot instead of
     * forcing a full-bar relayout and full-surface SHM blit. */
    bool prev_dirty = bar->dirty;
    bool prev_dirty_all = bar->dirty_all;
    bar->dirty = false;
    bar->dirty_all = false;
    if (target->ops && target->ops->tick) target->ops->tick(target, now_ms);
    bool tick_dirty = bar->dirty;
    bar->dirty = prev_dirty;
    bar->dirty_all = prev_dirty_all;
    if (tick_dirty) {
        if (!bar->configured || prev_dirty_all) {
            bar->dirty = true;
            bar->dirty_all = true;
        } else {
            int thick = bar_thick(bar);
            int mw = (owner->ops && owner->ops->measure)
                         ? owner->ops->measure(owner, thick) : 0;
            if (mw < owner->width_min) mw = owner->width_min;
            if (mw != owner->width) {
                bar->dirty = true;
                bar->dirty_all = true;
            } else {
                bar_mark_widget_dirty_idx(bar, owner_idx);
            }
        }
    }
}

void bar_tick(Bar *bar, long long now_ms) {
    if (!bar) return;
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (w->ops && w->ops->child_count && w->ops->child_at) {
            int nc = w->ops->child_count(w);
            long long min_tick = 0;
            for (int j = 0; j < nc; j++) {
                Widget *ch = w->ops->child_at(w, j);
                if (!ch) continue;
                bar_tick_widget(bar, w, i, ch, now_ms);
                if (ch->next_tick && (!min_tick || ch->next_tick < min_tick))
                    min_tick = ch->next_tick;
            }
            w->next_tick = min_tick;
        } else {
            bar_tick_widget(bar, w, i, w, now_ms);
        }
    }
    if (bar->hover_anim_start > 0 && bar->hover_anim_w) {
        Widget *hw = bar->hover_anim_w;
        int dur = (bar->cfg && bar->cfg->animation_ms >= 50)
                      ? bar->cfg->animation_ms : 150;
        double t = (double)(now_ms - bar->hover_anim_start) / (double)dur;
        if (t >= 1.0) {
            bar->hover_alpha = bar->hover_to;
            bar->hover_anim_start = 0;
            if (bar->hover_to <= 0.0) bar->hover_anim_w = NULL;
        } else {
            bar->hover_alpha = bar->hover_from +
                               (bar->hover_to - bar->hover_from) *
                               anim_ease_out(t);
        }
        bar_mark_widget_dirty_ptr(bar, hw);
    }
    if (bar->ah_animating && bar->surface) {
        int dur = (bar->cfg && bar->cfg->animation_ms >= 50)
                      ? bar->cfg->animation_ms : 150;
        double t = (double)(now_ms - bar->ah_anim_start) / (double)dur;
        double e = anim_ease_out(t);
        int nx = (int)lround(bar->ah_from_x +
                             (double)(bar->ah_to_x - bar->ah_from_x) * e);
        int ny = (int)lround(bar->ah_from_y +
                             (double)(bar->ah_to_y - bar->ah_from_y) * e);
        if (nx != bar->ah_cur_x || ny != bar->ah_cur_y) {
            bar->ah_cur_x = nx;
            bar->ah_cur_y = ny;
            wayland_surface_set_margin(bar->surface, nx, ny);
        }
        if (t >= 1.0) {
            bar->ah_animating = false;
            if (bar->ah_hiding) {
                bar_autohide_hide(&bar->ah);
                bar->dirty = true;
                bar->dirty_all = true;
            }
        }
    }
    bar_tip_tick(bar, now_ms);
    if (bar->dd.open)
        bar_dd_tick(bar, now_ms);
    if (bar->dd.open && bar->dd.close_at) {
        if (bar_dd_busy(bar))
            bar->dd.close_at = 0;
        else if (now_ms >= bar->dd.close_at)
            bar_dropdown_close(bar);
    }
    /* While a drop-down is open the bar must stay visible: drop any pending
     * hide timer instead of hiding and losing the popup's anchor. */
    if (bar->dd.open && bar->ah.hide_at) bar->ah.hide_at = 0;
    if (!bar->ah_animating && bar_should_autohide(bar, now_ms))
        bar_start_slide(bar, true, now_ms);
}

long long bar_next_deadline(Bar *bar, long long now_ms) {
    long long best = 0;
    for (int i = 0; i < bar->nwidgets; i++) {
        Widget *w = bar->widgets[i];
        if (w->ops && w->ops->child_count && w->ops->child_at) {
            int nc = w->ops->child_count(w);
            for (int j = 0; j < nc; j++) {
                Widget *ch = w->ops->child_at(w, j);
                if (ch && ch->next_tick && (!best || ch->next_tick < best))
                    best = ch->next_tick;
            }
        } else if (w->next_tick && (!best || w->next_tick < best)) {
            best = w->next_tick;
        }
    }
    if (bar->hover_anim_start > 0 || bar->ah_animating) {
        long long af = now_ms + 16;
        if (!best || af < best) best = af;
    }
    long long tip_dl = bar_tip_next_deadline(bar, now_ms);
    if (tip_dl && (!best || tip_dl < best)) best = tip_dl;
    if (bar->dd.open) {
        if (bar->dd.close_at && (!best || bar->dd.close_at < best))
            best = bar->dd.close_at;
        if (bar->dd.repeat_next_ms &&
            (!best || bar->dd.repeat_next_ms < best))
            best = bar->dd.repeat_next_ms;
        if (bar->dd.next_tick_ms &&
            (!best || bar->dd.next_tick_ms < best))
            best = bar->dd.next_tick_ms;
        if (bar->dd.anim_open) {
            long long af = now_ms + 16;
            if (!best || af < best) best = af;
        }
        if (bar->dd.dirty && bar->dd.frame_pending) {
            long long fb = bar->dd.last_draw_ms + 33;
            if (!best || fb < best) best = fb;
        }
    }
    if (bar->ah.enabled && !bar->ah.hidden && !bar->ah_animating &&
        bar->ah.hide_at && (!best || bar->ah.hide_at < best))
        best = bar->ah.hide_at;
    return best;
}

struct Widget **bar_widgets(Bar *bar, int *count) {
    if (count) *count = bar->nwidgets;
    return bar->widgets;
}
