/* sysmon.c — CPU/GPU/RAM/VRAM load and temperature monitor. */

#include <dirent.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "render.h"
#include "widget_int.h"

#define MAX_CPU 32

typedef struct {
    bool show_cpu, show_ram, show_gpu, show_vram, show_temp;
    int padding;
    int radius;
    int dd_columns;
    char fg[32];
    char bg[32];
    char label_cpu[16], label_ram[16], label_gpu[16], label_vram[16],
         label_temp[16];

    unsigned long long prev_total, prev_idle;
    unsigned long long prev_core_total[MAX_CPU], prev_core_idle[MAX_CPU];
    int ncpu;
    int core_pct[MAX_CPU];
    int cpu_pct;
    int ram_pct;
    int gpu_pct;
    bool has_gpu;
    unsigned long long vram_used, vram_total;
    int temp_c;
    bool has_temp;
    char temps[4][48];
    int ntemps;
    char str[256];
} SysmonData;

static void read_cpu(SysmonData *d) {
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return;
    char line[512];
    int core = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "cpu", 3) != 0) break;
        unsigned long long v[8] = {0};
        int n = sscanf(line, "%*s %llu %llu %llu %llu %llu %llu %llu",
                       &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]);
        if (n < 4) continue;
        unsigned long long idle = v[3] + (n > 4 ? v[4] : 0);
        unsigned long long total = 0;
        for (int i = 0; i < 7 && i < n; i++) total += v[i];
        if (line[3] == ' ') {
            if (d->prev_total && total >= d->prev_total && idle >= d->prev_idle) {
                unsigned long long dt = total - d->prev_total;
                unsigned long long di = idle - d->prev_idle;
                if (dt && di <= dt) d->cpu_pct = (int)((dt - di) * 100 / dt);
            }
            d->prev_total = total;
            d->prev_idle = idle;
        } else {
            if (core < MAX_CPU) {
                if (d->prev_core_total[core] &&
                    total >= d->prev_core_total[core] &&
                    idle >= d->prev_core_idle[core]) {
                    unsigned long long dt = total - d->prev_core_total[core];
                    unsigned long long di = idle - d->prev_core_idle[core];
                    if (dt && di <= dt) d->core_pct[core] = (int)((dt - di) * 100 / dt);
                }
                d->prev_core_total[core] = total;
                d->prev_core_idle[core] = idle;
                core++;
            }
        }
    }
    if (core > d->ncpu) d->ncpu = core;
    fclose(f);
}

static void read_mem(SysmonData *d) {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return;
    char key[64];
    unsigned long val;
    unsigned long long total = 0, avail = 0;
    while (fscanf(f, "%63s %lu", key, &val) == 2) {
        if (!strcmp(key, "MemTotal:")) total = val;
        else if (!strcmp(key, "MemAvailable:")) avail = val;
        int c;
        while ((c = fgetc(f)) != '\n' && c != EOF) {}
        if (total && avail) break;
    }
    fclose(f);
    if (total) d->ram_pct = (int)((total - avail) * 100 / total);
}

static void read_gpu(SysmonData *d) {
    d->has_gpu = false;
    d->has_temp = false;
    d->ntemps = 0;

    for (int card = 0; card < 8 && !d->has_gpu; card++) {
        char path[128];
        snprintf(path, sizeof(path),
                 "/sys/class/drm/card%d/device/gpu_busy_percent", card);
        FILE *f = fopen(path, "r");
        if (f) {
            int pct = 0;
            if (fscanf(f, "%d", &pct) == 1) {
                d->gpu_pct = pct;
                d->has_gpu = true;
            }
            fclose(f);
        }
        char vp[128];
        snprintf(vp, sizeof(vp), "/sys/class/drm/card%d/device/mem_info_vram_used",
                 card);
        FILE *vf = fopen(vp, "r");
        if (vf) {
            unsigned long long used = 0;
            if (fscanf(vf, "%llu", &used) == 1) d->vram_used = used;
            fclose(vf);
            snprintf(vp, sizeof(vp),
                     "/sys/class/drm/card%d/device/mem_info_vram_total", card);
            vf = fopen(vp, "r");
            if (vf) {
                unsigned long long tot = 0;
                if (fscanf(vf, "%llu", &tot) == 1) d->vram_total = tot;
                fclose(vf);
            }
        }
    }

    /* hwmon temperatures */
    DIR *dir = opendir("/sys/class/hwmon");
    if (!dir) return;
    struct dirent *de;
    while ((de = readdir(dir)) && d->ntemps < 4) {
        if (de->d_name[0] == '.') continue;
        char namep[320], name[64] = "";
        snprintf(namep, sizeof(namep), "/sys/class/hwmon/%.200s/name",
                 de->d_name);
        FILE *nf = fopen(namep, "r");
        if (nf) { if (!fgets(name, sizeof(name), nf)) name[0] = '\0'; fclose(nf); }
        char *nl = strchr(name, '\n');
        if (nl) *nl = '\0';
        for (int i = 1; i <= 4; i++) {
            char tp[320];
            snprintf(tp, sizeof(tp), "/sys/class/hwmon/%.200s/temp%d_input",
                     de->d_name, i);
            FILE *tf = fopen(tp, "r");
            if (!tf) continue;
            int milli = 0;
            if (fscanf(tf, "%d", &milli) == 1) {
                int c = milli / 1000;
                if (c > 0 && c < 150) {
                    if (!d->has_temp || c > d->temp_c) d->temp_c = c;
                    d->has_temp = true;
                    snprintf(d->temps[d->ntemps], sizeof(d->temps[0]),
                             "%s %d°C", name[0] ? name : "temp", c);
                    d->ntemps++;
                    if (d->ntemps >= 4) { fclose(tf); break; }
                }
            }
            fclose(tf);
        }
    }
    closedir(dir);
}

