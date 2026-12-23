/* capture.c — one-shot capture of a screen region for window previews.
 *
 * The compositor in use (MangoWM) advertises wlr-screencopy but its
 * implementation currently fails for shm buffers, while the newer
 * ext-image-copy-capture path works.  To keep this component simple and
 * robust across compositors, the capture is delegated to the `grim` utility
 * (the same code path the project already uses for screenshots).  If grim is
 * not installed, previews are simply unavailable and widgets fall back to the
 * window icon/title.
 */

#include "log.h"
#include "capture.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>


static int g_checked = -1;
static char g_grim[512];

static bool grim_path(void) {
    if (g_checked >= 0) return g_checked == 1;
    g_checked = 0;
    const char *env = getenv("PATH");
    if (env) {
        char copy[2048];
        snprintf(copy, sizeof(copy), "%s", env);
        char *save = NULL;
        for (char *tok = strtok_r(copy, ":", &save); tok;
             tok = strtok_r(NULL, ":", &save)) {
            snprintf(g_grim, sizeof(g_grim), "%s/grim", tok);
            if (access(g_grim, X_OK) == 0) {
                g_checked = 1;
                return true;
            }
        }
    }
    snprintf(g_grim, sizeof(g_grim), "/usr/bin/grim");
    if (access(g_grim, X_OK) == 0) {
        g_checked = 1;
        return true;
    }
    g_grim[0] = '\0';
    return false;
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

#define CAP_DBG(fmt, ...) \
    do { if (getenv("MBAR_DEBUG")) \
        log_warn("[capture] " fmt "\n", ##__VA_ARGS__); } while (0)

cairo_surface_t *capture_region(int32_t x, int32_t y, int32_t w, int32_t h,
                                int timeout_ms) {
    if (w <= 0 || h <= 0) return NULL;
    if (!grim_path()) {
        CAP_DBG("grim not found");
        return NULL;
    }
    if (timeout_ms <= 0) timeout_ms = 400;

    const char *run = getenv("XDG_RUNTIME_DIR");
    char path[1024];
    if (run && run[0])
        snprintf(path, sizeof(path), "%s/mbar-preview-XXXXXX.png", run);
    else
        snprintf(path, sizeof(path), "/tmp/mbar-preview-XXXXXX.png");
    int fd = mkstemps(path, 4);
    if (fd < 0) {
        snprintf(path, sizeof(path), "/tmp/mbar-preview-XXXXXX.png");
        fd = mkstemps(path, 4);
    }
    if (fd < 0) return NULL;
    close(fd);

    char geom[64];
    snprintf(geom, sizeof(geom), "%d,%d %dx%d", x, y, w, h);

    /* The panel sets SIGCHLD to SIG_IGN, so children are reaped automatically
     * and waitpid() would fail with ECHILD.  Do not flip the global SIGCHLD
     * disposition here (that would leak zombies of other children); instead
     * poll until grim disappears from the process table, then validate the
     * PNG it wrote. */
    pid_t pid = fork();
    if (pid < 0) {
        unlink(path);
        return NULL;
    }
    if (pid == 0) {
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        signal(SIGCHLD, SIG_DFL);
        execl(g_grim, "grim", "-g", geom, "-t", "png", path, (char *)NULL);
        _exit(127);
    }
    bool done = false;
    long long deadline = now_ms() + timeout_ms;
    while (!done) {
        if (kill(pid, 0) < 0 && errno == ESRCH) {
            done = true;
        } else if (now_ms() >= deadline) {
            kill(pid, SIGKILL);
            unlink(path);
            CAP_DBG("grim timed out after %d ms", timeout_ms);
            return NULL;
        } else {
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 5 * 1000000 };
            nanosleep(&ts, NULL);
        }
    }
    cairo_surface_t *png = cairo_image_surface_create_from_png(path);
    CAP_DBG("grim ok path=%s png_status=%d", path,
            cairo_surface_status(png));
    unlink(path);
    if (cairo_surface_status(png) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(png);
        return NULL;
    }
    /* Normalise to ARGB32 so callers can paint it directly. */
    int pw = cairo_image_surface_get_width(png);
    int ph = cairo_image_surface_get_height(png);
    if (pw <= 0 || ph <= 0) {
        cairo_surface_destroy(png);
        return NULL;
    }
    cairo_surface_t *out =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    if (cairo_surface_status(out) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(out);
        cairo_surface_destroy(png);
        return NULL;
    }
    cairo_t *cr = cairo_create(out);
    cairo_set_source_surface(cr, png, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(png);
    return out;
}

bool capture_available(void) { return grim_path(); }
