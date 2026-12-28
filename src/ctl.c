/* ctl.c — Unix domain socket control server and CLI client (see ctl.h). */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "ctl.h"
#include "log.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#define CTL_MAX_CLIENTS       8
#define CTL_LINE_CAP          4096
#define CTL_RESP_CAP          4096
#define CTL_OUT_CAP           (CTL_RESP_CAP + 8)
#define CTL_CLIENT_TIMEOUT_MS 2000
#define CTL_SEND_TIMEOUT_SEC  3
#define CTL_LISTEN_BACKLOG    8
#define CTL_SUN_PATH_CAP      (sizeof(((struct sockaddr_un *)0)->sun_path))

typedef struct {
    CtlServer *srv;
    int fd;
    int timer_id;
    char buf[CTL_LINE_CAP];
    size_t len;
    char out[CTL_OUT_CAP];
    size_t out_len;
    size_t out_off;
    bool writing;
} CtlClient;

struct CtlServer {
    Reactor *reactor;
    int listen_fd;
    char path[CTL_SUN_PATH_CAP];
    CtlCallbacks cb;
    void *ud;
    CtlClient clients[CTL_MAX_CLIENTS];
};

/* ---- helpers -------------------------------------------------------- */

static void set_resp(char *resp_out, size_t resp_cap, const char *fmt, ...)
{
    if (!resp_out || resp_cap == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(resp_out, resp_cap, fmt, ap);
    va_end(ap);
}

static void sanitize_display(const char *src, char *dst, size_t cap)
{
    if (cap == 0) return;
    size_t i = 0;
    for (; src[i] != '\0' && i + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.')
            dst[i] = (char)c;
        else
            dst[i] = '_';
    }
    dst[i] = '\0';
}

static bool fill_sun_addr(struct sockaddr_un *addr, const char *path)
{
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(addr->sun_path)) return false;
    memset(addr, 0, sizeof(*addr));
    addr->sun_family = AF_UNIX;
    memcpy(addr->sun_path, path, len + 1);
    return true;
}

