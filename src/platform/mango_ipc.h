#ifndef MP_IPC_H
#define MP_IPC_H

#include <stdbool.h>
#include <stddef.h>

/* MangoWM IPC client.
 *
 * Connects to the compositor's AF_UNIX socket (path from
 * MANGO_INSTANCE_SIGNATURE env var). Supports one-shot "get" commands and
 * persistent "watch" streams that push JSON lines on events.
 */

/* A tag entry from "get all-tags" / watch stream. */
typedef struct {
    int index;
    bool is_active;
    bool is_urgent;
    char layout[16];
    int client_count;
} IpcTag;

/* A monitor entry from "get all-monitors". */
typedef struct {
    char name[64];
    bool active;
    int x, y, width, height;
    int scale;
    int tag_num;
    int hide_clients;
    char layout_symbol[16];
    IpcTag tags[32];
    int tag_count;
    int active_tags[32];
    int active_tag_count;
} IpcMonitor;

/* A client entry from "get all-clients". */
typedef struct {
    int id;
    int pid;
    char title[256];
    char appid[128];
    char foreign_id[128];
    char monitor[64];
    int tags[32];
    int tag_count;
    int x, y, width, height; /* global layout coordinates (like IpcMonitor) */
    bool is_focused;
    bool is_visible;
    bool is_urgent;
    bool is_floating;
    bool is_fullscreen;
    bool is_minimized;
} IpcClient;

/* IPC connection state. */
typedef struct Ipc Ipc;

/* Create an IPC connection. Returns NULL on failure. */
Ipc *ipc_new(void);
void ipc_free(Ipc *ipc);

/* One-shot: send a command, read the full JSON response into *out (malloc'd).
 * Returns true on success. */
bool ipc_query(Ipc *ipc, const char *cmd, char **out);

/* Dispatch a function call (e.g. "view,2"). Returns true on success. */
bool ipc_dispatch(Ipc *ipc, const char *func_and_args);

/* Start watching a stream (e.g. "watch all-tags"). The callback is invoked
 * for each JSON message received. Blocks; kept for compatibility. */
bool ipc_watch(Ipc *ipc, const char *stream,
               void (*cb)(const char *json, void *userdata), void *userdata);

/* Non-blocking watch stream: create once, poll() ipc_watch_fd(), then call
 * ipc_watch_drain() which invokes cb for every complete JSON message that
 * arrived. Returns false when the stream hung up (caller may reconnect). */
typedef struct IpcWatch IpcWatch;
IpcWatch *ipc_watch_new(const char *stream);
int ipc_watch_fd(IpcWatch *w);
bool ipc_watch_drain(IpcWatch *w,
                     void (*cb)(const char *json, void *userdata),
                     void *userdata);
void ipc_watch_free(IpcWatch *w);

/* Path of the compositor IPC socket (env MANGO_INSTANCE_SIGNATURE, or the
 * newest $XDG_RUNTIME_DIR/mango-*.sock). */
const char *ipc_socket_path(void);

/* Parse helpers: extract monitors/clients/tags from JSON strings.
 * These use a minimal JSON walker (no external dep). The output array is
 * grown on demand (`*out` and `*cap` track the malloc'd array; `*count` is
 * the number of parsed entries). There is no fixed element cap; callers free
 * `*out` when done. */
bool ipc_parse_monitors(const char *json, IpcMonitor **out, int *count, int *cap);
bool ipc_parse_clients(const char *json, IpcClient **out, int *count, int *cap);
bool ipc_parse_tags(const char *json, IpcMonitor **out, int *count, int *cap);

/* Extract the string value of the top-level "layout" key from a
 * "get keyboardlayout" / "watch keyboardlayout" JSON object, e.g.
 * {"layout":"English (US)"}. Handles whitespace and JSON string escapes.
 * Returns false (and leaves out empty) for NULL/malformed input, a missing
 * key, a non-string value or an empty string. */
bool ipc_parse_keyboardlayout(const char *json, char *out, size_t outlen);

#endif /* MP_IPC_H */
