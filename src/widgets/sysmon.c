/* sysmon.c — CPU/GPU/RAM/VRAM load monitor with a two-tab grouped-card
 * Hardware Overview & Task Manager drop-down.
 *
 * Raw hardware collection (/proc/stat, /proc/meminfo, cpufreq/cpuinfo, DRM GPU
 * sysfs, hwmon) is owned by a process-wide SysmonStore singleton so
 * multi-monitor bars sample each source at most once per second. Per-process
 * /proc/<pid> scanning is strictly lazy: it runs only inside a widget instance
 * while its drop-down is open on the Task Manager tab, and all process tables
 * are freed immediately when switching back to Overview, closing, or
 * destroying the widget. */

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

#include "render.h"
#include "wayland.h"
#include "widget_int.h"

#define MAX_CPU 256
#define MAX_GPUS 8
#define SYSMON_MAX_TEMPS 8
#define SYSMON_MIN_INTERVAL_MS 900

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

typedef enum {
    GPU_VENDOR_UNKNOWN = 0,
    GPU_VENDOR_AMD,
    GPU_VENDOR_INTEL,
} GpuVendor;

typedef struct {
    int card_num;
    GpuVendor vendor;
    char driver[24];
    char hwmon_name[64];

    char busy_path[256];
    char idle_path[256];
    unsigned long long prev_idle_ms;
    long long prev_idle_at_ms;
    bool has_busy;
    int busy_pct;

    char vram_used_path[256];
    char vram_total_path[256];
    bool has_vram;
    unsigned long long vram_used;
    unsigned long long vram_total;

    char freq_path[256];
    char freq_max_path[256];
    bool has_freq;
    int freq_mhz;
    int freq_max_mhz;

    char temp_path[384];
    bool has_temp;
    int temp_c;
} GpuCard;

typedef struct {
    char path[384];
    char label[48];
} TempSensor;

typedef struct {
    int refcount;

    unsigned long long prev_total, prev_idle;
    unsigned long long prev_core_total[MAX_CPU], prev_core_idle[MAX_CPU];
    int core_id[MAX_CPU];
    int core_pct[MAX_CPU];
    int ncpu;
    int cpu_pct;

    bool has_cpu_freq;
    int cpu_freq_avg_mhz;
    int cpu_freq_max_mhz;
    bool freq_sampled;
    long long last_freq_ms;

    unsigned long long ram_total_kb;
    unsigned long long ram_used_kb;
    int ram_pct;
    bool sampled_once;
    long long last_sample_ms;

    /* Primary GPU metrics copied strictly from gpus[primary_gpu] (never mixed). */
    int gpu_pct;
    bool has_gpu;
    unsigned long long vram_used, vram_total;
    int primary_gpu;
    GpuCard gpus[MAX_GPUS];
    int ngpus;
    bool gpu_probed;
    bool gpu_sampled;
    long long last_gpu_ms;
    bool vram_sampled;
    long long last_vram_ms;

    int temp_c;
    bool has_temp;
    bool has_cpu_temp;
    int cpu_temp_c;
    char cpu_temp_path[384];
    char temps[SYSMON_MAX_TEMPS][64];
    int ntemps;
    bool hwmon_probed;
    TempSensor sensors[SYSMON_MAX_TEMPS];
    int nsensors;
    bool hwmon_sampled;
    long long last_hwmon_ms;
} SysmonStore;

/* Process-wide shared metrics store; zeroed cleanly when refcount drops to 0. */
static SysmonStore g_sysmon;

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

typedef struct {
    bool show_cpu, show_ram, show_gpu, show_vram, show_temp;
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
/* Shared file / formatting helpers                                   */
/* ------------------------------------------------------------------ */

static bool read_int_file(const char *path, int *out) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fscanf(f, "%d", out) == 1;
    fclose(f);
    return ok;
}

static bool read_ull_file(const char *path, unsigned long long *out) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fscanf(f, "%llu", out) == 1;
    fclose(f);
    return ok;
}

static bool read_hex_file(const char *path, unsigned int *out) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fscanf(f, "%x", out) == 1;
    fclose(f);
    return ok;
}

static bool read_line_trimmed(const char *path, char *buf, size_t cap) {
    if (!cap) return false;
    buf[0] = '\0';
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fgets(buf, (int)cap, f) != NULL;
    fclose(f);
    if (!ok) {
        buf[0] = '\0';
        return false;
    }
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
        buf[--len] = '\0';
    return len > 0;
}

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
/* CPU & memory sampling                                              */
/* ------------------------------------------------------------------ */