static bool send_all_blocking(int fd, const char *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, MSG_NOSIGNAL);
        if (n > 0) {
            off += (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

/* ---- default socket path -------------------------------------------- */

bool ctl_default_socket_path(char *out, size_t cap)
{
    if (!out || cap == 0) return false;
    out[0] = '\0';

    const char *override = getenv("MBAR_CTL_SOCKET");
    if (override && override[0] != '\0') {
        size_t len = strlen(override);
        if (len >= cap || len >= CTL_SUN_PATH_CAP) return false;
        memcpy(out, override, len + 1);
        return true;
    }

    const char *disp = getenv("WAYLAND_DISPLAY");
    if (!disp || disp[0] == '\0') disp = "wayland-0";

    char san_disp[64];
    sanitize_display(disp, san_disp, sizeof(san_disp));
    if (san_disp[0] == '\0') snprintf(san_disp, sizeof(san_disp), "wayland-0");

    const char *xdg = getenv("XDG_RUNTIME_DIR");
    int n;
    if (xdg && xdg[0] != '\0') {
        size_t xlen = strlen(xdg);
        while (xlen > 1 && xdg[xlen - 1] == '/') xlen--;
        if (xlen == 1 && xdg[0] == '/') xlen = 0;
        n = snprintf(out, cap, "%.*s/mbar-%s.sock", (int)xlen, xdg, san_disp);
    } else {
        n = snprintf(out, cap, "/tmp/mbar-%lu-%s.sock",
                     (unsigned long)getuid(), san_disp);
    }

    if (n <= 0 || (size_t)n >= cap || (size_t)n >= CTL_SUN_PATH_CAP) {
        out[0] = '\0';
        return false;
    }
    return true;
}

/* ---- server client handling ----------------------------------------- */

static void on_client_event(void *ud, int fd, EventMask events);

static void client_close(CtlClient *c)
{
    if (!c || c->fd < 0) return;
    if (c->timer_id > 0) {
        reactor_cancel_timer(c->srv->reactor, c->timer_id);
        c->timer_id = 0;
    }
    reactor_del_fd(c->srv->reactor, c->fd);
    close(c->fd);
    c->fd = -1;
    c->len = 0;
    c->out_len = 0;
    c->out_off = 0;
    c->writing = false;
}

static void on_client_timeout(void *ud, int timer_id)
{
    (void)timer_id;
    CtlClient *c = ud;
    c->timer_id = 0;
    client_close(c);
}

static void client_flush_reply(CtlClient *c)
{
    while (c->out_off < c->out_len) {
        ssize_t n = send(c->fd, c->out + c->out_off,
                         c->out_len - c->out_off,
                         MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) {
            c->out_off += (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (!reactor_add_fd(c->srv->reactor, c->fd, EV_WRITE,
                                on_client_event, c)) {
                client_close(c);
            }
            return;
        } else {
            client_close(c);
            return;
        }
    }
    client_close(c);
}

static void client_start_reply(CtlClient *c, bool ok, const char *resp)
{
    const char *prefix = ok ? "ok" : "err";
    int n;
    if (resp && resp[0] != '\0')
        n = snprintf(c->out, sizeof(c->out), "%s %s\n", prefix, resp);
    else
        n = snprintf(c->out, sizeof(c->out), "%s\n", prefix);

    if (n < 0) {
        client_close(c);
        return;
    }

    size_t len = (size_t)n;
    if (len >= sizeof(c->out)) {
        len = sizeof(c->out) - 1;
        c->out[len - 1] = '\n';
        c->out[len] = '\0';
    }

    c->out_len = len;
    c->out_off = 0;
    c->writing = true;
    client_flush_reply(c);
}

static void client_process_buffer(CtlClient *c, bool eof)
{
    for (;;) {
        char *nl = memchr(c->buf, '\n', c->len);
        if (!nl && !eof) {
            if (c->len >= sizeof(c->buf) - 1) {
                client_start_reply(c, false, "command too long");
            }
            return;
        }
        if (!nl && c->len == 0) {
            client_close(c);
            return;
        }

        size_t raw_len = nl ? (size_t)(nl - c->buf) : c->len;
        size_t consumed = nl ? (raw_len + 1) : c->len;

        char line[CTL_LINE_CAP];
        if (raw_len >= sizeof(line)) raw_len = sizeof(line) - 1;
        memcpy(line, c->buf, raw_len);
        line[raw_len] = '\0';

        c->len -= consumed;
        if (c->len > 0)
            memmove(c->buf, c->buf + consumed, c->len);

        while (raw_len > 0 &&
               (line[raw_len - 1] == '\r' || line[raw_len - 1] == '\n')) {
            line[--raw_len] = '\0';
        }

        if (raw_len == 0) {
            if (c->len == 0 && eof) {
                client_close(c);
                return;
            }
            continue;
        }

        char resp[CTL_RESP_CAP];
        resp[0] = '\0';
        bool ok = c->srv->cb.on_command(c->srv->ud, line, resp, sizeof(resp));
        resp[sizeof(resp) - 1] = '\0';

        size_t rlen = strlen(resp);
        while (rlen > 0 &&
               (resp[rlen - 1] == '\r' || resp[rlen - 1] == '\n')) {
            resp[--rlen] = '\0';
        }

        client_start_reply(c, ok, resp);
        return;
    }
}

static void on_client_event(void *ud, int fd, EventMask events)
{
    CtlClient *c = ud;
    (void)fd;
    if (!c || c->fd < 0) return;

    if (c->writing) {
        if (events & EV_ERR) {
            client_close(c);
            return;
        }
        client_flush_reply(c);
        return;
    }

    if ((events & EV_ERR) && !(events & EV_READ)) {
        client_close(c);
        return;
    }

    bool eof = false;
    while (c->len < sizeof(c->buf) - 1) {
        ssize_t n = recv(c->fd, c->buf + c->len,
                         sizeof(c->buf) - 1 - c->len, MSG_DONTWAIT);
        if (n > 0) {
            c->len += (size_t)n;
            if (memchr(c->buf, '\n', c->len) != NULL) break;
        } else if (n == 0) {
            eof = true;
            break;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (events & EV_HUP) eof = true;
            break;
        } else {
            client_close(c);
            return;
        }
    }

    client_process_buffer(c, eof);
}

static CtlClient *find_free_client(CtlServer *srv)
{
    for (int i = 0; i < CTL_MAX_CLIENTS; i++) {
        if (srv->clients[i].fd < 0) return &srv->clients[i];
    }
    return NULL;
}

static void on_listen_event(void *ud, int fd, EventMask events)
{
    CtlServer *srv = ud;
    (void)fd;
    if (!srv || srv->listen_fd < 0) return;
    if ((events & EV_ERR) && !(events & EV_READ)) return;

    for (;;) {
        int cfd = accept4(srv->listen_fd, NULL, NULL,
                          SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            log_warn("mbar: ctl accept4 failed: %s\n", strerror(errno));
            break;
        }

        CtlClient *c = find_free_client(srv);
        if (!c) {
            static const char busy[] = "err server busy\n";
            (void)send(cfd, busy, sizeof(busy) - 1,
                       MSG_NOSIGNAL | MSG_DONTWAIT);
            close(cfd);
            continue;
        }

        c->srv = srv;
        c->fd = cfd;
        c->len = 0;
        c->out_len = 0;
        c->out_off = 0;
        c->writing = false;
        c->timer_id = reactor_add_timer(srv->reactor, CTL_CLIENT_TIMEOUT_MS,
                                        false, on_client_timeout, c);

        if (!reactor_add_fd(srv->reactor, cfd, EV_READ, on_client_event, c)) {
            if (c->timer_id > 0) {
                reactor_cancel_timer(srv->reactor, c->timer_id);
                c->timer_id = 0;
            }
            close(cfd);
            c->fd = -1;
        }
    }
}

/* ---- server lifecycle ----------------------------------------------- */

/* Return true if `path` is clear to bind (did not exist, or was a stale
 * socket that we unlinked). Return false if another live mbar instance owns
 * it or an unexpected filesystem error occurred. */
static bool prepare_socket_path(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0) {
        if (errno == ENOENT) return true;
        log_warn("mbar: cannot stat ctl socket '%s': %s\n",
                 path, strerror(errno));
        return false;
    }

    if (!S_ISSOCK(st.st_mode)) {
        log_warn("mbar: ctl path '%s' exists and is not a socket\n", path);
        return false;
    }

    int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (probe < 0) {
        log_warn("mbar: ctl probe socket failed: %s\n", strerror(errno));
        return false;
    }

    struct sockaddr_un addr;
    if (!fill_sun_addr(&addr, path)) {
        close(probe);
        return false;
    }

    int rc = connect(probe, (struct sockaddr *)&addr, sizeof(addr));
    int err = errno;
    close(probe);

    if (rc == 0 || err == EINPROGRESS || err == EAGAIN || err == EWOULDBLOCK) {
        log_warn("mbar: ctl socket '%s' already active (another mbar running?)\n",
                 path);
        return false;
    }

    if (err == ECONNREFUSED || err == ENOENT) {
        if (unlink(path) != 0 && errno != ENOENT) {
            log_warn("mbar: cannot remove stale ctl socket '%s': %s\n",
                     path, strerror(errno));
            return false;
        }
        return true;
    }

    log_warn("mbar: cannot probe ctl socket '%s': %s\n", path, strerror(err));
    return false;
}

CtlServer *ctl_server_create(Reactor *r, const char *socket_path,
                             const CtlCallbacks *cb, void *ud)
{
    if (!r || !cb || !cb->on_command) return NULL;

    char path[CTL_SUN_PATH_CAP];
    if (socket_path && socket_path[0] != '\0') {
        size_t len = strlen(socket_path);
        if (len >= sizeof(path)) {
            log_warn("mbar: ctl socket path too long: %s\n", socket_path);
            return NULL;
        }
        memcpy(path, socket_path, len + 1);
    } else if (!ctl_default_socket_path(path, sizeof(path))) {
        log_warn("mbar: cannot determine default ctl socket path\n");
        return NULL;
    }

    if (!prepare_socket_path(path)) return NULL;

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        log_warn("mbar: ctl socket() failed: %s\n", strerror(errno));
        return NULL;
    }

    struct sockaddr_un addr;
    if (!fill_sun_addr(&addr, path)) {
        close(fd);
        return NULL;
    }

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        log_warn("mbar: ctl bind('%s') failed: %s\n", path, strerror(errno));
        close(fd);
        return NULL;
    }

    if (chmod(path, 0600) < 0) {
        log_warn("mbar: ctl chmod('%s') failed: %s\n", path, strerror(errno));
        close(fd);
        unlink(path);
        return NULL;
    }

    if (listen(fd, CTL_LISTEN_BACKLOG) < 0) {
        log_warn("mbar: ctl listen('%s') failed: %s\n", path, strerror(errno));
        close(fd);
        unlink(path);
        return NULL;
    }

    CtlServer *srv = calloc(1, sizeof(*srv));
    if (!srv) {
        close(fd);
        unlink(path);
        return NULL;
    }

    srv->reactor = r;
    srv->listen_fd = fd;
    srv->cb = *cb;
    srv->ud = ud;
    memcpy(srv->path, path, strlen(path) + 1);
    for (int i = 0; i < CTL_MAX_CLIENTS; i++) {
        srv->clients[i].srv = srv;
        srv->clients[i].fd = -1;
        srv->clients[i].timer_id = 0;
    }

    if (!reactor_add_fd(r, fd, EV_READ, on_listen_event, srv)) {
        log_warn("mbar: ctl failed to register socket on reactor\n");
        close(fd);
        unlink(path);
        free(srv);
        return NULL;
    }

    return srv;
}

