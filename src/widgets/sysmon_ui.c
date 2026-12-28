/* sysmon_ui.c — sysmon bar widget and two-tab grouped-card Hardware Overview
 * & Task Manager drop-down UI. Raw hardware sampling lives in sysmon_store.c. */

#include <ctype.h>
#include <dirent.h>
#include <linux/input.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <wayland-client-protocol.h>

#include "core/vec.h"
#include "render.h"
#include "sysmon_internal.h"
#include "wayland.h"
#include "widget_int.h"

#define SM_MIN_WIDTH 460
#define SM_MAX_WIDTH 780
#define SM_TM_HEIGHT 500
#define SM_TAB_H 30
#define SM_TAB_GAP 6
#define SM_CONTENT_Y (DD_PAD + SM_TAB_H + DD_CARD_GAP)
#define SM_SEARCH_H 30
#define SM_CTRL_H 26
#define SM_CARD_HDR_H (DD_CARD_HEADER_H + 4)
#define SM_CORE_ROW_H 18
#define SM_BAR_H 8
#define SM_CONFIRM_MS 3000
#define SM_TM_TICK_MS 1000
#define SM_SEARCH_MAX 128

enum {
    SM_TAB_OVERVIEW = 0,
    SM_TAB_TASKMGR = 1,
};

enum {
    SM_SORT_NAME = 0,
    SM_SORT_RAM = 1,
    SM_SORT_CPU = 2,
};

enum {
    SM_HOVER_NONE = -1,
    SM_HOVER_TAB_OV = 1,
    SM_HOVER_TAB_TM = 2,
    SM_HOVER_SEARCH = 10,
    SM_HOVER_SEARCH_CLEAR = 11,
    SM_HOVER_GROUP = 20,
    SM_HOVER_COL_NAME = 30,
    SM_HOVER_COL_RAM = 31,
    SM_HOVER_COL_CPU = 32,
    SM_HOVER_ROW_BASE = 1000,
    SM_HOVER_KILL_BASE = 100000,
};


typedef struct {
    pid_t pid;
    unsigned long long ticks;
    double cpu_pct;
} PidTick;

typedef struct {
    pid_t pid;
    char comm[64];
    unsigned long long rss_kb;
    double cpu_pct;
} ProcSample;

typedef struct {
    char comm[64];
    unsigned long long rss_kb;
    double cpu_pct;
    int count;
    int pid_offset;
} ProcRow;

enum {
    SM_STYLE_TEXT = 0,
    SM_STYLE_BARS = 1,
    SM_STYLE_SPARKLINE = 2,
};

typedef struct {
    bool show_cpu, show_ram, show_gpu, show_vram, show_temp;
    int style; /* SM_STYLE_TEXT | SM_STYLE_BARS | SM_STYLE_SPARKLINE */
    int padding;
    int radius;
    int dd_columns;
    char fg[32];
    char bg[32];
    char label_cpu[16], label_ram[16], label_gpu[16], label_vram[16],
         label_temp[16];
    char str[256];

    /* Drop-down UI state (reset on close). */
    int active_tab;
    int hover_id;
    int ov_scroll_y;
    int tm_scroll_y;

    /* Task Manager controls and lazy /proc state. */
    char search_buf[SM_SEARCH_MAX];
    bool search_focused;
    bool group_procs;
    int sort_col;
    bool sort_desc;

    bool tm_has_prev;
    unsigned long long tm_prev_cpu_total;
    long long tm_last_sample_ms;
    PidTick *tm_prev_ticks;
    int tm_prev_nticks;
    ProcSample *tm_procs;
    int tm_nproc;
    int tm_procs_cap;
    ProcRow *tm_rows;
    int tm_nrow;
    int tm_rows_cap;
    pid_t *tm_view_pids;
    int tm_view_npids;
    int tm_view_pids_cap;

    /* Two-click termination confirmation state. */
    long long confirm_until_ms;
    bool confirm_is_group;
    pid_t confirm_pid;
    char confirm_comm[64];
} SysmonData;


/* ------------------------------------------------------------------ */
/* UI formatting & geometry helpers                                   */
/* ------------------------------------------------------------------ */

static void fmt_bytes_pair(char *out, size_t cap,
                           unsigned long long used,
                           unsigned long long total) {
    if (total >= 1073741824ULL) {
        snprintf(out, cap, "%.1f / %.1f GiB",
                 used / 1073741824.0, total / 1073741824.0);
    } else {
        snprintf(out, cap, "%.0f / %.0f MiB",
                 used / 1048576.0, total / 1048576.0);
    }
}

static void fmt_kb_size(char *out, size_t cap, unsigned long long kb) {
    if (kb >= 1048576ULL) {
        snprintf(out, cap, "%.2f GiB", kb / 1048576.0);
    } else if (kb >= 1024ULL) {
        double mib = kb / 1024.0;
        if (mib >= 100.0) snprintf(out, cap, "%.0f MiB", mib);
        else snprintf(out, cap, "%.1f MiB", mib);
    } else {
        snprintf(out, cap, "%llu KiB", kb);
    }
}

static void fmt_mhz(char *out, size_t cap, int mhz) {
    if (mhz >= 1000) snprintf(out, cap, "%.2f GHz", mhz / 1000.0);
    else snprintf(out, cap, "%d MHz", mhz);
}

static const char *pct_color(int pct) {
    if (pct >= 90) return "@danger";
    if (pct >= 70) return "@warn";
    return "@accent";
}

static const char *temp_color(int c) {
    if (c >= 85) return "@danger";
    if (c >= 70) return "@warn";
    return "@dd_text";
}

static bool point_in_rect(int px, int py, int x, int y, int w, int h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}


/* ------------------------------------------------------------------ */
/* Task Manager lazy /proc scanner, filter, sort & signal helpers     */
/* ------------------------------------------------------------------ */

static void tm_clear_confirm(SysmonData *d) {
    d->confirm_until_ms = 0;
    d->confirm_is_group = false;
    d->confirm_pid = 0;
    d->confirm_comm[0] = '\0';
}

static void tm_free(SysmonData *d) {
    free(d->tm_prev_ticks);
    free(d->tm_procs);
    free(d->tm_rows);
    free(d->tm_view_pids);
    d->tm_prev_ticks = NULL;
    d->tm_prev_nticks = 0;
    d->tm_procs = NULL;
    d->tm_nproc = 0;
    d->tm_procs_cap = 0;
    d->tm_rows = NULL;
    d->tm_nrow = 0;
    d->tm_rows_cap = 0;
    d->tm_view_pids = NULL;
    d->tm_view_npids = 0;
    d->tm_view_pids_cap = 0;
    d->tm_has_prev = false;
    d->tm_prev_cpu_total = 0;
    d->tm_last_sample_ms = 0;
    d->tm_scroll_y = 0;
    tm_clear_confirm(d);
}

static bool parse_pid_name(const char *name, pid_t *out_pid) {
    if (!name[0]) return false;
    long val = 0;
    for (const char *p = name; *p; p++) {
        if (!isdigit((unsigned char)*p)) return false;
        if (val > 200000000L) return false;
        val = val * 10 + (*p - '0');
    }
    if (val <= 0) return false;
    *out_pid = (pid_t)val;
    return true;
}

static bool is_pure_ascii(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p >= 0x80) return false;
    }
    return true;
}

static bool str_contains_ci(const char *hay, const char *needle) {
    if (!needle[0]) return true;
    if (is_pure_ascii(hay) && is_pure_ascii(needle)) {
        size_t nlen = strlen(needle);
        for (const char *h = hay; *h; h++) {
            size_t i = 0;
            while (i < nlen && h[i] &&
                   tolower((unsigned char)h[i]) ==
                       tolower((unsigned char)needle[i])) {
                i++;
            }
            if (i == nlen) return true;
        }
        return false;
    }
    char *hf = g_utf8_casefold(hay, -1);
    char *nf = g_utf8_casefold(needle, -1);
    bool found = (hf && nf && strstr(hf, nf) != NULL);
    g_free(hf);
    g_free(nf);
    return found;
}