static bool parse_cpu_stat_line(const char *line, unsigned long long *total,
                                unsigned long long *idle) {
    unsigned long long v[8] = {0};
    int n = sscanf(line, "%*s %llu %llu %llu %llu %llu %llu %llu %llu",
                   &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
    if (n < 4) return false;
    *idle = v[3] + (n > 4 ? v[4] : 0);
    unsigned long long sum = 0;
    for (int i = 0; i < 8 && i < n; i++) sum += v[i];
    *total = sum;
    return true;
}

static bool read_total_cpu_jiffies(unsigned long long *out_total) {
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return false;
    char line[512];
    bool ok = false;
    if (fgets(line, sizeof(line), f) && strncmp(line, "cpu ", 4) == 0) {
        unsigned long long idle = 0;
        ok = parse_cpu_stat_line(line, out_total, &idle);
    }
    fclose(f);
    return ok;
}

static void read_cpu(SysmonStore *s) {
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return;
    char line[512];
    int core = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "cpu", 3) != 0) break;
        unsigned long long total = 0, idle = 0;
        if (!parse_cpu_stat_line(line, &total, &idle)) continue;
        if (line[3] == ' ') {
            if (s->prev_total && total >= s->prev_total && idle >= s->prev_idle) {
                unsigned long long dt = total - s->prev_total;
                unsigned long long di = idle - s->prev_idle;
                if (dt && di <= dt) {
                    int pct = (int)((dt - di) * 100 / dt);
                    s->cpu_pct = pct > 100 ? 100 : pct;
                }
            }
            s->prev_total = total;
            s->prev_idle = idle;
        } else if (isdigit((unsigned char)line[3])) {
            char *end = NULL;
            long idx = strtol(line + 3, &end, 10);
            if (end == line + 3 || (*end != ' ' && *end != '\t') ||
                idx < 0 || idx >= MAX_CPU)
                continue;
            int pct = 0;
            if (s->prev_core_total[idx] &&
                total >= s->prev_core_total[idx] &&
                idle >= s->prev_core_idle[idx]) {
                unsigned long long dt = total - s->prev_core_total[idx];
                unsigned long long di = idle - s->prev_core_idle[idx];
                if (dt && di <= dt) {
                    pct = (int)((dt - di) * 100 / dt);
                    if (pct > 100) pct = 100;
                }
            }
            s->prev_core_total[idx] = total;
            s->prev_core_idle[idx] = idle;
            if (core < MAX_CPU) {
                s->core_id[core] = (int)idx;
                s->core_pct[core] = pct;
                core++;
            }
        }
    }
    s->ncpu = core;
    fclose(f);
}

static void read_cpu_freq(SysmonStore *s) {
    unsigned long long sum_mhz = 0;
    int max_mhz = 0;
    int count = 0;

    for (int i = 0; i < s->ncpu; i++) {
        char path[128];
        int khz = 0;
        snprintf(path, sizeof(path),
                 "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq",
                 s->core_id[i]);
        if (read_int_file(path, &khz) && khz > 0) {
            int mhz = (khz + 500) / 1000;
            sum_mhz += (unsigned long long)mhz;
            if (mhz > max_mhz) max_mhz = mhz;
            count++;
        }
    }

    if (count == 0) {
        FILE *f = fopen("/proc/cpuinfo", "r");
        if (f) {
            char line[256];
            while (fgets(line, sizeof(line), f)) {
                if (strncmp(line, "cpu MHz", 7) != 0) continue;
                const char *colon = strchr(line, ':');
                if (!colon) continue;
                double mhz_d = 0.0;
                if (sscanf(colon + 1, "%lf", &mhz_d) == 1 && mhz_d > 0.0) {
                    int mhz = (int)(mhz_d + 0.5);
                    sum_mhz += (unsigned long long)mhz;
                    if (mhz > max_mhz) max_mhz = mhz;
                    count++;
                }
            }
            fclose(f);
        }
    }

    if (count > 0) {
        s->has_cpu_freq = true;
        s->cpu_freq_avg_mhz = (int)(sum_mhz / (unsigned long long)count);
        s->cpu_freq_max_mhz = max_mhz;
    } else {
        s->has_cpu_freq = false;
        s->cpu_freq_avg_mhz = 0;
        s->cpu_freq_max_mhz = 0;
    }
}

static void read_mem(SysmonStore *s) {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return;
    char key[64];
    unsigned long val;
    unsigned long long total = 0, avail = 0;
    bool have_total = false, have_avail = false;
    while (fscanf(f, "%63s %lu", key, &val) == 2) {
        if (!strcmp(key, "MemTotal:")) {
            total = val;
            have_total = true;
        } else if (!strcmp(key, "MemAvailable:")) {
            avail = val;
            have_avail = true;
        }
        int c;
        while ((c = fgetc(f)) != '\n' && c != EOF) {}
        if (have_total && have_avail) break;
    }
    fclose(f);
    if (have_total && total > 0) {
        if (avail > total) avail = total;
        s->ram_total_kb = total;
        s->ram_used_kb = total - avail;
        s->ram_pct = (int)(s->ram_used_kb * 100 / total);
    }
}

