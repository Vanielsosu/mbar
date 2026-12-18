/* backend.h — compositor backend seam.
 *
 * mbar's core and UI talk to the compositor only through a CompositorBackend:
 * a small vtable that answers queries, dispatches commands, opens event watch
 * streams and parses the compositor's state payloads into IpcMonitor /
 * IpcClient records. MangoWM's IPC client (platform/mango_ipc.c) is the first
 * implementation; a future backend (e.g. ext-workspace-v1 or a
 * zlr-foreign-toplevel client) only has to fill in these hooks.
 *
 * The data model (IpcMonitor / IpcClient / IpcTag and their parse helpers)
 * lives in platform/mango_ipc.h and is shared by all backends: a backend maps
 * its protocol state onto these records. Lua modules can also feed custom
 * state through the scriptable StateBus (mbar.publish), see Lua-Widgets.md.
 */
#ifndef MBAR_PLATFORM_BACKEND_H
#define MBAR_PLATFORM_BACKEND_H

#include <stdbool.h>
#include <stddef.h>

#include "mango_ipc.h"

typedef struct CompositorBackend CompositorBackend;

typedef struct {
    const char *name;
    /* Open the backend connection (or an object ready to reconnect). May
     * return NULL when the compositor socket is unavailable. */
    void *(*open)(char *err, size_t errlen);
    void (*close)(void *ctx);
    bool (*query)(void *ctx, const char *cmd, char **out);
    bool (*dispatch)(void *ctx, const char *cmd);
    void *(*watch_open)(void *ctx, const char *stream);
    int (*watch_fd)(void *watch);
    bool (*watch_drain)(void *watch, void (*cb)(const char *json, void *ud),
                        void *ud);
    void (*watch_close)(void *watch);
    bool (*parse_monitors)(const char *json, IpcMonitor **out, int *count,
                           int *cap);
    bool (*parse_clients)(const char *json, IpcClient **out, int *count,
                          int *cap);
    bool (*parse_keyboardlayout)(const char *json, char *out, size_t outlen);
} CompositorBackendOps;

struct CompositorBackend {
    const CompositorBackendOps *ops;
    void *ctx;
};

/* Built-in MangoWM IPC backend (platform/mango_ipc.c). */
CompositorBackend *mango_backend_create(char *err, size_t errlen);
void compositor_backend_destroy(CompositorBackend *backend);

static inline const char *backend_name(const CompositorBackend *backend) {
    return backend && backend->ops && backend->ops->name
               ? backend->ops->name
               : "unknown";
}

static inline bool backend_query(const CompositorBackend *backend,
                                 const char *cmd, char **out) {
    return backend && backend->ops && backend->ops->query
               ? backend->ops->query(backend->ctx, cmd, out)
               : false;
}

static inline bool backend_dispatch(const CompositorBackend *backend,
                                    const char *cmd) {
    return backend && backend->ops && backend->ops->dispatch
               ? backend->ops->dispatch(backend->ctx, cmd)
               : false;
}

static inline void *backend_watch_open(const CompositorBackend *backend,
                                       const char *stream) {
    return backend && backend->ops && backend->ops->watch_open
               ? backend->ops->watch_open(backend->ctx, stream)
               : NULL;
}

static inline int backend_watch_fd(const CompositorBackend *backend,
                                   void *watch) {
    return backend && backend->ops && backend->ops->watch_fd
               ? backend->ops->watch_fd(watch)
               : -1;
}

static inline bool backend_watch_drain(const CompositorBackend *backend,
                                       void *watch,
                                       void (*cb)(const char *json, void *ud),
                                       void *ud) {
    return backend && backend->ops && backend->ops->watch_drain
               ? backend->ops->watch_drain(watch, cb, ud)
               : false;
}

static inline void backend_watch_close(const CompositorBackend *backend,
                                       void *watch) {
    if (backend && backend->ops && backend->ops->watch_close)
        backend->ops->watch_close(watch);
}

static inline bool backend_parse_monitors(const CompositorBackend *backend,
                                          const char *json, IpcMonitor **out,
                                          int *count, int *cap) {
    return backend && backend->ops && backend->ops->parse_monitors
               ? backend->ops->parse_monitors(json, out, count, cap)
               : false;
}

static inline bool backend_parse_clients(const CompositorBackend *backend,
                                         const char *json, IpcClient **out,
                                         int *count, int *cap) {
    return backend && backend->ops && backend->ops->parse_clients
               ? backend->ops->parse_clients(json, out, count, cap)
               : false;
}

static inline bool backend_parse_keyboardlayout(const CompositorBackend *backend,
                                                const char *json, char *out,
                                                size_t outlen) {
    return backend && backend->ops && backend->ops->parse_keyboardlayout
               ? backend->ops->parse_keyboardlayout(json, out, outlen)
               : false;
}

#endif /* MBAR_PLATFORM_BACKEND_H */
