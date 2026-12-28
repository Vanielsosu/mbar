/* sysmon_internal.h — shared hardware metrics store interface between
 * sysmon_store.c (process-wide /proc, DRM, and hwmon collector) and
 * sysmon_ui.c (bar widget, Hardware Overview & Task Manager drop-down). */
#ifndef WIDGETS_SYSMON_INTERNAL_H
#define WIDGETS_SYSMON_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>

#define MAX_CPU 256
#define MAX_GPUS 8
#define SYSMON_MAX_TEMPS 8
#define SYSMON_HIST_LEN 32
#define SYSMON_MIN_INTERVAL_MS 900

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

    /* Rolling 1-second history ring buffers for bar/overview sparklines. */
    double cpu_hist[SYSMON_HIST_LEN];
    double ram_hist[SYSMON_HIST_LEN];
    double gpu_hist[SYSMON_HIST_LEN];
    int hist_len;
    int hist_pos;
} SysmonStore;

/* Shared sysmon store lifecycle and sampling (implemented in sysmon_store.c). */
const SysmonStore *sysmon_store_get(void);
void sysmon_store_acquire(void);
void sysmon_store_release(void);
void sysmon_store_sample(long long now_ms, bool need_gpu, bool need_vram,
                         bool need_hwmon, bool need_freq, bool force);

/* Shared /proc helpers reused by the Task Manager scanner in sysmon_ui.c. */
bool sysmon_read_line_trimmed(const char *path, char *buf, size_t cap);
bool sysmon_read_total_cpu_jiffies(unsigned long long *out_total);

#endif /* WIDGETS_SYSMON_INTERNAL_H */