/* ------------------------------------------------------------------ */
/* DRM GPU discovery & sampling (AMD & Intel only)                    */
/* ------------------------------------------------------------------ */

/* Only AMD (amdgpu) and Intel (i915/xe) DRM cards are probed: both expose
 * standard open sysfs telemetry without linking proprietary vendor libraries
 * or spawning helper binaries like nvidia-smi on every tick. */

static bool parse_drm_card_name(const char *name, int *out_idx) {
    if (strncmp(name, "card", 4) != 0 || !name[4]) return false;
    const char *p = name + 4;
    int val = 0;
    while (*p) {
        if (!isdigit((unsigned char)*p)) return false;
        if (val > 999) return false;
        val = val * 10 + (*p - '0');
        p++;
    }
    *out_idx = val;
    return true;
}

static int cmp_gpu_card(const void *a, const void *b) {
    const GpuCard *ga = a;
    const GpuCard *gb = b;
    return (ga->card_num > gb->card_num) - (ga->card_num < gb->card_num);
}

static void probe_gpu_hwmon(GpuCard *g) {
    char hdir_path[256];
    snprintf(hdir_path, sizeof(hdir_path),
             "/sys/class/drm/card%d/device/hwmon", g->card_num);
    DIR *dir = opendir(hdir_path);
    if (!dir) return;
    struct dirent *de;
    while ((de = readdir(dir))) {
        if (de->d_name[0] == '.') continue;
        if (strncmp(de->d_name, "hwmon", 5) != 0) continue;
        snprintf(g->hwmon_name, sizeof(g->hwmon_name), "%.63s", de->d_name);

        char first_path[384] = "";
        int first_c = 0;
        for (int i = 1; i <= 8; i++) {
            char tp[384];
            int wr = snprintf(tp, sizeof(tp), "%s/%.64s/temp%d_input",
                              hdir_path, de->d_name, i);
            if (wr < 0 || (size_t)wr >= sizeof(tp)) continue;
            int milli = 0;
            if (!read_int_file(tp, &milli)) continue;
            int c = milli / 1000;
            if (c <= 0 || c >= 150) continue;

            if (!first_path[0]) {
                snprintf(first_path, sizeof(first_path), "%s", tp);
                first_c = c;
            }
            char lp[384], label[64];
            wr = snprintf(lp, sizeof(lp), "%s/%.64s/temp%d_label",
                          hdir_path, de->d_name, i);
            if (wr < 0 || (size_t)wr >= sizeof(lp)) continue;
            if (read_line_trimmed(lp, label, sizeof(label)) &&
                strcasestr(label, "edge") != NULL) {
                snprintf(g->temp_path, sizeof(g->temp_path), "%s", tp);
                g->temp_c = c;
                g->has_temp = true;
                break;
            }
        }
        if (!g->has_temp && first_path[0]) {
            snprintf(g->temp_path, sizeof(g->temp_path), "%s", first_path);
            g->temp_c = first_c;
            g->has_temp = true;
        }
        break;
    }
    closedir(dir);
}

static void update_primary_gpu(SysmonStore *s) {
    int best = -1;
    for (int i = 0; i < s->ngpus; i++) {
        const GpuCard *g = &s->gpus[i];
        bool has_util = g->busy_path[0] || g->idle_path[0];
        bool has_mem = g->vram_used_path[0] && g->vram_total > 0;
        if (has_util && has_mem) {
            best = i;
            break;
        }
    }
    if (best < 0) {
        for (int i = 0; i < s->ngpus; i++) {
            const GpuCard *g = &s->gpus[i];
            if (g->busy_path[0] || g->idle_path[0]) {
                best = i;
                break;
            }
        }
    }
    if (best < 0) {
        for (int i = 0; i < s->ngpus; i++) {
            const GpuCard *g = &s->gpus[i];
            if (g->vram_used_path[0] && g->vram_total > 0) {
                best = i;
                break;
            }
        }
    }
    if (best < 0 && s->ngpus > 0) best = 0;
    s->primary_gpu = best;
}

static void sync_primary_gpu(SysmonStore *s) {
    s->has_gpu = false;
    s->gpu_pct = 0;
    s->vram_used = 0;
    s->vram_total = 0;
    if (s->primary_gpu < 0 || s->primary_gpu >= s->ngpus) return;
    const GpuCard *g = &s->gpus[s->primary_gpu];
    if (g->has_busy) {
        s->has_gpu = true;
        s->gpu_pct = g->busy_pct;
    }
    if (g->has_vram && g->vram_total > 0) {
        s->vram_used = g->vram_used;
        s->vram_total = g->vram_total;
    }
}