static void build_str(SysmonData *d) {
    char *p = d->str;
    size_t left = sizeof(d->str);
    int n = 0;
    p[0] = '\0';
#define APP(...) do { n = snprintf(p, left, __VA_ARGS__); if (n > 0) { \
    size_t adv = (size_t)n < left ? (size_t)n : left - 1; p += adv; left -= adv; } } while (0)
    if (d->show_cpu) APP("%s %d%%  ", d->label_cpu, d->cpu_pct);
    if (d->show_ram) APP("%s %d%%  ", d->label_ram, d->ram_pct);
    if (d->show_gpu && d->has_gpu) APP("%s %d%%  ", d->label_gpu, d->gpu_pct);
    if (d->show_vram && d->vram_total) {
        int vpct = (int)(d->vram_used * 100 / d->vram_total);
        APP("%s %d%%  ", d->label_vram, vpct);
    }
    if (d->show_temp && d->has_temp) APP("%s %d°C  ", d->label_temp, d->temp_c);
    if (p > d->str && left < sizeof(d->str)) {
        size_t len = strlen(d->str);
        while (len > 0 && d->str[len - 1] == ' ') d->str[--len] = '\0';
    }
#undef APP
}

static void sm_update(Widget *w) {
    SysmonData *d = w->data;
    read_cpu(d);
    read_mem(d);
    read_gpu(d);
    build_str(d);
}

static void sm_tick(Widget *w, long long now_ms) {
    sm_update(w);
    w->next_tick = now_ms + 1000;
    bar_redraw(w->bar);
}

static int sm_measure(Widget *w, int h) {
    (void)h;
    SysmonData *d = w->data;
    if (!d->str[0]) return 0;
    if (w->upright)
        return bar_upright_row_height(bar_bcfg(w->bar));
    PangoLayout *layout = bar_layout(w->bar);
    pango_layout_set_font_description(layout, bar_font(w->bar));
    pango_layout_set_width(layout, -1);
    pango_layout_set_text(layout, d->str, -1);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    return pw + d->padding * 2;
}

static void sm_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    SysmonData *d = w->data;
    if (!d->str[0]) return;
    draw_widget_bg(cr, d->bg, widget_eff_bg_opacity(w), x, y, w->width, h,
                   d->radius);
    draw_text(cr, bar_layout(w->bar), d->str, x, y, w->width, h, d->fg, true);
}

static bool sm_click(Widget *w, uint32_t button, int x, int y) {
    (void)button; (void)x; (void)y;
    bar_dropdown_toggle(w->bar, w);
    return true;
}

static void bar_rect(cairo_t *cr, int x, int y, int w, int h, double pct,
                     const char *fg) {
    double r, g, b, a;
    if (parse_color("#2a2a2a", &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, x, y, w, h, 3);
        cairo_fill(cr);
    }
    if (parse_color(fg, &r, &g, &b, &a)) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, x, y, w * pct / 100.0, h, 3);
        cairo_fill(cr);
    }
}

static int sm_dd_cols(SysmonData *d) {
    int cols = d->dd_columns;
    if (cols <= 0) {
        if (d->ncpu <= 16) cols = 1;
        else if (d->ncpu <= 32) cols = 2;
        else cols = 3;
    }
    if (cols < 1) cols = 1;
    if (cols > 4) cols = 4;
    return cols;
}

static void sm_dd_size(Widget *w, int *width, int *height) {
    SysmonData *d = w->data;
    int cols = sm_dd_cols(d);
    int rows = d->ncpu > 0 ? (d->ncpu + cols - 1) / cols : 0;
    *width = cols == 1 ? 300 : 300 + 160 * (cols - 1);
    if (*width > 780) *width = 780;
    *height = 40 + rows * 18 + d->ntemps * 18 + 110;
}

