/* log.c — optional file logging for mbar (see log.h). */

#include "log.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define LOG_MAX_SIZE (2 * 1024 * 1024) /* rotate above 2 MiB */
#define LOG_MSG_MAX 1024

static FILE *g_log;
static char g_path[512];

/* Rotate the log file to <path>.1 when it exceeds LOG_MAX_SIZE. Called
 * before every write and once at log_open(). */
static void rotate_if_needed(void) {
    if (!g_log || !g_path[0]) return;
    if (fseek(g_log, 0, SEEK_END) != 0) return;
    long pos = ftello(g_log);
    if (pos < 0 || pos < LOG_MAX_SIZE) return;

    char old[520];
    snprintf(old, sizeof(old), "%s.1", g_path);
    fclose(g_log);
    g_log = NULL;
    unlink(old);
    if (rename(g_path, old) != 0) {
        /* Rotation failed (e.g. read-only dir): keep appending to the
         * original file rather than losing the log. */
        g_log = fopen(g_path, "a");
        return;
    }
    g_log = fopen(g_path, "a");
}

void log_open(const char *path) {
    log_close();
    if (!path || !path[0]) return;
    snprintf(g_path, sizeof(g_path), "%s", path);
    g_log = fopen(g_path, "a");
    if (!g_log) {
        fprintf(stderr, "mbar: cannot open log file '%s': %s\n", path,
                strerror(errno));
        g_path[0] = '\0';
        return;
    }
    rotate_if_needed();
}

void log_close(void) {
    if (g_log) {
        fclose(g_log);
        g_log = NULL;
    }
    g_path[0] = '\0';
}

bool log_enabled(void) {
    return g_log != NULL;
}

static void log_write(const char *tag, const char *msg) {
    if (!g_log) return;
    rotate_if_needed();
    if (!g_log) return;

    char ts[32];
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);

    fprintf(g_log, "%s [%s] %s", ts, tag, msg);
    size_t len = strlen(msg);
    if (len == 0 || msg[len - 1] != '\n') fputc('\n', g_log);
    fflush(g_log); /* keep `tail -f` working */
}

void log_warn(const char *fmt, ...) {
    char msg[LOG_MSG_MAX];
    va_list ap;
    va_start(ap, fmt);
    /* Format first, then print the buffer: reusing the va_list for two
     * different consumers is fragile across libc/compiler combinations. */
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    fputs(msg, stderr);
    fflush(stderr);
    log_write("WARN", msg);
}

void log_info(const char *fmt, ...) {
    char msg[LOG_MSG_MAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    log_write("INFO", msg);
}

void log_mem(const char *source) {
    if (!g_log) return;

    long rss_kb = 0;
    long data_kb = 0;
    long page_kb = sysconf(_SC_PAGESIZE) / 1024;
    if (page_kb <= 0) page_kb = 4;

    FILE *f = fopen("/proc/self/statm", "r");
    if (f) {
        long size_pages = 0, res_pages = 0;
        if (fscanf(f, "%ld %ld", &size_pages, &res_pages) == 2)
            rss_kb = (long)((long long)res_pages * page_kb);
        fclose(f);
    }

    f = fopen("/proc/self/status", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            if (!strncmp(line, "VmData:", 7)) {
                data_kb = strtol(line + 7, NULL, 10);
                break;
            }
        }
        fclose(f);
    }

    char msg[256];
    snprintf(msg, sizeof(msg), "%s: rss=%ld kB data=%ld kB", source,
             rss_kb, data_kb);
    log_write("MEM", msg);
}