static void probe_drm_gpu(SysmonStore *s, long long now_ms) {
    s->gpu_probed = true;
    s->ngpus = 0;
    s->primary_gpu = -1;
    memset(s->gpus, 0, sizeof(s->gpus));

    DIR *dir = opendir("/sys/class/drm");
    if (!dir) {
        sync_primary_gpu(s);
        return;
    }
    struct dirent *de;
    while ((de = readdir(dir)) && s->ngpus < MAX_GPUS) {
        int card_num = -1;
        if (!parse_drm_card_name(de->d_name, &card_num)) continue;

        char vpath[256], lpath[256], linkbuf[256];
        unsigned int vendor_id = 0;
        snprintf(vpath, sizeof(vpath),
                 "/sys/class/drm/card%d/device/vendor", card_num);
        (void)read_hex_file(vpath, &vendor_id);

        char drv[24] = "";
        snprintf(lpath, sizeof(lpath),
                 "/sys/class/drm/card%d/device/driver", card_num);
        ssize_t n = readlink(lpath, linkbuf, sizeof(linkbuf) - 1);
        if (n > 0) {
            linkbuf[n] = '\0';
            const char *slash = strrchr(linkbuf, '/');
            snprintf(drv, sizeof(drv), "%.23s", slash ? slash + 1 : linkbuf);
        }

        GpuVendor vendor = GPU_VENDOR_UNKNOWN;
        if (vendor_id == 0x1002 || strcmp(drv, "amdgpu") == 0)
            vendor = GPU_VENDOR_AMD;
        else if (vendor_id == 0x8086 || strcmp(drv, "i915") == 0 ||
                 strcmp(drv, "xe") == 0)
            vendor = GPU_VENDOR_INTEL;
        else
            continue;

        GpuCard *g = &s->gpus[s->ngpus++];
        g->card_num = card_num;
        g->vendor = vendor;
        snprintf(g->driver, sizeof(g->driver), "%s", drv);

        char path[256];
        int iv = 0;
        snprintf(path, sizeof(path),
                 "/sys/class/drm/card%d/device/gpu_busy_percent", card_num);
        if (read_int_file(path, &iv)) {
            snprintf(g->busy_path, sizeof(g->busy_path), "%s", path);
            g->busy_pct = iv < 0 ? 0 : (iv > 100 ? 100 : iv);
            g->has_busy = true;
        }

        unsigned long long used = 0, tot = 0;
        snprintf(path, sizeof(path),
                 "/sys/class/drm/card%d/device/mem_info_vram_used", card_num);
        if (read_ull_file(path, &used)) {
            char tpath[256];
            snprintf(tpath, sizeof(tpath),
                     "/sys/class/drm/card%d/device/mem_info_vram_total",
                     card_num);
            if (read_ull_file(tpath, &tot) && tot > 0) {
                snprintf(g->vram_used_path, sizeof(g->vram_used_path), "%s", path);
                snprintf(g->vram_total_path, sizeof(g->vram_total_path), "%s", tpath);
                g->vram_used = used;
                g->vram_total = tot;
                g->has_vram = true;
            }
        }

        if (vendor == GPU_VENDOR_INTEL && !g->busy_path[0]) {
            static const char *const cur_fmts[] = {
                "/sys/class/drm/card%d/gt/gt0/rps_cur_freq_mhz",
                "/sys/class/drm/card%d/gt_cur_freq_mhz",
                "/sys/class/drm/card%d/device/tile0/gt0/freq0/cur_freq",
            };
            static const char *const max_fmts[] = {
                "/sys/class/drm/card%d/gt/gt0/rps_max_freq_mhz",
                "/sys/class/drm/card%d/gt_max_freq_mhz",
                "/sys/class/drm/card%d/device/tile0/gt0/freq0/max_freq",
            };
            for (size_t k = 0; k < sizeof(cur_fmts) / sizeof(cur_fmts[0]); k++) {
                char cp[256], mp[256];
                snprintf(cp, sizeof(cp), cur_fmts[k], card_num);
                if (read_int_file(cp, &iv) && iv >= 0) {
                    snprintf(g->freq_path, sizeof(g->freq_path), "%s", cp);
                    g->freq_mhz = iv;
                    g->has_freq = true;
                    snprintf(mp, sizeof(mp), max_fmts[k], card_num);
                    int mv = 0;
                    if (read_int_file(mp, &mv) && mv > 0) {
                        snprintf(g->freq_max_path, sizeof(g->freq_max_path),
                                 "%s", mp);
                        g->freq_max_mhz = mv;
                    }
                    break;
                }
            }

            static const char *const idle_fmts[] = {
                "/sys/class/drm/card%d/device/tile0/gt0/gtidle/idle_residency_ms",
                "/sys/class/drm/card%d/gt/gt0/rc6_residency_ms",
            };
            for (size_t k = 0; k < sizeof(idle_fmts) / sizeof(idle_fmts[0]); k++) {
                char ip[256];
                unsigned long long idle_ms = 0;
                snprintf(ip, sizeof(ip), idle_fmts[k], card_num);
                if (read_ull_file(ip, &idle_ms)) {
                    snprintf(g->idle_path, sizeof(g->idle_path), "%s", ip);
                    g->prev_idle_ms = idle_ms;
                    g->prev_idle_at_ms = now_ms;
                    break;
                }
            }
        }

        probe_gpu_hwmon(g);
    }
    closedir(dir);

    if (s->ngpus > 1)
        qsort(s->gpus, (size_t)s->ngpus, sizeof(s->gpus[0]), cmp_gpu_card);
    update_primary_gpu(s);
    sync_primary_gpu(s);
    /* Force hwmon re-probe on next temp read so GPU hwmon dirs stay excluded. */
    s->hwmon_probed = false;
}

