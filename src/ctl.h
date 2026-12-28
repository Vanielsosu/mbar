/* ctl.h — Unix domain socket control server and CLI client for `mbar --ctl`.
 *
 * The server listens on a per-session Unix stream socket and integrates with
 * the Reactor event loop without blocking the compositor. Each client
 * connection exchanges a single newline-delimited request/response line:
 *   request:  "<command>\n"
 *   response: "ok\n" | "ok <detail>\n" | "err <detail>\n"
 */
#ifndef MP_CTL_H
#define MP_CTL_H

#include "core/reactor.h"

#include <stdbool.h>
#include <stddef.h>

typedef struct CtlServer CtlServer;

typedef struct {
    /* Fill `out` with response line (without trailing newline) and return
     * true for "ok ...", false for "err ...". */
    bool (*on_command)(void *ud, const char *cmd, char *out, size_t out_cap);
} CtlCallbacks;

/* Resolve the default control socket path:
 *  1. $MBAR_CTL_SOCKET if non-empty
 *  2. $XDG_RUNTIME_DIR/mbar-<sanitized WAYLAND_DISPLAY>.sock
 *  3. /tmp/mbar-<uid>-<sanitized WAYLAND_DISPLAY>.sock (fallback)
 * Returns false if the path does not fit in `out` or `sockaddr_un.sun_path`. */
bool ctl_default_socket_path(char *out, size_t cap);

CtlServer *ctl_server_create(Reactor *r, const char *socket_path,
                             const CtlCallbacks *cb, void *ud);
void ctl_server_destroy(CtlServer *srv);
const char *ctl_server_path(const CtlServer *srv);

/* Connect to `socket_path` (or default if NULL/empty), send `cmd_line`, and
 * read the single-line response into `resp_out` (with trailing CR/LF stripped).
 * Returns 0 if the response begins with "ok" (followed by '\0' or ' '), or 1
 * on error / "err ..." response. */
int ctl_send(const char *socket_path, const char *cmd_line,
             char *resp_out, size_t resp_cap);

#endif /* MP_CTL_H */