static size_t utf8_char_len(unsigned char c) {
    if ((c & 0x80) == 0) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

static int cmp_pid_tick(const void *a, const void *b) {
    const PidTick *pa = a;
    const PidTick *pb = b;
    return (pa->pid > pb->pid) - (pa->pid < pb->pid);
}

static int cmp_proc_comm(const void *a, const void *b) {
    const ProcSample *pa = a;
    const ProcSample *pb = b;
    int c = strcmp(pa->comm, pb->comm);
    if (c != 0) return c;
    return (pa->pid > pb->pid) - (pa->pid < pb->pid);
}

typedef struct {
    int sort_col;
    bool sort_desc;
    const pid_t *view_pids;
    int view_npids;
} RowSortCtx;

static RowSortCtx g_row_sort_ctx;

static int cmp_proc_row(const void *a, const void *b) {
    const ProcRow *ra = a;
    const ProcRow *rb = b;
    int dir = g_row_sort_ctx.sort_desc ? -1 : 1;
    int cmp = 0;

    if (g_row_sort_ctx.sort_col == SM_SORT_NAME) {
        cmp = strcasecmp(ra->comm, rb->comm);
        if (cmp == 0) cmp = strcmp(ra->comm, rb->comm);
    } else if (g_row_sort_ctx.sort_col == SM_SORT_RAM) {
        cmp = (ra->rss_kb > rb->rss_kb) - (ra->rss_kb < rb->rss_kb);
    } else {
        cmp = (ra->cpu_pct > rb->cpu_pct) - (ra->cpu_pct < rb->cpu_pct);
    }
    if (cmp != 0) return cmp * dir;

    /* Deterministic tie-breakers to prevent row jitter between samples. */
    if (ra->rss_kb != rb->rss_kb)
        return ra->rss_kb > rb->rss_kb ? -1 : 1;
    cmp = strcasecmp(ra->comm, rb->comm);
    if (cmp != 0) return cmp;
    pid_t pa = (ra->pid_offset >= 0 && ra->pid_offset < g_row_sort_ctx.view_npids)
                   ? g_row_sort_ctx.view_pids[ra->pid_offset]
                   : 0;
    pid_t pb = (rb->pid_offset >= 0 && rb->pid_offset < g_row_sort_ctx.view_npids)
                   ? g_row_sort_ctx.view_pids[rb->pid_offset]
                   : 0;
    return (pa > pb) - (pa < pb);
}

static bool tm_push_proc(SysmonData *d, const ProcSample *ps) {
    return VEC_PUSH(d->tm_procs, d->tm_nproc, d->tm_procs_cap, 256, *ps);
}

static bool tm_push_row(SysmonData *d, const ProcRow *row) {
    return VEC_PUSH(d->tm_rows, d->tm_nrow, d->tm_rows_cap, 128, *row);
}

static bool tm_push_view_pid(SysmonData *d, pid_t pid) {
    return VEC_PUSH(d->tm_view_pids, d->tm_view_npids, d->tm_view_pids_cap, 256,
                    pid);
}

static void tm_rebuild_view(SysmonData *d) {
    d->tm_nrow = 0;
    d->tm_view_npids = 0;
    if (d->tm_nproc <= 0) return;

    if (d->group_procs) {
        /* Sort raw snapshot by comm so identical processes become contiguous. */
        qsort(d->tm_procs, (size_t)d->tm_nproc, sizeof(d->tm_procs[0]),
              cmp_proc_comm);
        int i = 0;
        while (i < d->tm_nproc) {
            if (!str_contains_ci(d->tm_procs[i].comm, d->search_buf)) {
                i++;
                continue;
            }
            ProcRow row = {0};
            snprintf(row.comm, sizeof(row.comm), "%s", d->tm_procs[i].comm);
            row.pid_offset = d->tm_view_npids;
            int j = i;
            while (j < d->tm_nproc &&
                   strcmp(d->tm_procs[j].comm, d->tm_procs[i].comm) == 0) {
                row.rss_kb += d->tm_procs[j].rss_kb;
                row.cpu_pct += d->tm_procs[j].cpu_pct;
                if (tm_push_view_pid(d, d->tm_procs[j].pid))
                    row.count++;
                j++;
            }
            if (row.cpu_pct > 100.0) row.cpu_pct = 100.0;
            if (row.count > 0) (void)tm_push_row(d, &row);
            i = j;
        }
    } else {
        for (int i = 0; i < d->tm_nproc; i++) {
            const ProcSample *ps = &d->tm_procs[i];
            if (!str_contains_ci(ps->comm, d->search_buf)) continue;
            ProcRow row = {0};
            snprintf(row.comm, sizeof(row.comm), "%s", ps->comm);
            row.rss_kb = ps->rss_kb;
            row.cpu_pct = ps->cpu_pct;
            row.pid_offset = d->tm_view_npids;
            if (tm_push_view_pid(d, ps->pid)) {
                row.count = 1;
                (void)tm_push_row(d, &row);
            }
        }
    }

    if (d->tm_nrow > 1) {
        g_row_sort_ctx.sort_col = d->sort_col;
        g_row_sort_ctx.sort_desc = d->sort_desc;
        g_row_sort_ctx.view_pids = d->tm_view_pids;
        g_row_sort_ctx.view_npids = d->tm_view_npids;
        qsort(d->tm_rows, (size_t)d->tm_nrow, sizeof(d->tm_rows[0]),
              cmp_proc_row);
    }
}

static bool tm_read_proc_stat(pid_t pid, char *comm_out, size_t comm_cap,
                              unsigned long long *ticks_out) {
    char path[64], buf[1024];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fgets(buf, sizeof(buf), f) != NULL;
    fclose(f);
    if (!ok) return false;

    const char *lp = strchr(buf, '(');
    const char *rp = strrchr(buf, ')');
    if (!lp || !rp || rp <= lp) return false;

    /* Skip fields 3..13 (state..cmajflt), then parse utime (14) + stime (15). */
    unsigned long long utime = 0, stime = 0;
    if (sscanf(rp + 1,
               " %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu %llu",
               &utime, &stime) != 2)
        return false;
    *ticks_out = utime + stime;

    char cpath[64];
    snprintf(cpath, sizeof(cpath), "/proc/%d/comm", (int)pid);
    if (!sysmon_read_line_trimmed(cpath, comm_out, comm_cap)) {
        size_t len = (size_t)(rp - (lp + 1));
        if (len >= comm_cap) len = comm_cap - 1;
        memcpy(comm_out, lp + 1, len);
        comm_out[len] = '\0';
    }
    return comm_out[0] != '\0';
}

static unsigned long long tm_read_proc_rss_kb(pid_t pid,
                                              unsigned long long page_kb) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/statm", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    unsigned long long size_p = 0, rss_p = 0;
    int n = fscanf(f, "%llu %llu", &size_p, &rss_p);
    fclose(f);
    return n == 2 ? rss_p * page_kb : 0;
}

static void tm_sample(SysmonData *d, long long now_ms) {
    unsigned long long cpu_total = 0;
    bool have_cpu = sysmon_read_total_cpu_jiffies(&cpu_total);
    unsigned long long dt_total = 0;
    if (have_cpu && d->tm_has_prev && cpu_total > d->tm_prev_cpu_total)
        dt_total = cpu_total - d->tm_prev_cpu_total;

    long pg = sysconf(_SC_PAGESIZE);
    unsigned long long page_kb = pg > 0 ? (unsigned long long)(pg / 1024) : 4ULL;
    if (page_kb == 0) page_kb = 4ULL;

    DIR *dir = opendir("/proc");
    if (!dir) return;

    d->tm_nproc = 0;
    PidTick *new_ticks = NULL;
    int new_nticks = 0, new_cap = 0;

    struct dirent *de;
    while ((de = readdir(dir))) {
        pid_t pid = 0;
        if (!parse_pid_name(de->d_name, &pid)) continue;
        ProcSample ps = {0};
        unsigned long long ticks = 0;
        if (!tm_read_proc_stat(pid, ps.comm, sizeof(ps.comm), &ticks))
            continue;
        ps.pid = pid;
        ps.rss_kb = tm_read_proc_rss_kb(pid, page_kb);
        if (!tm_push_proc(d, &ps)) continue;

        if (!VEC_GROW(new_ticks, new_cap, new_nticks + 1, 256)) break;
        new_ticks[new_nticks].pid = pid;
        new_ticks[new_nticks].ticks = ticks;
        new_ticks[new_nticks].cpu_pct = 0.0;
        new_nticks++;
    }
    closedir(dir);

    if (new_nticks > 1)
        qsort(new_ticks, (size_t)new_nticks, sizeof(*new_ticks), cmp_pid_tick);

    /* Match against previous sorted PID table in O(N). */
    bool preserve_prev = d->tm_has_prev && dt_total == 0;
    if (d->tm_prev_ticks && d->tm_prev_nticks > 0 && new_ticks) {
        int i = 0, j = 0;
        while (i < new_nticks && j < d->tm_prev_nticks) {
            if (new_ticks[i].pid < d->tm_prev_ticks[j].pid) {
                i++;
            } else if (new_ticks[i].pid > d->tm_prev_ticks[j].pid) {
                j++;
            } else {
                if (dt_total > 0) {
                    if (new_ticks[i].ticks >= d->tm_prev_ticks[j].ticks) {
                        unsigned long long dp =
                            new_ticks[i].ticks - d->tm_prev_ticks[j].ticks;
                        double pct = (double)dp * 100.0 / (double)dt_total;
                        if (pct > 100.0) pct = 100.0;
                        new_ticks[i].cpu_pct = pct;
                    }
                } else {
                    new_ticks[i].cpu_pct = d->tm_prev_ticks[j].cpu_pct;
                }
                i++;
                j++;
            }
        }
    }

    /* Assign computed CPU % back to tm_procs (same PID lookup via bsearch). */
    if (new_ticks && new_nticks > 0) {
        for (int i = 0; i < d->tm_nproc; i++) {
            PidTick key = { .pid = d->tm_procs[i].pid };
            PidTick *found = bsearch(&key, new_ticks, (size_t)new_nticks,
                                     sizeof(*new_ticks), cmp_pid_tick);
            if (found) d->tm_procs[i].cpu_pct = found->cpu_pct;
        }
    }

    /* Keep baseline timestamps intact on immediate post-kill re-sample if
     * /proc/stat total jiffies have not advanced yet. */
    if (!preserve_prev) {
        free(d->tm_prev_ticks);
        d->tm_prev_ticks = new_ticks;
        d->tm_prev_nticks = new_nticks;
        if (have_cpu) {
            d->tm_prev_cpu_total = cpu_total;
            d->tm_has_prev = true;
        }
        d->tm_last_sample_ms = now_ms;
    } else {
        free(new_ticks);
    }

    tm_rebuild_view(d);
}

static bool tm_row_is_armed(const SysmonData *d, const ProcRow *row,
                            long long now_ms) {
    if (d->confirm_until_ms <= 0 || now_ms >= d->confirm_until_ms)
        return false;
    if (d->confirm_is_group != d->group_procs)
        return false;
    if (d->group_procs)
        return strcmp(d->confirm_comm, row->comm) == 0;
    if (row->count <= 0 || row->pid_offset < 0 ||
        row->pid_offset >= d->tm_view_npids)
        return false;
    return d->tm_view_pids[row->pid_offset] == d->confirm_pid;
}

static void tm_signal_row(const SysmonData *d, const ProcRow *row, int sig) {
    if (!row || row->count <= 0 || row->pid_offset < 0 ||
        row->pid_offset + row->count > d->tm_view_npids)
        return;
    /* Signal each individual PID explicitly; never pass <= 0 to kill(). */
    for (int i = 0; i < row->count; i++) {
        pid_t pid = d->tm_view_pids[row->pid_offset + i];
        if (pid > 0) (void)kill(pid, sig);
    }
}

/* ------------------------------------------------------------------ */
/* Bar label & widget lifecycle                                       */
/* ------------------------------------------------------------------ */

static void build_str(SysmonData *d, const SysmonStore *s) {
    char *p = d->str;
    size_t left = sizeof(d->str);
    int n = 0;
    p[0] = '\0';
#define APP(...) do { n = snprintf(p, left, __VA_ARGS__); if (n > 0) { \
    size_t adv = (size_t)n < left ? (size_t)n : left - 1; p += adv; left -= adv; } } while (0)
    if (d->show_cpu) APP("%s %d%%  ", d->label_cpu, s->cpu_pct);
    if (d->show_ram) APP("%s %d%%  ", d->label_ram, s->ram_pct);
    if (d->show_gpu && s->has_gpu) APP("%s %d%%  ", d->label_gpu, s->gpu_pct);
    if (d->show_vram && s->vram_total) {
        int vpct = (int)(s->vram_used * 100 / s->vram_total);
        APP("%s %d%%  ", d->label_vram, vpct);
    }
    if (d->show_temp && s->has_temp) APP("%s %d°C  ", d->label_temp, s->temp_c);
    if (p > d->str && left < sizeof(d->str)) {
        size_t len = strlen(d->str);
        while (len > 0 && d->str[len - 1] == ' ') d->str[--len] = '\0';
    }