static bool read_drm_gpu_cached(SysmonStore *s, long long now_ms,
                                bool want_gpu, bool want_vram, bool want_temp) {
    bool ok = true;
    for (int i = 0; i < s->ngpus; i++) {
        GpuCard *g = &s->gpus[i];
        if (want_gpu) {
            if (g->busy_path[0]) {
                int pct = 0;
                if (read_int_file(g->busy_path, &pct)) {
                    g->busy_pct = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
                    g->has_busy = true;
                } else {
                    g->has_busy = false;
                    ok = false;
                }
            } else if (g->idle_path[0]) {
                unsigned long long idle_ms = 0;
                if (read_ull_file(g->idle_path, &idle_ms)) {
                    if (g->prev_idle_at_ms > 0 && now_ms > g->prev_idle_at_ms &&
                        idle_ms >= g->prev_idle_ms) {
                        long long wall_dt = now_ms - g->prev_idle_at_ms;
                        unsigned long long idle_dt = idle_ms - g->prev_idle_ms;
                        long long busy_dt = wall_dt - (long long)idle_dt;
                        if (busy_dt < 0) busy_dt = 0;
                        int pct = (int)(busy_dt * 100 / wall_dt);
                        if (pct > 100) pct = 100;
                        g->busy_pct = pct;
                        g->has_busy = true;
                    }
                    g->prev_idle_ms = idle_ms;
                    g->prev_idle_at_ms = now_ms;
                } else {
                    g->has_busy = false;
                    ok = false;
                }
            }
            if (g->freq_path[0]) {
                int mhz = 0;
                if (read_int_file(g->freq_path, &mhz) && mhz >= 0) {
                    g->freq_mhz = mhz;
                    g->has_freq = true;
                } else {
                    g->has_freq = false;
                    ok = false;
                }
            }
        }
        if (want_vram && g->vram_used_path[0]) {
            unsigned long long used = 0;
            if (read_ull_file(g->vram_used_path, &used)) {
                g->vram_used = used;
                if (!g->vram_total && g->vram_total_path[0]) {
                    unsigned long long tot = 0;
                    if (read_ull_file(g->vram_total_path, &tot) && tot > 0)
                        g->vram_total = tot;
                    else
                        ok = false;
                }
                g->has_vram = g->vram_total > 0;
            } else {
                g->has_vram = false;
                ok = false;
            }
        }
        if (want_temp && g->temp_path[0]) {
            int milli = 0;
            if (read_int_file(g->temp_path, &milli)) {
                int c = milli / 1000;
                g->has_temp = (c > 0 && c < 150);
                if (g->has_temp) g->temp_c = c;
            } else {
                g->has_temp = false;
                ok = false;
            }
        }
    }
    sync_primary_gpu(s);
    return ok;
}

static void read_drm_gpu(SysmonStore *s, long long now_ms,
                         bool want_gpu, bool want_vram, bool want_temp) {
    if (!s->gpu_probed) {
        probe_drm_gpu(s, now_ms);
        return;
    }
    if (s->ngpus == 0) return;
    if (!read_drm_gpu_cached(s, now_ms, want_gpu, want_vram, want_temp)) {
        probe_drm_gpu(s, now_ms);
    }
}

/* ------------------------------------------------------------------ */
/* hwmon CPU & extra temperature sensors                              */
/* ------------------------------------------------------------------ */

static bool is_gpu_hwmon_name(const SysmonStore *s, const char *name) {
    for (int i = 0; i < s->ngpus; i++) {
        if (s->gpus[i].hwmon_name[0] &&
            strcmp(s->gpus[i].hwmon_name, name) == 0)
            return true;
    }
    return false;
}

static int cpu_hwmon_rank(const char *name) {
    if (!strcmp(name, "k10temp") || !strcmp(name, "coretemp") ||
        !strcmp(name, "zenpower"))
        return 3;
    if (!strcmp(name, "cpu_thermal") || !strcmp(name, "soc_thermal"))
        return 2;
    if (!strcmp(name, "acpitz"))
        return 1;
    return 0;
}

