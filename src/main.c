/* main.c — mbar command line; the panel itself lives in core/app.c. */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/app.h"
#include "config.h"
#include "ctl.h"
#include "icon.h"
#include "log.h"
#include "theme.h"
#include "version.h"

static void usage(FILE *out, const char *argv0) {
    fprintf(out, "usage: %s [-c config.toml] [-p] [--log file] [--ctl-socket path]\n", argv0);
    fprintf(out, "       %s [--ctl-socket path] --ctl <command> [args...]\n", argv0);
    fprintf(out, "  -c FILE            path to configuration (default: $XDG_CONFIG_HOME/mbar/config.toml)\n");
    fprintf(out, "  -p                 validate configuration and exit\n");
    fprintf(out, "  -v                 print version\n");
    fprintf(out, "  --log FILE         write warnings and memory reports to FILE\n");
    fprintf(out, "  --ctl-socket FILE  override control Unix socket path\n");
    fprintf(out, "  --ctl CMD [ARGS]   send control command (status, reload, reload-lua, bar, dnd, publish, quit)\n");
}

static const char *default_config(void) {
    static char path[512];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0])
        snprintf(path, sizeof(path), "%s/mbar/config.toml", xdg);
    else
        snprintf(path, sizeof(path), "%s/.config/mbar/config.toml",
                 getenv("HOME") ? getenv("HOME") : ".");
    return path;
}

int main(int argc, char **argv) {
    const char *config_path = NULL;
    const char *log_path = NULL;
    const char *ctl_socket = NULL;
    int ctl_idx = -1;
    bool check_only = false;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c")) {
            if (i + 1 >= argc) {
                log_warn("mbar: -c requires a config path\n");
                usage(stderr, argv[0]);
                return 2;
            }
            config_path = argv[++i];
        }
        else if (!strcmp(argv[i], "-p")) check_only = true;
        else if (!strcmp(argv[i], "--log") && i + 1 < argc) log_path = argv[++i];
        else if (!strncmp(argv[i], "--log=", 6)) log_path = argv[i] + 6;
        else if (!strcmp(argv[i], "--ctl-socket")) {
            if (i + 1 >= argc) {
                log_warn("mbar: --ctl-socket requires a socket path\n");
                usage(stderr, argv[0]);
                return 2;
            }
            ctl_socket = argv[++i];
        } else if (!strncmp(argv[i], "--ctl-socket=", 13)) {
            ctl_socket = argv[i] + 13;
        } else if (!strcmp(argv[i], "--ctl")) {
            if (i + 1 >= argc) {
                log_warn("mbar: --ctl requires a command\n");
                usage(stderr, argv[0]);
                return 2;
            }
            ctl_idx = i + 1;
            break;
        } else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--version")) {
            printf("mbar %s\n", MBAR_VERSION);
            return 0;
        } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(stdout, argv[0]);
            return 0;
        } else {
            log_warn("mbar: unknown argument '%s'\n", argv[i]);
            usage(stderr, argv[0]);
            return 2;
        }
    }

    if (ctl_idx > 0) {
        char cmd[3840];
        size_t pos = 0;
        cmd[0] = '\0';
        for (int i = ctl_idx; i < argc; i++) {
            int w = snprintf(cmd + pos, sizeof(cmd) - pos, "%s%s",
                             i > ctl_idx ? " " : "", argv[i]);
            if (w < 0 || (size_t)w >= sizeof(cmd) - pos) {
                fprintf(stderr, "err command too long\n");
                return 1;
            }
            pos += (size_t)w;
        }
        char resp[4096];
        resp[0] = '\0';
        int rc = ctl_send(ctl_socket, cmd, resp, sizeof(resp));
        if (resp[0])
            fprintf(rc == 0 ? stdout : stderr, "%s\n", resp);
        return rc;
    }

    if (!config_path) config_path = default_config();

    /* Open the log file early so config errors are logged too. */
    if (log_path) log_open(log_path);

    char err[512];
    ConfigArena ca;
    config_arena_init(&ca);
    if (!config_load(&ca, config_path, err, sizeof(err))) {
        log_warn("mbar: %s\n", err);
        config_arena_destroy(&ca);
        log_close();
        return 1;
    }
    icon_set_path(ca.cfg.icons_path);
    theme_load(ca.cfg.theme);
    if (check_only) {
        if (!config_validate(&ca.cfg, err, sizeof(err))) {
            log_warn("mbar: %s\n", err);
            config_arena_destroy(&ca);
            log_close();
            return 1;
        }
        printf("config ok: %s\n", config_path);
        config_arena_destroy(&ca);
        log_close();
        return 0;
    }

    /* app_run() takes ownership of the loaded ConfigArena. */
    int rc = app_run(&ca, config_path, ctl_socket);
    log_close();
    return rc;
}