void ctl_server_destroy(CtlServer *srv)
{
    if (!srv) return;

    for (int i = 0; i < CTL_MAX_CLIENTS; i++) {
        client_close(&srv->clients[i]);
    }

    if (srv->listen_fd >= 0) {
        reactor_del_fd(srv->reactor, srv->listen_fd);
        close(srv->listen_fd);
        srv->listen_fd = -1;
    }

    if (srv->path[0] != '\0') {
        unlink(srv->path);
        srv->path[0] = '\0';
    }

    free(srv);
}

const char *ctl_server_path(const CtlServer *srv)
{
    return srv ? srv->path : NULL;
}

/* ---- CLI client ----------------------------------------------------- */

int ctl_send(const char *socket_path, const char *cmd_line,
             char *resp_out, size_t resp_cap)
{
    if (resp_out && resp_cap > 0) resp_out[0] = '\0';

    if (!cmd_line || cmd_line[0] == '\0') {
        set_resp(resp_out, resp_cap, "err empty command");
        return 1;
    }

    char path[CTL_SUN_PATH_CAP];
    if (socket_path && socket_path[0] != '\0') {
        size_t len = strlen(socket_path);
        if (len >= sizeof(path)) {
            set_resp(resp_out, resp_cap, "err socket path too long");
            return 1;
        }
        memcpy(path, socket_path, len + 1);
    } else if (!ctl_default_socket_path(path, sizeof(path))) {
        set_resp(resp_out, resp_cap, "err cannot determine socket path");
        return 1;
    }

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        set_resp(resp_out, resp_cap, "err socket: %s", strerror(errno));
        return 1;
    }

    struct timeval tv;
    tv.tv_sec = CTL_SEND_TIMEOUT_SEC;
    tv.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_un addr;
    if (!fill_sun_addr(&addr, path)) {
        close(fd);
        set_resp(resp_out, resp_cap, "err socket path too long");
        return 1;
    }

    while (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        if (errno == EINTR) continue;
        int err = errno;
        close(fd);
        set_resp(resp_out, resp_cap, "err connect '%s': %s",
                 path, strerror(err));
        return 1;
    }

    size_t cmd_len = strlen(cmd_line);
    bool sent = send_all_blocking(fd, cmd_line, cmd_len);
    if (sent && cmd_line[cmd_len - 1] != '\n')
        sent = send_all_blocking(fd, "\n", 1);
    if (!sent) {
        int err = errno;
        close(fd);
        set_resp(resp_out, resp_cap, "err send: %s", strerror(err));
        return 1;
    }

    char buf[CTL_OUT_CAP];
    size_t len = 0;
    while (len < sizeof(buf) - 1) {
        ssize_t n = recv(fd, buf + len, sizeof(buf) - 1 - len, 0);
        if (n > 0) {
            len += (size_t)n;
            char *nl = memchr(buf, '\n', len);
            if (nl) {
                len = (size_t)(nl - buf);
                break;
            }
        } else if (n == 0) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else {
            int err = errno;
            close(fd);
            set_resp(resp_out, resp_cap, "err recv: %s", strerror(err));
            return 1;
        }
    }
    close(fd);

    buf[len] = '\0';
    while (len > 0 && (buf[len - 1] == '\r' || buf[len - 1] == '\n'))
        buf[--len] = '\0';

    if (strncmp(buf, "ok", 2) == 0 && (buf[2] == '\0' || buf[2] == ' ')) {
        set_resp(resp_out, resp_cap, "%s", buf);
        return 0;
    }

    if (len == 0)
        set_resp(resp_out, resp_cap, "err empty response");
    else
        set_resp(resp_out, resp_cap, "%s", buf);
    return 1;
}