#undef APP
}

static bool sm_dropdown_open(Widget *w) {
    return w && w->bar && bar_dropdown_is_open(w->bar) &&
           bar_dropdown_owner(w->bar) == w;
}

static void sm_update(Widget *w, long long now_ms) {
    SysmonData *d = w->data;
    bool dd_open = sm_dropdown_open(w);
    bool ov_open = dd_open && d->active_tab == SM_TAB_OVERVIEW;
    bool want_gpu = d->show_gpu || ov_open;
    bool want_vram = d->show_vram || ov_open;
    bool want_temp = d->show_temp || ov_open;
    bool want_freq = ov_open;
    sysmon_store_sample(now_ms, want_gpu, want_vram, want_temp, want_freq, false);
    build_str(d, sysmon_store_get());
}

static long long sm_next_tick(long long now_ms) {
    long long next = sysmon_store_get()->last_sample_ms + 1000;
    if (next <= now_ms) next = now_ms + 1000;
    return next;
}

static int sm_copy_hist(const double *ring, int len, int pos, double *out) {
    if (len <= 0) return 0;
    int start = (len < SYSMON_HIST_LEN) ? 0 : pos;
    for (int i = 0; i < len; i++)
        out[i] = ring[(start + i) % SYSMON_HIST_LEN];
    return len;
}

static void sm_tick(Widget *w, long long now_ms) {
    SysmonData *d = w->data;
    char prev_str[sizeof(d->str)];
    memcpy(prev_str, d->str, sizeof(prev_str));
    sm_update(w, now_ms);
    w->next_tick = sm_next_tick(now_ms);
    bool dd_ov = sm_dropdown_open(w) && d->active_tab == SM_TAB_OVERVIEW;
    if (strcmp(prev_str, d->str) != 0 || d->style != SM_STYLE_TEXT)
        bar_redraw(w->bar);
    if (dd_ov)
        bar_dropdown_redraw(w->bar);
}

typedef struct {
    const char *label;
    int pct;
    const double *ring;
    bool has_bar;
    char text[32];
} SmMetric;

static int sm_collect_bar_metrics(const SysmonData *d, const SysmonStore *s,
                                  SmMetric out[5]) {
    int n = 0;
    if (d->show_cpu) {
        out[n].label = d->label_cpu;
        out[n].pct = s->cpu_pct;
        out[n].ring = s->cpu_hist;
        out[n].has_bar = true;
        out[n].text[0] = '\0';
        n++;
    }
    if (d->show_ram) {
        out[n].label = d->label_ram;
        out[n].pct = s->ram_pct;
        out[n].ring = s->ram_hist;
        out[n].has_bar = true;
        out[n].text[0] = '\0';
        n++;
    }
    if (d->show_gpu && s->has_gpu) {
        out[n].label = d->label_gpu;
        out[n].pct = s->gpu_pct;
        out[n].ring = s->gpu_hist;
        out[n].has_bar = true;
        out[n].text[0] = '\0';
        n++;
    }
    if (d->show_vram && s->vram_total > 0) {
        out[n].label = d->label_vram;
        out[n].pct = (int)(s->vram_used * 100ULL / s->vram_total);
        out[n].ring = NULL;
        out[n].has_bar = true;
        out[n].text[0] = '\0';
        n++;
    }
    if (d->show_temp && s->has_temp) {
        out[n].label = d->label_temp;
        out[n].pct = 0;
        out[n].ring = NULL;
        out[n].has_bar = false;
        snprintf(out[n].text, sizeof(out[n].text), "%s %dC",
                 d->label_temp, s->temp_c);
        n++;
    }
    return n;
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

    if (d->style == SM_STYLE_TEXT) {
        pango_layout_set_text(layout, d->str, -1);
        int pw = 0, ph = 0;
        pango_layout_get_pixel_size(layout, &pw, &ph);
        return pw + d->padding * 2;
    }

    const SysmonStore *s = sysmon_store_get();
    SmMetric m[5];
    int nm = sm_collect_bar_metrics(d, s, m);
    if (nm <= 0) return 0;
    int viz_w = (d->style == SM_STYLE_SPARKLINE) ? 34 : 28;
    int total = d->padding * 2;
    for (int i = 0; i < nm; i++) {
        if (i > 0) total += 8;
        int pw = 0, ph = 0;
        const char *lbl = m[i].has_bar ? m[i].label : m[i].text;
        pango_layout_set_text(layout, lbl, -1);
        pango_layout_get_pixel_size(layout, &pw, &ph);
        total += pw;
        if (m[i].has_bar) total += 4 + viz_w;
    }
    return total;
}

static void sm_draw(Widget *w, cairo_t *cr, int x, int y, int h) {
    SysmonData *d = w->data;
    if (!d->str[0]) return;
    draw_widget_bg(cr, d->bg, widget_eff_bg_opacity(w), x, y, w->width, h,
                   d->radius);
    PangoLayout *layout = bar_layout(w->bar);
    if (d->style == SM_STYLE_TEXT || w->upright) {
        draw_text(cr, layout, d->str, x, y, w->width, h, d->fg, true);
        return;
    }
    const SysmonStore *s = sysmon_store_get();
    SmMetric m[5];
    int nm = sm_collect_bar_metrics(d, s, m);
    if (nm <= 0) return;
    pango_layout_set_font_description(layout, bar_font(w->bar));
    int viz_w = (d->style == SM_STYLE_SPARKLINE) ? 34 : 28;
    int cx = x + d->padding;
    double hist[SYSMON_HIST_LEN];
    for (int i = 0; i < nm; i++) {
        if (i > 0) cx += 8;
        const char *lbl = m[i].has_bar ? m[i].label : m[i].text;
        pango_layout_set_width(layout, -1);
        pango_layout_set_text(layout, lbl, -1);
        int pw = 0, ph = 0;
        pango_layout_get_pixel_size(layout, &pw, &ph);
        draw_text(cr, layout, lbl, cx, y, pw + 2, h, d->fg, false);
        cx += pw;
        if (m[i].has_bar) {
            cx += 4;
            const char *col = pct_color(m[i].pct);
            if (d->style == SM_STYLE_SPARKLINE && m[i].ring && s->hist_len > 0) {
                int hn = sm_copy_hist(m[i].ring, s->hist_len, s->hist_pos, hist);
                double sh = h > 12 ? (double)(h - 10) : (double)h * 0.65;
                if (sh > 16.0) sh = 16.0;
                draw_sparkline(cr, cx, y + (h - sh) * 0.5, viz_w, sh,
                               hist, hn, 0.0, 100.0, col, true);
            } else {
                double bh = 6.0;
                draw_inline_progress(cr, cx, y + (h - bh) * 0.5, viz_w, bh,
                                     (double)m[i].pct / 100.0, col, "@dd_track");
            }
            cx += viz_w;
        }
    }
}

static bool sm_click(Widget *w, uint32_t button, int x, int y) {
    (void)button; (void)x; (void)y;
    bar_dropdown_toggle(w->bar, w);
    return true;
}

static bool sm_tooltip(Widget *w, int x, int y, char *buf, size_t cap,
                       bool *is_markup) {
    (void)w;
    (void)x;
    (void)y;
    if (!buf || cap == 0) return false;
    if (is_markup) *is_markup = false;
    buf[0] = '\0';

    const SysmonStore *s = sysmon_store_get();
    long long now_ms = render_now_ms();
    if (!s->sampled_once || now_ms != s->last_sample_ms)
        sysmon_store_sample(now_ms, true, true, true, true, false);
    s = sysmon_store_get();

    char *p = buf;
    size_t left = cap;
    int n = 0;
    char tmp[48];
#define TAPP(...) do { \
    n = snprintf(p, left, __VA_ARGS__); \
    if (n > 0) { \
        size_t adv = (size_t)n < left ? (size_t)n : left - 1; \
        p += adv; \
        left -= adv; \
    } \
} while (0)

    TAPP("CPU: %d%%", s->cpu_pct);
    if (s->has_cpu_freq) {
        fmt_mhz(tmp, sizeof(tmp), s->cpu_freq_avg_mhz);
        TAPP("  %s", tmp);
    }
    if (s->has_cpu_temp)
        TAPP("  %d°C", s->cpu_temp_c);

    if (s->ram_total_kb > 0) {
        TAPP("\nRAM: %.1f/%.1f GiB (%d%%)",
             s->ram_used_kb / 1048576.0,
             s->ram_total_kb / 1048576.0,
             s->ram_pct);
    } else {
        TAPP("\nRAM: %d%%", s->ram_pct);
    }

    if (s->ngpus > 0) {
        int gi = (s->primary_gpu >= 0 && s->primary_gpu < s->ngpus)
                     ? s->primary_gpu
                     : 0;
        const GpuCard *g = &s->gpus[gi];
        if (g->has_busy) {
            TAPP("\nGPU: %d%%", g->busy_pct);
        } else if (g->has_freq) {
            fmt_mhz(tmp, sizeof(tmp), g->freq_mhz);
            TAPP("\nGPU: %s", tmp);
        } else {
            TAPP("\nGPU: N/A");
        }
        if (g->has_vram && g->vram_total > 0) {
            if (g->vram_total >= 1073741824ULL) {
                TAPP("  VRAM %.1f/%.1f GiB",
                     g->vram_used / 1073741824.0,
                     g->vram_total / 1073741824.0);
            } else {
                TAPP("  VRAM %.0f/%.0f MiB",
                     g->vram_used / 1048576.0,
                     g->vram_total / 1048576.0);
            }
        }
        if (g->has_temp)
            TAPP("  %d°C", g->temp_c);
    }
#undef TAPP
    return buf[0] != '\0';
}

/* ------------------------------------------------------------------ */
/* Drop-down shared layout & drawing helpers                          */
/* ------------------------------------------------------------------ */