static int cpu_label_rank(const char *label) {
    if (!label[0]) return 1;
    if (strcasestr(label, "Package") || strcasestr(label, "Tctl") ||
        strcasestr(label, "Tdie"))
        return 3;
    if (strcasestr(label, "Core 0") || strcasestr(label, "CPU"))
        return 2;
    return 1;
}

static void probe_hwmon_temps(SysmonStore *s) {
    s->hwmon_probed = true;
    s->nsensors = 0;
    s->cpu_temp_path[0] = '\0';

    DIR *dir = opendir("/sys/class/hwmon");
    if (!dir) return;

    int best_rank = 0;
    int best_lrank = 0;
    int best_c = 0;

    /* Pass 1: select the primary CPU temperature sensor (skipping GPU hwmon). */
    struct dirent *de;
    while ((de = readdir(dir))) {
        if (de->d_name[0] == '.') continue;
        if (is_gpu_hwmon_name(s, de->d_name)) continue;

        char namep[384], name[64] = "";
        snprintf(namep, sizeof(namep), "/sys/class/hwmon/%.128s/name",
                 de->d_name);
        (void)read_line_trimmed(namep, name, sizeof(name));
        int rank = cpu_hwmon_rank(name);
        if (rank <= 0 || rank < best_rank) continue;

        for (int i = 1; i <= 8; i++) {
            char tp[384], lp[384], label[64] = "";
            snprintf(tp, sizeof(tp), "/sys/class/hwmon/%.128s/temp%d_input",
                     de->d_name, i);
            int milli = 0;
            if (!read_int_file(tp, &milli)) continue;
            int c = milli / 1000;
            if (c <= 0 || c >= 150) continue;

            snprintf(lp, sizeof(lp), "/sys/class/hwmon/%.128s/temp%d_label",
                     de->d_name, i);
            (void)read_line_trimmed(lp, label, sizeof(label));
            int lrank = cpu_label_rank(label);
            if (rank > best_rank || (rank == best_rank && lrank > best_lrank)) {
                best_rank = rank;
                best_lrank = lrank;
                best_c = c;
                snprintf(s->cpu_temp_path, sizeof(s->cpu_temp_path), "%s", tp);
            }
        }
    }
    if (s->cpu_temp_path[0]) {
        s->has_cpu_temp = true;
        s->cpu_temp_c = best_c;
    }

    /* Pass 2: collect non-duplicate extra sensors (excluding CPU & GPU temps). */
    rewinddir(dir);
    while ((de = readdir(dir)) && s->nsensors < SYSMON_MAX_TEMPS) {
        if (de->d_name[0] == '.') continue;
        if (is_gpu_hwmon_name(s, de->d_name)) continue;

        char namep[384], name[64] = "";
        snprintf(namep, sizeof(namep), "/sys/class/hwmon/%.128s/name",
                 de->d_name);
        (void)read_line_trimmed(namep, name, sizeof(name));

        for (int i = 1; i <= 4 && s->nsensors < SYSMON_MAX_TEMPS; i++) {
            char tp[384], lp[384], label[64] = "";
            snprintf(tp, sizeof(tp), "/sys/class/hwmon/%.128s/temp%d_input",
                     de->d_name, i);
            if (s->cpu_temp_path[0] && strcmp(tp, s->cpu_temp_path) == 0)
                continue;
            int milli = 0;
            if (!read_int_file(tp, &milli)) continue;
            int c = milli / 1000;
            if (c <= 0 || c >= 150) continue;

            snprintf(lp, sizeof(lp), "/sys/class/hwmon/%.128s/temp%d_label",
                     de->d_name, i);
            (void)read_line_trimmed(lp, label, sizeof(label));
            TempSensor *ts = &s->sensors[s->nsensors++];
            snprintf(ts->path, sizeof(ts->path), "%s", tp);
            if (name[0] && label[0] && strcasecmp(name, label) != 0)
                snprintf(ts->label, sizeof(ts->label), "%.20s %.24s", name, label);
            else
                snprintf(ts->label, sizeof(ts->label), "%s",
                         name[0] ? name : (label[0] ? label : "temp"));
        }
    }
    closedir(dir);
}