static void sm_dd_draw(Widget *w, cairo_t *cr, int width, int height) {
    SysmonData *d = w->data;
    PangoLayout *layout = bar_dd_layout(w->bar);
    double r, g, b, a;
    if (parse_color_bg("#201b14f2", bar_dd_bg_opacity(w->bar, w),
                       &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, 0, 0, width, height, 10);
        cairo_fill(cr);
    }
    int y = 8;
    char buf[64];
    snprintf(buf, sizeof(buf), "CPU %d%%", d->cpu_pct);
    draw_text(cr, layout, buf, 10, y, width - 20, 20, "#d4d4d4", false);
    y += 22;
    int cols = sm_dd_cols(d);
    int rows = d->ncpu > 0 ? (d->ncpu + cols - 1) / cols : 0;
    int col_w = (width - 20) / cols;
    for (int i = 0; i < d->ncpu; i++) {
        int col = i / rows;
        int row = i % rows;
        int x0 = 10 + col * col_w;
        int cy = y + row * 18;
        snprintf(buf, sizeof(buf), "cpu%-2d", i);
        draw_text(cr, layout, buf, x0, cy, 60, 16, "#a0a0a0", false);
        int bar_w = col_w - 110;
        if (bar_w < 1) bar_w = 1;
        bar_rect(cr, x0 + 56, cy + 3, bar_w, 10, d->core_pct[i], "#83e0f2");
        snprintf(buf, sizeof(buf), "%3d%%", d->core_pct[i]);
        draw_text(cr, layout, buf, x0 + col_w - 50, cy, 50, 16, "#a0a0a0",
                  false);
    }
    y += rows * 18;
    y += 4;
    snprintf(buf, sizeof(buf), "RAM  %d%%", d->ram_pct);
    draw_text(cr, layout, buf, 10, y, width - 20, 20, "#d4d4d4", false);
    y += 22;
    if (d->has_gpu) {
        snprintf(buf, sizeof(buf), "GPU  %d%%", d->gpu_pct);
        draw_text(cr, layout, buf, 10, y, width - 20, 20, "#d4d4d4", false);
        y += 22;
    }
    if (d->vram_total) {
        snprintf(buf, sizeof(buf), "VRAM %.1f / %.1f GiB",
                 d->vram_used / 1073741824.0, d->vram_total / 1073741824.0);
        draw_text(cr, layout, buf, 10, y, width - 20, 20, "#d4d4d4", false);
        y += 22;
    }
    if (d->has_temp) {
        snprintf(buf, sizeof(buf), "TEMP %d°C", d->temp_c);
        draw_text(cr, layout, buf, 10, y, width - 20, 20, "#d4d4d4", false);
        y += 22;
    }
    for (int i = 0; i < d->ntemps; i++) {
        draw_text(cr, layout, d->temps[i], 10, y, width - 20, 18, "#a0a0a0",
                  false);
        y += 18;
    }
}

static void sm_init(Widget *w) {
    sm_update(w);
    w->next_tick = render_now_ms() + 1000;
}

static void sm_destroy(Widget *w) { free(w->data); }

Widget *sysmon_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    SysmonData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    snprintf(w->name, sizeof(w->name), "sysmon");
    w->bar = bar;
    w->data = d;
    const char *show = widget_opt_str(cfg, "sysmon", "show", "cpu,ram,gpu,vram,temp");
    d->show_cpu = strstr(show, "cpu") != NULL;
    d->show_ram = strstr(show, "ram") != NULL;
    d->show_gpu = strstr(show, "gpu") != NULL;
    d->show_vram = strstr(show, "vram") != NULL;
    d->show_temp = strstr(show, "temp") != NULL;
    d->padding = widget_opt_int(cfg, "sysmon", "padding", 10);
    d->radius = widget_opt_int(cfg, "sysmon", "radius", 4);
    d->dd_columns = widget_opt_int(cfg, "sysmon", "dd_columns", 0);
    snprintf(d->fg, sizeof(d->fg), "%s",
             widget_opt_str(cfg, "sysmon", "fg", "#d4d4d4"));
    snprintf(d->bg, sizeof(d->bg), "%s",
             widget_opt_str(cfg, "sysmon", "bg", ""));
    snprintf(d->label_cpu, sizeof(d->label_cpu), "%s",
             widget_opt_str(cfg, "sysmon", "label_cpu", "C"));
    snprintf(d->label_ram, sizeof(d->label_ram), "%s",
             widget_opt_str(cfg, "sysmon", "label_ram", "M"));
    snprintf(d->label_gpu, sizeof(d->label_gpu), "%s",
             widget_opt_str(cfg, "sysmon", "label_gpu", "G"));
    snprintf(d->label_vram, sizeof(d->label_vram), "%s",
             widget_opt_str(cfg, "sysmon", "label_vram", "V"));
    snprintf(d->label_temp, sizeof(d->label_temp), "%s",
             widget_opt_str(cfg, "sysmon", "label_temp", "T"));
    static const struct WidgetOps ops = {
        .init = sm_init,
        .measure = sm_measure,
        .draw = sm_draw,
        .click = sm_click,
        .tick = sm_tick,
        .dropdown_size = sm_dd_size,
        .dropdown_draw = sm_dd_draw,
        .destroy = sm_destroy,
    };
    w->ops = &ops;
    return w;
}