static int sm_dd_cols(const SysmonData *d, const SysmonStore *s) {
    int cols = d->dd_columns;
    if (cols <= 0) {
        if (s->ncpu <= 8) cols = 1;
        else if (s->ncpu <= 32) cols = 2;
        else if (s->ncpu <= 64) cols = 3;
        else cols = 4;
    }
    if (cols < 1) cols = 1;
    if (cols > 4) cols = 4;
    return cols;
}

static int sm_dd_popup_width(const SysmonData *d, const SysmonStore *s) {
    int cols = sm_dd_cols(d, s);
    int w = SM_MIN_WIDTH;
    if (cols == 3) w = 620;
    else if (cols >= 4) w = SM_MAX_WIDTH;
    if (w > SM_MAX_WIDTH) w = SM_MAX_WIDTH;
    return w;
}

static void sm_tab_layout(int width, int *tab_y, int *tab_h,
                          int *t0x, int *t0w, int *t1x, int *t1w) {
    int total_w = width - DD_PAD * 2;
    int bw = (total_w - SM_TAB_GAP) / 2;
    *tab_y = DD_PAD;
    *tab_h = SM_TAB_H;
    *t0x = DD_PAD;
    *t0w = bw;
    *t1x = DD_PAD + bw + SM_TAB_GAP;
    *t1w = total_w - bw - SM_TAB_GAP;
}

typedef struct {
    int search_x, search_y, search_w, search_h;
    int clear_x, clear_y, clear_w, clear_h;
    int grp_x, grp_y, grp_w, grp_h;
    int card_x, card_y, card_w, card_h;
    int hdr_y, hdr_h;
    int name_x, name_w;
    int ram_x, ram_w;
    int cpu_x, cpu_w;
    int kill_x, kill_w;
    int list_y, list_h;
    int scrollbar_x;
} TmLayout;

static TmLayout sm_tm_layout(int width, int height) {
    TmLayout l = {0};
    int cw = width - DD_PAD * 2;
    if (cw < 100) cw = 100;

    l.search_x = DD_PAD;
    l.search_y = SM_CONTENT_Y;
    l.search_w = cw;
    l.search_h = SM_SEARCH_H;

    l.clear_w = 24;
    l.clear_h = SM_SEARCH_H - 6;
    l.clear_x = l.search_x + l.search_w - l.clear_w - 3;
    l.clear_y = l.search_y + 3;

    l.grp_x = DD_PAD;
    l.grp_y = l.search_y + l.search_h + 6;
    l.grp_w = 102;
    l.grp_h = SM_CTRL_H;

    l.card_x = DD_PAD;
    l.card_y = l.grp_y + l.grp_h + 6;
    l.card_w = cw;
    l.card_h = height - DD_PAD - l.card_y;
    if (l.card_h < 60) l.card_h = 60;

    l.hdr_y = l.card_y + 3;
    l.hdr_h = SM_CARD_HDR_H;

    l.kill_w = 72;
    l.kill_x = l.card_x + l.card_w - 10 - l.kill_w;
    l.cpu_w = 60;
    l.cpu_x = l.kill_x - 6 - l.cpu_w;
    l.ram_w = 78;
    l.ram_x = l.cpu_x - 6 - l.ram_w;
    l.name_x = l.card_x + 8;
    l.name_w = l.ram_x - 6 - l.name_x;
    if (l.name_w < 40) l.name_w = 40;

    l.list_y = l.hdr_y + l.hdr_h + 2;
    l.list_h = (l.card_y + l.card_h) - l.list_y - 4;
    if (l.list_h < 0) l.list_h = 0;
    l.scrollbar_x = l.card_x + l.card_w - 6;
    return l;
}

static void draw_progress_bar(cairo_t *cr, double x, double y, double w,
                              double h, double pct, const char *fg_tok) {
    if (w <= 0.0 || h <= 0.0) return;
    if (pct < 0.0) pct = 0.0;
    if (pct > 100.0) pct = 100.0;
    double rad = h * 0.5;
    double r, g, b, a;
    if (parse_color("@dd_track", &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, x, y, w, h, rad);
        cairo_fill(cr);
    }
    double fw = w * pct / 100.0;
    if (fw > 0.5 && parse_color(fg_tok, &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, x, y, fw, h, rad);
        cairo_fill(cr);
    }
}

static void draw_text_right(cairo_t *cr, PangoLayout *layout, const char *text,
                            int x, int y, int max_w, int line_h,
                            const char *color) {
    if (!cr || !layout || !text || max_w <= 0) return;
    pango_layout_set_width(layout, -1);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
    pango_layout_set_text(layout, text, -1);
    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    if (tw >= max_w) {
        draw_text(cr, layout, text, x, y, max_w, line_h, color, false);
        return;
    }
    draw_text(cr, layout, text, x + max_w - tw, y, max_w, line_h, color, false);
}

/* ------------------------------------------------------------------ */
/* Tab 1 — Hardware Overview sizing & draw                            */
/* ------------------------------------------------------------------ */

static int sm_gpu_card_height(const GpuCard *g) {
    int h = DD_CARD_PAD_Y + DD_CARD_HEADER_H;
    h += 20; /* Core utilization or clock / N/A row */
    if (g->has_vram && g->vram_total > 0) h += 20;
    h += DD_CARD_PAD_Y;
    return h;
}

static int sm_overview_content_height(const SysmonData *d,
                                      const SysmonStore *s) {
    int cols = sm_dd_cols(d, s);
    int rows = s->ncpu > 0 ? (s->ncpu + cols - 1) / cols : 0;
    int cpu_h = DD_CARD_PAD_Y + DD_CARD_HEADER_H + 14 +
                (rows > 0 ? 4 + rows * SM_CORE_ROW_H : 0) + DD_CARD_PAD_Y;
    int ram_h = DD_CARD_PAD_Y + DD_CARD_HEADER_H + 12 + DD_CARD_PAD_Y;
    int total = cpu_h + DD_CARD_GAP + ram_h;

    if (s->ngpus > 0) {
        for (int i = 0; i < s->ngpus; i++)
            total += DD_CARD_GAP + sm_gpu_card_height(&s->gpus[i]);
    } else {
        total += DD_CARD_GAP + DD_CARD_PAD_Y + DD_CARD_HEADER_H + DD_CARD_PAD_Y;
    }

    if (s->ntemps > 0) {
        total += DD_CARD_GAP + DD_CARD_PAD_Y + DD_CARD_HEADER_H +
                 s->ntemps * 18 + DD_CARD_PAD_Y;
    }
    return total;
}

static int sm_ov_max_scroll(Widget *w) {
    SysmonData *d = w->data;
    int view_h = bar_dropdown_height(w->bar) - SM_CONTENT_Y - DD_PAD;
    if (view_h <= 0) return 0;
    int content_h = sm_overview_content_height(d, sysmon_store_get());
    return content_h > view_h ? content_h - view_h : 0;
}