static bool read_hwmon_temps_cached(SysmonStore *s) {
    s->has_temp = false;
    s->temp_c = 0;
    s->has_cpu_temp = false;
    s->cpu_temp_c = 0;
    s->ntemps = 0;
    bool all_ok = true;

    if (s->cpu_temp_path[0]) {
        int milli = 0;
        if (read_int_file(s->cpu_temp_path, &milli)) {
            int c = milli / 1000;
            if (c > 0 && c < 150) {
                s->has_cpu_temp = true;
                s->cpu_temp_c = c;
                s->has_temp = true;
                s->temp_c = c;
            }
        } else {
            all_ok = false;
        }
    }

    for (int i = 0; i < s->ngpus; i++) {
        if (s->gpus[i].has_temp) {
            int c = s->gpus[i].temp_c;
            if (!s->has_temp || c > s->temp_c) s->temp_c = c;
            s->has_temp = true;
        }
    }

    for (int i = 0; i < s->nsensors; i++) {
        int milli = 0;
        if (!read_int_file(s->sensors[i].path, &milli)) {
            all_ok = false;
            continue;
        }
        int c = milli / 1000;
        if (c > 0 && c < 150) {
            if (!s->has_temp || c > s->temp_c) s->temp_c = c;
            s->has_temp = true;
            snprintf(s->temps[s->ntemps], sizeof(s->temps[0]),
                     "%s %d°C", s->sensors[i].label, c);
            s->ntemps++;
        }
    }
    return all_ok;
}

static void read_hwmon_temps(SysmonStore *s) {
    if (!s->hwmon_probed) probe_hwmon_temps(s);
    if (!read_hwmon_temps_cached(s)) {
        probe_hwmon_temps(s);
        (void)read_hwmon_temps_cached(s);
    }
}

static void sysmon_store_sample(long long now_ms, bool need_gpu, bool need_vram,
                                bool need_hwmon, bool need_freq, bool force) {
    SysmonStore *s = &g_sysmon;

    if (force || !s->sampled_once ||
        now_ms - s->last_sample_ms >= SYSMON_MIN_INTERVAL_MS) {
        read_cpu(s);
        read_mem(s);
        s->sampled_once = true;
        s->last_sample_ms = now_ms;
    }

    bool do_freq = need_freq && (force || !s->freq_sampled ||
                                 now_ms - s->last_freq_ms >= SYSMON_MIN_INTERVAL_MS);
    if (do_freq) {
        read_cpu_freq(s);
        s->freq_sampled = true;
        s->last_freq_ms = now_ms;
    }

    bool do_gpu = need_gpu && (force || !s->gpu_sampled ||
                               now_ms - s->last_gpu_ms >= SYSMON_MIN_INTERVAL_MS);
    bool do_vram = need_vram && (force || !s->vram_sampled ||
                                 now_ms - s->last_vram_ms >= SYSMON_MIN_INTERVAL_MS);
    bool do_hwmon = need_hwmon && (force || !s->hwmon_sampled ||
                                   now_ms - s->last_hwmon_ms >= SYSMON_MIN_INTERVAL_MS);

    if (do_gpu || do_vram || do_hwmon) {
        read_drm_gpu(s, now_ms, do_gpu, do_vram, do_hwmon);
        if (do_gpu) {
            s->gpu_sampled = true;
            s->last_gpu_ms = now_ms;
        }
        if (do_vram) {
            s->vram_sampled = true;
            s->last_vram_ms = now_ms;
        }
    }

    if (do_hwmon) {
        read_hwmon_temps(s);
        s->hwmon_sampled = true;
        s->last_hwmon_ms = now_ms;
    }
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
    if (d->tm_nproc >= d->tm_procs_cap) {
        int ncap = d->tm_procs_cap ? d->tm_procs_cap * 2 : 256;
        ProcSample *np = realloc(d->tm_procs, (size_t)ncap * sizeof(*np));
        if (!np) return false;
        d->tm_procs = np;
        d->tm_procs_cap = ncap;
    }
    d->tm_procs[d->tm_nproc++] = *ps;
    return true;
}

static bool tm_push_row(SysmonData *d, const ProcRow *row) {
    if (d->tm_nrow >= d->tm_rows_cap) {
        int ncap = d->tm_rows_cap ? d->tm_rows_cap * 2 : 128;
        ProcRow *nr = realloc(d->tm_rows, (size_t)ncap * sizeof(*nr));
        if (!nr) return false;
        d->tm_rows = nr;
        d->tm_rows_cap = ncap;
    }
    d->tm_rows[d->tm_nrow++] = *row;
    return true;
}

