/* sysmon_store.c — process-wide hardware metrics collector (/proc/stat,
 * /proc/meminfo, cpufreq/cpuinfo, DRM GPU sysfs, hwmon).
 * Shared across all sysmon widget instances so multi-monitor bars sample each
 * source at most once per second. */

#include "sysmon_internal.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static SysmonStore g_sysmon;

const SysmonStore *sysmon_store_get(void) {
    return &g_sysmon;
}

void sysmon_store_acquire(void) {
    g_sysmon.refcount++;
}

void sysmon_store_release(void) {
    if (g_sysmon.refcount > 0 && --g_sysmon.refcount == 0)
        memset(&g_sysmon, 0, sizeof(g_sysmon));
}

/* ------------------------------------------------------------------ */
/* File helpers                                                       */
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

bool sysmon_read_line_trimmed(const char *path, char *buf, size_t cap) {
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

bool sysmon_read_total_cpu_jiffies(unsigned long long *out_total) {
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
            if (sysmon_read_line_trimmed(lp, label, sizeof(label)) &&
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
        (void)sysmon_read_line_trimmed(namep, name, sizeof(name));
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
            (void)sysmon_read_line_trimmed(lp, label, sizeof(label));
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
        (void)sysmon_read_line_trimmed(namep, name, sizeof(name));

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
            (void)sysmon_read_line_trimmed(lp, label, sizeof(label));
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

void sysmon_store_sample(long long now_ms, bool need_gpu, bool need_vram,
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

    if (s->sampled_once &&
        (s->hist_len == 0 || now_ms - s->last_sample_ms == 0)) {
        int idx = s->hist_pos;
        s->cpu_hist[idx] = (double)s->cpu_pct;
        s->ram_hist[idx] = (double)s->ram_pct;
        s->gpu_hist[idx] = s->has_gpu ? (double)s->gpu_pct : 0.0;
        s->hist_pos = (idx + 1) % SYSMON_HIST_LEN;
        if (s->hist_len < SYSMON_HIST_LEN) s->hist_len++;
    }
}