static void sm_dd_draw_overview(Widget *w, cairo_t *cr, int width, int height) {
    SysmonData *d = w->data;
    const SysmonStore *s = sysmon_store_get();
    PangoLayout *layout = bar_dd_layout(w->bar);

    int card_x = DD_PAD;
    int card_w = width - DD_PAD * 2;
    int inner_x = card_x + DD_CARD_PAD;
    int inner_w = card_w - DD_CARD_PAD * 2;

    int view_h = height - SM_CONTENT_Y - DD_PAD;
    int content_h = sm_overview_content_height(d, s);
    int max_scroll = content_h > view_h ? content_h - view_h : 0;
    if (d->ov_scroll_y > max_scroll) d->ov_scroll_y = max_scroll;
    if (d->ov_scroll_y < 0) d->ov_scroll_y = 0;

    cairo_save(cr);
    cairo_rectangle(cr, 0, SM_CONTENT_Y, width, view_h > 0 ? view_h : 0);
    cairo_clip(cr);

    int y = SM_CONTENT_Y - d->ov_scroll_y;
    char buf[128], tmp[48];

    /* CPU card */
    int cols = sm_dd_cols(d, s);
    int rows = s->ncpu > 0 ? (s->ncpu + cols - 1) / cols : 0;
    int cpu_h = DD_CARD_PAD_Y + DD_CARD_HEADER_H + 14 +
                (rows > 0 ? 4 + rows * SM_CORE_ROW_H : 0) + DD_CARD_PAD_Y;
    dd_draw_card(cr, card_x, y, card_w, cpu_h);
    int cy = y + DD_CARD_PAD_Y;
    dd_draw_card_title(cr, layout, "CPU", inner_x, cy, 80);
    bool cpu_spark = (s->hist_len >= 2 && inner_w >= 260);
    if (cpu_spark) {
        double hist[SYSMON_HIST_LEN];
        int hn = sm_copy_hist(s->cpu_hist, s->hist_len, s->hist_pos, hist);
        draw_sparkline(cr, inner_x + 44, cy + (DD_CARD_HEADER_H - 14) * 0.5,
                       80.0, 14.0, hist, hn, 0.0, 100.0,
                       pct_color(s->cpu_pct), true);
    }

    size_t pos = (size_t)snprintf(buf, sizeof(buf), "%d%%", s->cpu_pct);
    if (s->has_cpu_freq && pos < sizeof(buf)) {
        fmt_mhz(tmp, sizeof(tmp), s->cpu_freq_avg_mhz);
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "  %s", tmp);
    }
    if (s->has_cpu_temp && pos < sizeof(buf)) {
        snprintf(buf + pos, sizeof(buf) - pos, "  %d°C", s->cpu_temp_c);
    }
    int cpu_stats_x = cpu_spark ? inner_x + 130 : inner_x + 60;
    draw_text_right(cr, layout, buf, cpu_stats_x, cy,
                    inner_x + inner_w - cpu_stats_x, DD_CARD_HEADER_H,
                    s->has_cpu_temp ? temp_color(s->cpu_temp_c) : "@dd_text");
    cy += DD_CARD_HEADER_H;
    draw_progress_bar(cr, inner_x, cy + 2, inner_w, SM_BAR_H,
                      s->cpu_pct, pct_color(s->cpu_pct));
    cy += 14;

    if (rows > 0) {
        cy += 4;
        int col_gap = 12;
        int col_w = (inner_w - col_gap * (cols - 1)) / cols;
        for (int i = 0; i < s->ncpu; i++) {
            int col = i / rows;
            int row = i % rows;
            int x0 = inner_x + col * (col_w + col_gap);
            int ry = cy + row * SM_CORE_ROW_H;
            snprintf(buf, sizeof(buf), "cpu%d", s->core_id[i]);
            draw_text(cr, layout, buf, x0, ry, 50, SM_CORE_ROW_H,
                      "@dd_text_dim", false);
            int bar_x = x0 + 52;
            int bar_w = col_w - 52 - 40;
            if (bar_w < 8) bar_w = 8;
            draw_progress_bar(cr, bar_x, ry + (SM_CORE_ROW_H - 6) * 0.5,
                              bar_w, 6, s->core_pct[i],
                              pct_color(s->core_pct[i]));
            snprintf(buf, sizeof(buf), "%d%%", s->core_pct[i]);
            draw_text_right(cr, layout, buf, x0 + col_w - 36, ry, 36,
                            SM_CORE_ROW_H, "@dd_text_dim");
        }
    }
    y += cpu_h + DD_CARD_GAP;

    /* RAM card */
    int ram_h = DD_CARD_PAD_Y + DD_CARD_HEADER_H + 12 + DD_CARD_PAD_Y;
    dd_draw_card(cr, card_x, y, card_w, ram_h);
    cy = y + DD_CARD_PAD_Y;
    dd_draw_card_title(cr, layout, "Memory", inner_x, cy, 90);
    bool ram_spark = (s->hist_len >= 2 && inner_w >= 280);
    if (ram_spark) {
        double hist[SYSMON_HIST_LEN];
        int hn = sm_copy_hist(s->ram_hist, s->hist_len, s->hist_pos, hist);
        draw_sparkline(cr, inner_x + 68, cy + (DD_CARD_HEADER_H - 14) * 0.5,
                       80.0, 14.0, hist, hn, 0.0, 100.0,
                       pct_color(s->ram_pct), true);
    }
    if (s->ram_total_kb > 0) {
        snprintf(buf, sizeof(buf), "%.1f / %.1f GiB  %d%%",
                 s->ram_used_kb / 1048576.0, s->ram_total_kb / 1048576.0,
                 s->ram_pct);
    } else {
        snprintf(buf, sizeof(buf), "%d%%", s->ram_pct);
    }
    int ram_stats_x = ram_spark ? inner_x + 154 : inner_x + 80;
    draw_text_right(cr, layout, buf, ram_stats_x, cy,
                    inner_x + inner_w - ram_stats_x, DD_CARD_HEADER_H,
                    "@dd_text");
    cy += DD_CARD_HEADER_H;
    draw_progress_bar(cr, inner_x, cy + 2, inner_w, SM_BAR_H,
                      s->ram_pct, pct_color(s->ram_pct));
    y += ram_h + DD_CARD_GAP;

    /* GPU cards (one per detected AMD/Intel GPU) */
    if (s->ngpus > 0) {
        for (int i = 0; i < s->ngpus; i++) {
            const GpuCard *g = &s->gpus[i];
            int gh = sm_gpu_card_height(g);
            dd_draw_card(cr, card_x, y, card_w, gh);
            cy = y + DD_CARD_PAD_Y;

            const char *vname = g->vendor == GPU_VENDOR_AMD ? "AMD" : "Intel";
            if (s->ngpus == 1)
                snprintf(buf, sizeof(buf), "GPU (%s)", vname);
            else
                snprintf(buf, sizeof(buf), "GPU %d (%s)", i + 1, vname);
            dd_draw_card_title(cr, layout, buf, inner_x, cy, 160);

            buf[0] = '\0';
            pos = 0;
            if (g->has_busy && g->has_freq) {
                fmt_mhz(tmp, sizeof(tmp), g->freq_mhz);
                pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "%s", tmp);
            }
            if (g->has_temp && pos < sizeof(buf)) {
                snprintf(buf + pos, sizeof(buf) - pos, "%s%d°C",
                         pos ? "  " : "", g->temp_c);
            }
            if (buf[0]) {
                draw_text_right(cr, layout, buf, inner_x + 150, cy,
                                inner_w - 150, DD_CARD_HEADER_H,
                                g->has_temp ? temp_color(g->temp_c) : "@dd_text");
            }
            cy += DD_CARD_HEADER_H;

            if (g->has_busy) {
                draw_text(cr, layout, "Core", inner_x, cy, 48, 20,
                          "@dd_text_dim", false);
                int bar_x = inner_x + 52;
                int bar_w = inner_w - 52 - 44;
                if (bar_w < 8) bar_w = 8;
                draw_progress_bar(cr, bar_x, cy + (20 - SM_BAR_H) * 0.5,
                                  bar_w, SM_BAR_H, g->busy_pct,
                                  pct_color(g->busy_pct));
                snprintf(buf, sizeof(buf), "%d%%", g->busy_pct);
                draw_text_right(cr, layout, buf, inner_x + inner_w - 40, cy,
                                40, 20, "@dd_text");
            } else if (g->has_freq) {
                draw_text(cr, layout, "Clock", inner_x, cy, 48, 20,
                          "@dd_text_dim", false);
                if (g->freq_max_mhz > 0) {
                    int fpct = g->freq_mhz * 100 / g->freq_max_mhz;
                    if (fpct > 100) fpct = 100;
                    int bar_x = inner_x + 52;
                    int bar_w = inner_w - 52 - 110;
                    if (bar_w > 16)
                        draw_progress_bar(cr, bar_x, cy + (20 - SM_BAR_H) * 0.5,
                                          bar_w, SM_BAR_H, fpct, "@accent");
                    snprintf(buf, sizeof(buf), "%d / %d MHz",
                             g->freq_mhz, g->freq_max_mhz);
                } else {
                    snprintf(buf, sizeof(buf), "%d MHz", g->freq_mhz);
                }
                draw_text_right(cr, layout, buf, inner_x + inner_w - 108, cy,
                                108, 20, "@dd_text");
            } else {
                draw_text(cr, layout, "Core", inner_x, cy, 48, 20,
                          "@dd_text_dim", false);
                draw_text_right(cr, layout, "N/A", inner_x + 48, cy,
                                inner_w - 48, 20, "@dd_text_dim");
            }
            cy += 20;

            if (g->has_vram && g->vram_total > 0) {
                int vpct = (int)(g->vram_used * 100 / g->vram_total);
                if (vpct > 100) vpct = 100;
                draw_text(cr, layout, "VRAM", inner_x, cy, 48, 20,
                          "@dd_text_dim", false);
                int bar_x = inner_x + 52;
                int bar_w = inner_w - 52 - 120;
                if (bar_w > 16)
                    draw_progress_bar(cr, bar_x, cy + (20 - SM_BAR_H) * 0.5,
                                      bar_w, SM_BAR_H, vpct, pct_color(vpct));
                fmt_bytes_pair(buf, sizeof(buf), g->vram_used, g->vram_total);
                draw_text_right(cr, layout, buf, inner_x + inner_w - 116, cy,
                                116, 20, "@dd_text");
            }

            y += gh + DD_CARD_GAP;
        }
    } else {
        int gh = DD_CARD_PAD_Y + DD_CARD_HEADER_H + DD_CARD_PAD_Y;
        dd_draw_card(cr, card_x, y, card_w, gh);
        cy = y + DD_CARD_PAD_Y;
        dd_draw_card_title(cr, layout, "GPU", inner_x, cy, 60);
        draw_text_right(cr, layout, "No AMD/Intel GPU detected", inner_x + 60,
                        cy, inner_w - 60, DD_CARD_HEADER_H, "@dd_text_dim");
        y += gh + DD_CARD_GAP;
    }

    /* Extra non-duplicate hwmon sensors card */
    if (s->ntemps > 0) {
        int sh = DD_CARD_PAD_Y + DD_CARD_HEADER_H + s->ntemps * 18 +
                 DD_CARD_PAD_Y;
        dd_draw_card(cr, card_x, y, card_w, sh);
        cy = y + DD_CARD_PAD_Y;
        dd_draw_card_title(cr, layout, "Sensors", inner_x, cy, inner_w);
        cy += DD_CARD_HEADER_H;
        for (int i = 0; i < s->ntemps; i++) {
            const char *line = s->temps[i];
            const char *sp = strrchr(line, ' ');
            if (sp && sp > line) {
                char lname[64];
                size_t llen = (size_t)(sp - line);
                if (llen >= sizeof(lname)) llen = sizeof(lname) - 1;
                memcpy(lname, line, llen);
                lname[llen] = '\0';
                draw_text(cr, layout, lname, inner_x, cy, inner_w - 58, 18,
                          "@dd_text_dim", false);
                draw_text_right(cr, layout, sp + 1, inner_x + inner_w - 56, cy,
                                56, 18, "@dd_text");
            } else {
                draw_text(cr, layout, line, inner_x, cy, inner_w, 18,
                          "@dd_text_dim", false);
            }
            cy += 18;
        }
    }

    cairo_restore(cr);
    if (max_scroll > 0) {
        dd_draw_scrollbar(cr, width - 5, SM_CONTENT_Y + 2,
                          view_h - 4, d->ov_scroll_y, content_h, view_h);
    }
}

/* ------------------------------------------------------------------ */
/* Tab 2 — Task Manager draw                                          */
/* ------------------------------------------------------------------ */

static int sm_tm_max_scroll(Widget *w) {
    SysmonData *d = w->data;
    TmLayout l = sm_tm_layout(bar_dropdown_width(w->bar),
                              bar_dropdown_height(w->bar));
    int content_h = d->tm_nrow * DD_ROW_H;
    return content_h > l.list_h ? content_h - l.list_h : 0;
}