static bool tm_push_view_pid(SysmonData *d, pid_t pid) {
    if (d->tm_view_npids >= d->tm_view_pids_cap) {
        int ncap = d->tm_view_pids_cap ? d->tm_view_pids_cap * 2 : 256;
        pid_t *np = realloc(d->tm_view_pids, (size_t)ncap * sizeof(*np));
        if (!np) return false;
        d->tm_view_pids = np;
        d->tm_view_pids_cap = ncap;
    }
    d->tm_view_pids[d->tm_view_npids++] = pid;
    return true;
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
    if (!read_line_trimmed(cpath, comm_out, comm_cap)) {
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
    bool have_cpu = read_total_cpu_jiffies(&cpu_total);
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

        if (new_nticks >= new_cap) {
            int ncap = new_cap ? new_cap * 2 : 256;
            PidTick *nt = realloc(new_ticks, (size_t)ncap * sizeof(*nt));
            if (!nt) break;
            new_ticks = nt;
            new_cap = ncap;
        }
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
    build_str(d, &g_sysmon);
}

static long long sm_next_tick(long long now_ms) {
    long long next = g_sysmon.last_sample_ms + 1000;
    if (next <= now_ms) next = now_ms + 1000;
    return next;
}

static void sm_tick(Widget *w, long long now_ms) {
    SysmonData *d = w->data;
    char prev_str[sizeof(d->str)];
    memcpy(prev_str, d->str, sizeof(prev_str));
    sm_update(w, now_ms);
    w->next_tick = sm_next_tick(now_ms);
    if (strcmp(prev_str, d->str) != 0 ||
        (sm_dropdown_open(w) && d->active_tab == SM_TAB_OVERVIEW))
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
    int content_h = sm_overview_content_height(d, &g_sysmon);
    return content_h > view_h ? content_h - view_h : 0;
}

static void sm_dd_draw_overview(Widget *w, cairo_t *cr, int width, int height) {
    SysmonData *d = w->data;
    const SysmonStore *s = &g_sysmon;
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

    size_t pos = (size_t)snprintf(buf, sizeof(buf), "%d%%", s->cpu_pct);
    if (s->has_cpu_freq && pos < sizeof(buf)) {
        fmt_mhz(tmp, sizeof(tmp), s->cpu_freq_avg_mhz);
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "  %s", tmp);
    }
    if (s->has_cpu_temp && pos < sizeof(buf)) {
        snprintf(buf + pos, sizeof(buf) - pos, "  %d°C", s->cpu_temp_c);
    }
    draw_text_right(cr, layout, buf, inner_x + 60, cy, inner_w - 60,
                    DD_CARD_HEADER_H,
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
    if (s->ram_total_kb > 0) {
        snprintf(buf, sizeof(buf), "%.1f / %.1f GiB  %d%%",
                 s->ram_used_kb / 1048576.0, s->ram_total_kb / 1048576.0,
                 s->ram_pct);
    } else {
        snprintf(buf, sizeof(buf), "%d%%", s->ram_pct);
    }
    draw_text_right(cr, layout, buf, inner_x + 80, cy, inner_w - 80,
                    DD_CARD_HEADER_H, "@dd_text");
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
    const SysmonStore *s = &g_sysmon;

    *width = sm_dd_popup_width(d, s);
    int max_h = bar_dropdown_max_height(w->bar);
    if (d->active_tab == SM_TAB_TASKMGR) {
        *height = SM_TM_HEIGHT;
        if (*height > max_h) *height = max_h;
    } else {
        int h = SM_CONTENT_Y + sm_overview_content_height(d, s) + DD_PAD;
        if (h > max_h) h = max_h;
        *height = h;
    }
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
    if (width <= 0) width = sm_dd_popup_width(d, &g_sysmon);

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
            int idx = hit - SM_HOVER_KILL_BASE;
            if (idx < 0 || idx >= d->tm_nrow) return false;
            const ProcRow *row = &d->tm_rows[idx];
            if (tm_row_is_armed(d, row, now_ms)) {
                tm_signal_row(d, row, SIGTERM);
                tm_clear_confirm(d);
                tm_sample(d, now_ms);
            } else {
                d->confirm_until_ms = now_ms + SM_CONFIRM_MS;
                d->confirm_is_group = d->group_procs;
                if (d->group_procs) {
                    d->confirm_pid = 0;
                    snprintf(d->confirm_comm, sizeof(d->confirm_comm),
                             "%s", row->comm);
                } else if (row->count > 0 && row->pid_offset >= 0 &&
                           row->pid_offset < d->tm_view_npids) {
                    d->confirm_pid = d->tm_view_pids[row->pid_offset];
                    d->confirm_comm[0] = '\0';
                } else {
                    tm_clear_confirm(d);
                    return false;
                }
                bar_dropdown_set_next_tick(w->bar, now_ms + SM_TM_TICK_MS);
            }
            return true;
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
    if (d->active_tab != SM_TAB_TASKMGR || !d->search_focused) return false;

    if (key == KEY_ESC) {
        if (d->search_buf[0] != '\0') {
            d->search_buf[0] = '\0';
            d->tm_scroll_y = 0;
            tm_rebuild_view(d);
            return true;
        }
        return false;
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
    if (g_sysmon.refcount > 0 && --g_sysmon.refcount == 0)
        memset(&g_sysmon, 0, sizeof(g_sysmon));
}

Widget *sysmon_widget_create(Bar *bar, const Config *cfg) {
    Widget *w = calloc(1, sizeof(*w));
    SysmonData *d = calloc(1, sizeof(*d));
    if (!w || !d) { free(w); free(d); return NULL; }
    g_sysmon.refcount++;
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