static void sm_dd_draw_taskmgr(Widget *w, cairo_t *cr, int width, int height) {
    SysmonData *d = w->data;
    PangoLayout *layout = bar_dd_layout(w->bar);
    TmLayout l = sm_tm_layout(width, height);
    long long now_ms = render_now_ms();
    if (d->confirm_until_ms > 0 && now_ms >= d->confirm_until_ms)
        tm_clear_confirm(d);

    /* Search input box */
    double r, g, b, a;
    if (parse_color("@card_bg", &r, &g, &b, &a) && a > 0.0) {
        cairo_set_source_rgba(cr, r, g, b, a);
        draw_rounded_rect(cr, l.search_x, l.search_y, l.search_w, l.search_h, 6.0);
        cairo_fill(cr);
    }
    draw_rounded_rect_stroke(cr, l.search_x, l.search_y, l.search_w, l.search_h,
                             6.0, d->search_focused ? 1.5 : 1.0,
                             d->search_focused ? "@accent" : "@card_border",
                             OPACITY_UNSET);

    int text_x = l.search_x + 10;
    int text_w = l.search_w - 20 - (d->search_buf[0] ? l.clear_w + 4 : 0);
    if (text_w < 20) text_w = 20;
    if (d->search_buf[0]) {
        draw_text(cr, layout, d->search_buf, text_x, l.search_y, text_w,
                  l.search_h, "@dd_text", false);
    } else {
        draw_text(cr, layout, "Search processes...", text_x, l.search_y,
                  text_w, l.search_h, "@dd_text_dim", false);
    }
    if (d->search_focused) {
        int tw = 0, th = 0;
        if (d->search_buf[0]) {
            pango_layout_set_width(layout, -1);
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
            pango_layout_set_text(layout, d->search_buf, -1);
            pango_layout_get_pixel_size(layout, &tw, &th);
            if (tw > text_w - 2) tw = text_w - 2;
        }
        if (parse_color("@accent", &r, &g, &b, &a) && a > 0.0) {
            cairo_set_source_rgba(cr, r, g, b, a);
            cairo_rectangle(cr, text_x + tw + 1, l.search_y + 7,
                            1.5, l.search_h - 14);
            cairo_fill(cr);
        }
    }
    if (d->search_buf[0]) {
        if (d->hover_id == SM_HOVER_SEARCH_CLEAR)
            dd_draw_hover_rect(cr, l.clear_x, l.clear_y, l.clear_w, l.clear_h,
                               4.0);
        draw_text(cr, layout, "×", l.clear_x, l.clear_y, l.clear_w, l.clear_h,
                  "@dd_text_dim", true);
    }

    /* Controls strip */
    dd_draw_button(cr, layout, l.grp_x, l.grp_y, l.grp_w, l.grp_h,
                   d->group_procs ? "Group: ON" : "Group: OFF",
                   d->group_procs, false, d->hover_id == SM_HOVER_GROUP);
    char count_buf[64];
    if (d->group_procs)
        snprintf(count_buf, sizeof(count_buf), "%d groups  (%d procs)",
                 d->tm_nrow, d->tm_nproc);
    else
        snprintf(count_buf, sizeof(count_buf), "%d processes", d->tm_nrow);
    draw_text_right(cr, layout, count_buf, l.grp_x + l.grp_w + 8, l.grp_y,
                    l.search_w - l.grp_w - 8, l.grp_h, "@dd_text_dim");

    /* Process list card */
    dd_draw_card(cr, l.card_x, l.card_y, l.card_w, l.card_h);

    /* Clickable column headers */
    const char *arrow = d->sort_desc ? " ▾" : " ▴";
    char hbuf[32];
    if (d->hover_id == SM_HOVER_COL_NAME)
        dd_draw_hover_rect(cr, l.name_x - 3, l.hdr_y, l.name_w + 6, l.hdr_h, 4.0);
    snprintf(hbuf, sizeof(hbuf), "Name%s",
             d->sort_col == SM_SORT_NAME ? arrow : "");
    draw_text(cr, layout, hbuf, l.name_x, l.hdr_y, l.name_w, l.hdr_h,
              d->sort_col == SM_SORT_NAME ? "@accent" : "@dd_header", false);

    if (d->hover_id == SM_HOVER_COL_RAM)
        dd_draw_hover_rect(cr, l.ram_x - 2, l.hdr_y, l.ram_w + 4, l.hdr_h, 4.0);
    snprintf(hbuf, sizeof(hbuf), "RAM%s",
             d->sort_col == SM_SORT_RAM ? arrow : "");
    draw_text_right(cr, layout, hbuf, l.ram_x, l.hdr_y, l.ram_w, l.hdr_h,
                    d->sort_col == SM_SORT_RAM ? "@accent" : "@dd_header");

    if (d->hover_id == SM_HOVER_COL_CPU)
        dd_draw_hover_rect(cr, l.cpu_x - 2, l.hdr_y, l.cpu_w + 4, l.hdr_h, 4.0);
    snprintf(hbuf, sizeof(hbuf), "CPU %%%s",
             d->sort_col == SM_SORT_CPU ? arrow : "");
    draw_text_right(cr, layout, hbuf, l.cpu_x, l.hdr_y, l.cpu_w, l.hdr_h,
                    d->sort_col == SM_SORT_CPU ? "@accent" : "@dd_header");

    dd_draw_sep(cr, l.card_x + 1, l.hdr_y + l.hdr_h, l.card_w - 2);

    /* Scrollable rows */
    int content_h = d->tm_nrow * DD_ROW_H;
    int max_scroll = content_h > l.list_h ? content_h - l.list_h : 0;
    if (d->tm_scroll_y > max_scroll) d->tm_scroll_y = max_scroll;
    if (d->tm_scroll_y < 0) d->tm_scroll_y = 0;

    cairo_save(cr);
    cairo_rectangle(cr, l.card_x + 1, l.list_y, l.card_w - 2, l.list_h);
    cairo_clip(cr);

    if (d->tm_nrow == 0) {
        draw_text(cr, layout,
                  d->search_buf[0] ? "No matching processes" : "No processes",
                  l.card_x + 10, l.list_y + 12, l.card_w - 20, DD_ROW_H,
                  "@dd_text_dim", true);
    } else {
        int first = d->tm_scroll_y / DD_ROW_H;
        int last = (d->tm_scroll_y + l.list_h) / DD_ROW_H + 1;
        if (first < 0) first = 0;
        if (last > d->tm_nrow) last = d->tm_nrow;

        for (int i = first; i < last; i++) {
            const ProcRow *row = &d->tm_rows[i];
            int ry = l.list_y + i * DD_ROW_H - d->tm_scroll_y;
            bool row_hover = (d->hover_id == SM_HOVER_ROW_BASE + i ||
                              d->hover_id == SM_HOVER_KILL_BASE + i);
            bool btn_hover = (d->hover_id == SM_HOVER_KILL_BASE + i);
            bool armed = tm_row_is_armed(d, row, now_ms);

            if (row_hover) {
                dd_draw_hover_rect(cr, l.card_x + 4, ry + 1,
                                   l.card_w - 12, DD_ROW_H - 2, 5.0);
            }

            char name_buf[96];
            if (d->group_procs && row->count > 1)
                snprintf(name_buf, sizeof(name_buf), "%s (%d)",
                         row->comm, row->count);
            else
                snprintf(name_buf, sizeof(name_buf), "%s", row->comm);
            draw_text(cr, layout, name_buf, l.name_x, ry, l.name_w, DD_ROW_H,
                      "@dd_text", false);

            char ram_buf[32], cpu_buf[24];
            fmt_kb_size(ram_buf, sizeof(ram_buf), row->rss_kb);
            draw_text_right(cr, layout, ram_buf, l.ram_x, ry, l.ram_w,
                            DD_ROW_H, "@dd_text_dim");

            snprintf(cpu_buf, sizeof(cpu_buf), "%.1f%%", row->cpu_pct);
            const char *cpu_col = row->cpu_pct >= 80.0 ? "@danger"
                                : row->cpu_pct >= 30.0 ? "@warn"
                                                       : "@dd_text";
            draw_text_right(cr, layout, cpu_buf, l.cpu_x, ry, l.cpu_w,
                            DD_ROW_H, cpu_col);

            dd_draw_button(cr, layout, l.kill_x, ry + 3, l.kill_w, DD_ROW_H - 6,
                           armed ? "Confirm?" : "Kill",
                           armed, true, btn_hover);
        }
    }

    cairo_restore(cr);
    if (max_scroll > 0) {
        dd_draw_scrollbar(cr, l.scrollbar_x, l.list_y + 2,
                          l.list_h - 4, d->tm_scroll_y, content_h, l.list_h);
    }
}

/* ------------------------------------------------------------------ */
/* Drop-down WidgetOps callbacks                                      */
/* ------------------------------------------------------------------ */

static void sm_dd_size(Widget *w, int *width, int *height) {
    SysmonData *d = w->data;
    long long now_ms = render_now_ms();
    /* Ensure GPU/VRAM/temp/freq are populated when the drop-down opens even if
     * hidden from the bar label. */
    sysmon_store_sample(now_ms, true, true, true, true, false);
    const SysmonStore *s = sysmon_store_get();

    *width = sm_dd_popup_width(d, s);
    int max_h = bar_dropdown_max_height(w->bar);
    /* Keep a unified height across Overview and Task Manager tabs so switching
     * tabs repaints in place without resizing the Wayland layer surface. */
    int ov_h = SM_CONTENT_Y + sm_overview_content_height(d, s) + DD_PAD;
    int h = ov_h > SM_TM_HEIGHT ? ov_h : SM_TM_HEIGHT;
    if (h > max_h) h = max_h;
    *height = h;
}

static void sm_dd_draw(Widget *w, cairo_t *cr, int width, int height) {
    SysmonData *d = w->data;
    PangoLayout *layout = bar_dd_layout(w->bar);
    dd_draw_popup_bg(cr, width, height, bar_dd_bg_opacity(w->bar, w));

    int tab_y, tab_h, t0x, t0w, t1x, t1w;
    sm_tab_layout(width, &tab_y, &tab_h, &t0x, &t0w, &t1x, &t1w);
    dd_draw_button(cr, layout, t0x, tab_y, t0w, tab_h, "Overview",
                   d->active_tab == SM_TAB_OVERVIEW, false,
                   d->hover_id == SM_HOVER_TAB_OV);
    dd_draw_button(cr, layout, t1x, tab_y, t1w, tab_h, "Task Manager",
                   d->active_tab == SM_TAB_TASKMGR, false,
                   d->hover_id == SM_HOVER_TAB_TM);

    if (d->active_tab == SM_TAB_TASKMGR)
        sm_dd_draw_taskmgr(w, cr, width, height);
    else
        sm_dd_draw_overview(w, cr, width, height);
}

static int sm_dd_hover_id(Widget *w, int x, int y) {
    if (x < 0 || y < 0) return SM_HOVER_NONE;
    SysmonData *d = w->data;
    int width = bar_dropdown_width(w->bar);
    int height = bar_dropdown_height(w->bar);
    if (width <= 0) width = sm_dd_popup_width(d, sysmon_store_get());

    int tab_y, tab_h, t0x, t0w, t1x, t1w;
    sm_tab_layout(width, &tab_y, &tab_h, &t0x, &t0w, &t1x, &t1w);
    if (point_in_rect(x, y, t0x, tab_y, t0w, tab_h)) return SM_HOVER_TAB_OV;
    if (point_in_rect(x, y, t1x, tab_y, t1w, tab_h)) return SM_HOVER_TAB_TM;

    if (d->active_tab != SM_TAB_TASKMGR) return SM_HOVER_NONE;

    TmLayout l = sm_tm_layout(width, height);
    if (d->search_buf[0] &&
        point_in_rect(x, y, l.clear_x, l.clear_y, l.clear_w, l.clear_h))
        return SM_HOVER_SEARCH_CLEAR;
    if (point_in_rect(x, y, l.search_x, l.search_y, l.search_w, l.search_h))
        return SM_HOVER_SEARCH;
    if (point_in_rect(x, y, l.grp_x, l.grp_y, l.grp_w, l.grp_h))
        return SM_HOVER_GROUP;
    if (point_in_rect(x, y, l.name_x - 3, l.hdr_y, l.name_w + 6, l.hdr_h))
        return SM_HOVER_COL_NAME;
    if (point_in_rect(x, y, l.ram_x - 2, l.hdr_y, l.ram_w + 4, l.hdr_h))
        return SM_HOVER_COL_RAM;
    if (point_in_rect(x, y, l.cpu_x - 2, l.hdr_y, l.cpu_w + 4, l.hdr_h))
        return SM_HOVER_COL_CPU;

    if (point_in_rect(x, y, l.card_x + 1, l.list_y, l.card_w - 2, l.list_h)) {
        int rel_y = y - l.list_y + d->tm_scroll_y;
        int idx = rel_y / DD_ROW_H;
        if (idx >= 0 && idx < d->tm_nrow) {
            int ry = l.list_y + idx * DD_ROW_H - d->tm_scroll_y;
            if (point_in_rect(x, y, l.kill_x, ry + 3, l.kill_w, DD_ROW_H - 6))
                return SM_HOVER_KILL_BASE + idx;
            return SM_HOVER_ROW_BASE + idx;
        }
    }
    return SM_HOVER_NONE;
}

static void sm_dd_motion(Widget *w, int x, int y) {
    SysmonData *d = w->data;
    d->hover_id = sm_dd_hover_id(w, x, y);
}

static void sm_dd_switch_tab(Widget *w, int tab) {
    SysmonData *d = w->data;
    if (d->active_tab == tab) return;
    d->active_tab = tab;
    d->hover_id = SM_HOVER_NONE;
    if (tab == SM_TAB_TASKMGR) {
        d->search_focused = true;
        d->tm_scroll_y = 0;
        tm_clear_confirm(d);
        long long now_ms = render_now_ms();
        tm_sample(d, now_ms);
        bar_dropdown_set_next_tick(w->bar, now_ms + SM_TM_TICK_MS);
    } else {
        d->search_focused = false;
        d->ov_scroll_y = 0;
        bar_dropdown_set_next_tick(w->bar, 0);
        tm_free(d);
    }
    bar_dropdown_refresh_size(w->bar);
}

static int sm_tm_selected_row(const SysmonData *d) {
    int idx = -1;
    if (d->hover_id >= SM_HOVER_KILL_BASE)
        idx = d->hover_id - SM_HOVER_KILL_BASE;
    else if (d->hover_id >= SM_HOVER_ROW_BASE)
        idx = d->hover_id - SM_HOVER_ROW_BASE;
    if (idx < 0 || idx >= d->tm_nrow) return -1;
    return idx;
}

static void sm_tm_ensure_visible(Widget *w, int idx) {
    SysmonData *d = w->data;
    if (idx < 0 || idx >= d->tm_nrow) return;
    int dw = bar_dropdown_width(w->bar);
    int dh = bar_dropdown_height(w->bar);
    if (dw <= 0 || dh <= 0) return;
    TmLayout l = sm_tm_layout(dw, dh);
    if (l.list_h <= 0) return;
    int row_top = idx * DD_ROW_H;
    int row_bot = row_top + DD_ROW_H;
    if (row_top < d->tm_scroll_y)
        d->tm_scroll_y = row_top;
    else if (row_bot > d->tm_scroll_y + l.list_h)
        d->tm_scroll_y = row_bot - l.list_h;
    int max_scroll = sm_tm_max_scroll(w);
    if (d->tm_scroll_y < 0) d->tm_scroll_y = 0;
    if (d->tm_scroll_y > max_scroll) d->tm_scroll_y = max_scroll;
}

static void sm_tm_select_row(Widget *w, int idx) {
    SysmonData *d = w->data;
    if (d->tm_nrow <= 0) {
        d->hover_id = SM_HOVER_NONE;
        return;
    }
    if (idx < 0) idx = 0;
    if (idx >= d->tm_nrow) idx = d->tm_nrow - 1;
    d->hover_id = SM_HOVER_ROW_BASE + idx;
    sm_tm_ensure_visible(w, idx);
}

static void sm_ov_scroll_by(Widget *w, int delta_px) {
    SysmonData *d = w->data;
    int max_scroll = sm_ov_max_scroll(w);
    d->ov_scroll_y += delta_px;
    if (d->ov_scroll_y < 0) d->ov_scroll_y = 0;
    if (d->ov_scroll_y > max_scroll) d->ov_scroll_y = max_scroll;
}

static bool sm_tm_kill_row(Widget *w, int idx, long long now_ms) {
    SysmonData *d = w->data;
    if (idx < 0 || idx >= d->tm_nrow) return false;
    const ProcRow *row = &d->tm_rows[idx];
    if (tm_row_is_armed(d, row, now_ms)) {
        bool was_row_sel = (d->hover_id >= SM_HOVER_ROW_BASE);
        tm_signal_row(d, row, SIGTERM);
        tm_clear_confirm(d);
        tm_sample(d, now_ms);
        if (was_row_sel) {
            if (d->tm_nrow <= 0) {
                d->hover_id = SM_HOVER_NONE;
            } else if (idx >= d->tm_nrow) {
                sm_tm_select_row(w, d->tm_nrow - 1);
            } else {
                sm_tm_ensure_visible(w, idx);
            }
        }
        return true;
    }
    d->confirm_until_ms = now_ms + SM_CONFIRM_MS;
    d->confirm_is_group = d->group_procs;
    if (d->group_procs) {
        d->confirm_pid = 0;
        snprintf(d->confirm_comm, sizeof(d->confirm_comm), "%s", row->comm);
    } else if (row->count > 0 && row->pid_offset >= 0 &&
               row->pid_offset < d->tm_view_npids) {
        d->confirm_pid = d->tm_view_pids[row->pid_offset];
        d->confirm_comm[0] = '\0';
    } else {
        tm_clear_confirm(d);
        return false;
    }
    bar_dropdown_set_next_tick(w->bar, now_ms + SM_TM_TICK_MS);
    return true;
}

static bool sm_dd_click(Widget *w, uint32_t button, int x, int y) {
    SysmonData *d = w->data;
    int hit = sm_dd_hover_id(w, x, y);
    long long now_ms = render_now_ms();

    if (button == BTN_LEFT) {
        if (hit == SM_HOVER_TAB_OV) {
            sm_dd_switch_tab(w, SM_TAB_OVERVIEW);
            return true;
        }
        if (hit == SM_HOVER_TAB_TM) {
            sm_dd_switch_tab(w, SM_TAB_TASKMGR);
            return true;
        }
    }

    if (d->active_tab != SM_TAB_TASKMGR) return false;

    if (button == BTN_LEFT) {
        if (hit == SM_HOVER_SEARCH_CLEAR) {
            d->search_buf[0] = '\0';
            d->search_focused = true;
            d->tm_scroll_y = 0;
            tm_clear_confirm(d);
            tm_rebuild_view(d);
            return true;
        }
        if (hit == SM_HOVER_SEARCH) {
            d->search_focused = true;
            return true;
        }
        /* Clicking outside the search box releases focus so pointer-leave
         * autohide resumes until the user clicks the search box again. */
        d->search_focused = false;

        if (hit == SM_HOVER_GROUP) {
            d->group_procs = !d->group_procs;
            d->tm_scroll_y = 0;
            tm_clear_confirm(d);
            tm_rebuild_view(d);
            return true;
        }
        if (hit == SM_HOVER_COL_NAME || hit == SM_HOVER_COL_RAM ||
            hit == SM_HOVER_COL_CPU) {
            int col = hit == SM_HOVER_COL_NAME ? SM_SORT_NAME
                    : hit == SM_HOVER_COL_RAM  ? SM_SORT_RAM
                                               : SM_SORT_CPU;
            if (d->sort_col == col) d->sort_desc = !d->sort_desc;
            else {
                d->sort_col = col;
                d->sort_desc = true;
            }
            d->tm_scroll_y = 0;
            tm_rebuild_view(d);
            return true;
        }
        if (hit >= SM_HOVER_KILL_BASE) {
            return sm_tm_kill_row(w, hit - SM_HOVER_KILL_BASE, now_ms);
        }
        return true;
    }

    if (button == BTN_RIGHT && hit >= SM_HOVER_KILL_BASE) {
        int idx = hit - SM_HOVER_KILL_BASE;
        if (idx >= 0 && idx < d->tm_nrow) {
            const ProcRow *row = &d->tm_rows[idx];
            if (tm_row_is_armed(d, row, now_ms)) {
                tm_signal_row(d, row, SIGKILL);
                tm_clear_confirm(d);
                tm_sample(d, now_ms);
                return true;
            }
        }
    }
    return false;
}

static void sm_dd_scroll(Widget *w, int axis, int delta) {
    if (axis != 0 || delta == 0) return;
    SysmonData *d = w->data;
    int step = delta * 3;
    if (d->active_tab == SM_TAB_TASKMGR) {
        int max_scroll = sm_tm_max_scroll(w);
        d->tm_scroll_y -= step;
        if (d->tm_scroll_y < 0) d->tm_scroll_y = 0;
        if (d->tm_scroll_y > max_scroll) d->tm_scroll_y = max_scroll;
    } else {
        int max_scroll = sm_ov_max_scroll(w);
        d->ov_scroll_y -= step;
        if (d->ov_scroll_y < 0) d->ov_scroll_y = 0;
        if (d->ov_scroll_y > max_scroll) d->ov_scroll_y = max_scroll;
    }
}

static bool sm_dd_key(Widget *w, uint32_t key, uint32_t state,
                      const char *utf8, uint32_t sym, uint32_t mods) {
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return false;
    SysmonData *d = w->data;

    if (d->active_tab == SM_TAB_TASKMGR && d->search_focused) {
        if (key == KEY_TAB && (mods & WL_MOD_CTRL)) {
            sm_dd_switch_tab(w, SM_TAB_OVERVIEW);
            return true;
        }

        if (key == KEY_DOWN) {
            if (d->tm_nrow > 0) {
                d->search_focused = false;
                sm_tm_select_row(w, 0);
                return true;
            }
            return false;
        }

        if (key == KEY_ESC) {
            if (d->search_buf[0] != '\0') {
                d->search_buf[0] = '\0';
                d->tm_scroll_y = 0;
                tm_rebuild_view(d);
                return true;
            }
            d->search_focused = false;
            return true;
        }

        if (key == KEY_BACKSPACE) {
            if (mods & WL_MOD_CTRL) {
                d->search_buf[0] = '\0';
            } else {
                size_t len = strlen(d->search_buf);
                while (len > 0 && ((unsigned char)d->search_buf[len - 1] & 0xC0) == 0x80)
                    len--;
                if (len > 0) len--;
                d->search_buf[len] = '\0';
            }
            d->tm_scroll_y = 0;
            tm_rebuild_view(d);
            return true;
        }

        if (key == KEY_DELETE) {
            if ((mods & WL_MOD_CTRL) && d->search_buf[0] != '\0') {
                d->search_buf[0] = '\0';
                d->tm_scroll_y = 0;
                tm_rebuild_view(d);
            }
            return true;
        }

        if ((mods & WL_MOD_CTRL) && (key == KEY_U || sym == 'u' || sym == 'U')) {
            d->search_buf[0] = '\0';
            d->tm_scroll_y = 0;
            tm_rebuild_view(d);
            return true;
        }

        if ((mods & (WL_MOD_CTRL | WL_MOD_ALT | WL_MOD_SUPER)) || !utf8 || !utf8[0])
            return false;

        size_t cur = strlen(d->search_buf);
        bool changed = false;
        const char *p = utf8;
        while (*p) {
            unsigned char c = (unsigned char)*p;
            if (c < 0x20 || c == 0x7f) {
                p++;
                continue;
            }
            size_t clen = utf8_char_len(c);
            size_t avail = strlen(p);
            if (clen > avail) break;
            if (cur + clen >= sizeof(d->search_buf)) break;
            memcpy(d->search_buf + cur, p, clen);
            cur += clen;
            d->search_buf[cur] = '\0';
            p += clen;
            changed = true;
        }
        if (changed) {
            d->tm_scroll_y = 0;
            tm_rebuild_view(d);
            return true;
        }
        return false;
    }

    if (key == KEY_ESC) return false;

    bool no_cmd = !(mods & (WL_MOD_CTRL | WL_MOD_ALT | WL_MOD_SUPER));
    if ((key == KEY_TAB && !(mods & (WL_MOD_ALT | WL_MOD_SUPER))) ||
        (no_cmd && (key == KEY_LEFT || key == KEY_RIGHT))) {
        int next_tab = (d->active_tab == SM_TAB_OVERVIEW) ? SM_TAB_TASKMGR
                                                          : SM_TAB_OVERVIEW;
        sm_dd_switch_tab(w, next_tab);
        return true;
    }

    if (!no_cmd) return false;

    if (d->active_tab == SM_TAB_OVERVIEW) {
        if (key == KEY_DOWN || key == KEY_J) {
            sm_ov_scroll_by(w, 36);
            return true;
        }
        if (key == KEY_UP || key == KEY_K) {
            sm_ov_scroll_by(w, -36);
            return true;
        }
        if (key == KEY_PAGEDOWN) {
            sm_ov_scroll_by(w, 140);
            return true;
        }
        if (key == KEY_PAGEUP) {
            sm_ov_scroll_by(w, -140);
            return true;
        }
        return false;
    }

    /* Task Manager keyboard navigation (search unfocused). */
    if ((key == KEY_SLASH && !(mods & WL_MOD_SHIFT)) || sym == '/') {
        d->search_focused = true;
        return true;
    }
    if (key == KEY_DOWN || key == KEY_J) {
        if (d->tm_nrow > 0) {
            int cur = sm_tm_selected_row(d);
            int next = (cur < 0) ? 0 : cur + 1;
            sm_tm_select_row(w, next);
        }
        return true;
    }
    if (key == KEY_UP || key == KEY_K) {
        if (d->tm_nrow > 0) {
            int cur = sm_tm_selected_row(d);
            int next = (cur <= 0) ? 0 : cur - 1;
            sm_tm_select_row(w, next);
        }
        return true;
    }
    if (key == KEY_PAGEDOWN || key == KEY_PAGEUP) {
        if (d->tm_nrow > 0) {
            TmLayout l = sm_tm_layout(bar_dropdown_width(w->bar),
                                      bar_dropdown_height(w->bar));
            int page = l.list_h > DD_ROW_H ? l.list_h / DD_ROW_H : 1;
            int cur = sm_tm_selected_row(d);
            int next = (cur < 0) ? 0
                     : (key == KEY_PAGEDOWN ? cur + page : cur - page);
            sm_tm_select_row(w, next);
        }
        return true;
    }
    if (key == KEY_ENTER || key == KEY_KPENTER) {
        int sel = sm_tm_selected_row(d);
        if (sel >= 0 && sel < d->tm_nrow)
            return sm_tm_kill_row(w, sel, render_now_ms());
        return false;
    }
    if (key == KEY_G) {
        bool had_sel = (d->hover_id >= SM_HOVER_ROW_BASE);
        d->group_procs = !d->group_procs;
        d->tm_scroll_y = 0;
        tm_clear_confirm(d);
        tm_rebuild_view(d);
        if (had_sel)
            d->hover_id = d->tm_nrow > 0 ? SM_HOVER_ROW_BASE : SM_HOVER_NONE;
        return true;
    }
    return false;
}

static bool sm_dd_busy(Widget *w) {
    SysmonData *d = w->data;
    return d->active_tab == SM_TAB_TASKMGR && d->search_focused;
}

static void sm_dd_tick(Widget *w, long long now_ms) {
    SysmonData *d = w->data;
    if (!sm_dropdown_open(w)) return;
    if (d->active_tab != SM_TAB_TASKMGR) {
        bar_dropdown_set_next_tick(w->bar, 0);
        return;
    }

    bool redraw = false;
    if (d->confirm_until_ms > 0 && now_ms >= d->confirm_until_ms) {
        tm_clear_confirm(d);
        redraw = true;
    }
    if (d->tm_last_sample_ms == 0 || now_ms - d->tm_last_sample_ms >= 950) {
        tm_sample(d, now_ms);
        redraw = true;
    }
    long long next = d->tm_last_sample_ms + SM_TM_TICK_MS;
    if (next <= now_ms) next = now_ms + SM_TM_TICK_MS;
    if (d->confirm_until_ms > now_ms && d->confirm_until_ms < next)
        next = d->confirm_until_ms;
    bar_dropdown_set_next_tick(w->bar, next);
    if (redraw) bar_dropdown_redraw(w->bar);
}

static void sm_dd_close(Widget *w) {
    SysmonData *d = w->data;
    bar_dropdown_set_next_tick(w->bar, 0);
    d->active_tab = SM_TAB_OVERVIEW;
    d->hover_id = SM_HOVER_NONE;
    d->ov_scroll_y = 0;
    d->search_buf[0] = '\0';
    d->search_focused = false;
    tm_free(d);
}

static void sm_init(Widget *w) {
    long long now_ms = render_now_ms();
    sm_update(w, now_ms);
    w->next_tick = sm_next_tick(now_ms);
}

static void sm_destroy(Widget *w) {
    SysmonData *d = w->data;
    if (d) {
        tm_free(d);
        free(d);
    }
    sysmon_store_release();
}

Widget *sysmon_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    SysmonData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    sysmon_store_acquire();
    snprintf(w->name, sizeof(w->name), "sysmon");
    w->bar = bar;
    w->data = d;
    const char *show = widget_opt_str(cfg, "sysmon", "show", "cpu,ram,gpu,vram,temp");
    d->show_cpu = strstr(show, "cpu") != NULL;
    d->show_ram = strstr(show, "ram") != NULL;
    d->show_gpu = strstr(show, "gpu") != NULL;
    d->show_vram = strstr(show, "vram") != NULL;
    d->show_temp = strstr(show, "temp") != NULL;
    const char *style = widget_opt_str(cfg, "sysmon", "style", "text");
    if (strcmp(style, "bars") == 0) d->style = SM_STYLE_BARS;
    else if (strcmp(style, "sparkline") == 0) d->style = SM_STYLE_SPARKLINE;
    else d->style = SM_STYLE_TEXT;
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

    d->active_tab = SM_TAB_OVERVIEW;
    d->hover_id = SM_HOVER_NONE;
    d->group_procs = true;
    d->sort_col = SM_SORT_CPU;
    d->sort_desc = true;

    static const struct WidgetOps ops = {
        .init = sm_init,
        .measure = sm_measure,
        .draw = sm_draw,
        .click = sm_click,
        .tooltip = sm_tooltip,
        .tick = sm_tick,
        .dropdown_size = sm_dd_size,
        .dropdown_draw = sm_dd_draw,
        .dropdown_click = sm_dd_click,
        .dropdown_motion = sm_dd_motion,
        .dropdown_scroll = sm_dd_scroll,
        .dropdown_key = sm_dd_key,
        .dropdown_busy = sm_dd_busy,
        .dropdown_tick = sm_dd_tick,
        .dropdown_hover_id = sm_dd_hover_id,
        .dropdown_close = sm_dd_close,
        .destroy = sm_destroy,
    };
    w->ops = &ops;
    return w;
}
