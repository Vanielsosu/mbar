/* wayland.c — shared Wayland client layer (one wl_display for all surfaces). */

#include "log.h"
#include "wayland.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

#include "cursor-shape-v1-client-protocol.h"
#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#define MAX_OUTPUTS 8

typedef struct RetiredPool {
    int shm_fd;
    void *data;
    size_t size;
    struct wl_buffer *buffers[2];
    bool busy[2];
    int count;
    struct RetiredPool *next;
} RetiredPool;

struct WlSurface {
    Wl *wl;
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer;
    struct wl_output *output;
    char output_name[64];
    WlSurfaceCfg cfg;
    WlCallbacks cb;

    int32_t width, height;
    bool configured;
    int32_t exclusive;
    int32_t margin_x, margin_y;

    bool inside;
    bool has_enter;
    int32_t px, py;
    WlCursorShape cursor_shape;

    int shm_fd;
    size_t buffer_size;
    void *buffer_data;
    uint32_t buffer_w, buffer_h;
    struct wl_buffer *buffers[2];
    bool busy[2];
    int buffer_count;
    int next;
    bool single_buffer;
    RetiredPool *retired;

    struct wl_callback *frame_cb;
    struct zwp_idle_inhibitor_v1 *inhibitor;
    struct WlSurface *next_surface;
};

typedef struct WlDataOffer {
    Wl *wl;
    struct wl_data_offer *offer;
    bool has_uri_list;
    uint32_t source_actions;
    uint32_t dnd_action;
    struct WlDataOffer *next;
} WlDataOffer;

typedef struct WlToplevel {
    Wl *wl;
    struct ext_foreign_toplevel_handle_v1 *handle;
    char identifier[128];
    char app_id[128];
    char title[256];
    char pending_identifier[128];
    char pending_app_id[128];
    char pending_title[256];
    bool has_pending_identifier;
    bool has_pending_app_id;
    bool has_pending_title;
    bool ready;
    struct WlToplevel *next;
} WlToplevel;

struct Wl {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct wl_keyboard *keyboard;
    struct xkb_context *xkb_ctx;
    struct xkb_keymap *xkb_keymap;
    struct xkb_state *xkb_state;
    int32_t repeat_rate;
    int32_t repeat_delay;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct zwp_idle_inhibit_manager_v1 *idle_inhibit_mgr;
    struct wp_cursor_shape_manager_v1 *cursor_shape_mgr;
    uint32_t cursor_shape_mgr_name;
    struct wp_cursor_shape_device_v1 *cursor_shape_device;
    struct wl_cursor_theme *cursor_theme;
    struct wl_surface *cursor_surface;
    uint32_t last_pointer_serial;
    bool has_pointer_serial;
    WlCursorShape applied_cursor_shape;
    bool has_applied_cursor;
    uint32_t idle_inhibit_mgr_name;

    struct ext_foreign_toplevel_list_v1 *toplevel_list;
    uint32_t toplevel_list_name;
    struct ext_foreign_toplevel_image_capture_source_manager_v1 *toplevel_source_mgr;
    uint32_t toplevel_source_mgr_name;
    struct ext_output_image_capture_source_manager_v1 *output_source_mgr;
    uint32_t output_source_mgr_name;
    struct ext_image_copy_capture_manager_v1 *copy_capture_mgr;
    uint32_t copy_capture_mgr_name;
    WlToplevel *toplevels;

    WlOutputInfo outputs[MAX_OUTPUTS];
    uint32_t output_names[MAX_OUTPUTS];
    int32_t output_transforms[MAX_OUTPUTS];
    int noutputs;
    void (*outputs_cb)(void *ud);
    void *outputs_ud;

    struct wl_data_device_manager *data_device_mgr;
    uint32_t data_device_mgr_name;
    uint32_t data_device_mgr_version;
    struct wl_data_device *data_device;
    WlDataOffer *offers;
    WlDataOffer *dnd_offer;
    struct WlSurface *dnd_surface;
    uint32_t dnd_serial;
    bool dnd_active;

    struct WlSurface *surfaces;
    struct WlSurface *pointer_surface;
    struct WlSurface *keyboard_surface;
    bool debug;
};

/* ------------------------------------------------------------------ */
/* Output listener                                                     */
/* ------------------------------------------------------------------ */

static void out_geometry(void *data, struct wl_output *o, int32_t x, int32_t y,
                         int32_t pw, int32_t ph, int32_t subpixel,
                         const char *make, const char *model, int32_t transform) {
    (void)o; (void)pw; (void)ph; (void)subpixel; (void)make; (void)model;
    WlOutputInfo *oi = data;
    oi->x = x;
    oi->y = y;
    if (oi->owner) {
        ptrdiff_t idx = oi - oi->owner->outputs;
        if (idx >= 0 && idx < MAX_OUTPUTS)
            oi->owner->output_transforms[idx] = transform;
    }
}

static void out_mode(void *data, struct wl_output *o, uint32_t flags,
                     int32_t w, int32_t h, int32_t refresh) {
    (void)o; (void)refresh;
    WlOutputInfo *oi = data;
    if (flags & WL_OUTPUT_MODE_CURRENT) {
        oi->width = w;
        oi->height = h;
    }
}

static void out_done(void *data, struct wl_output *o) {
    (void)o;
    WlOutputInfo *oi = data;
    oi->done = true;
    if (oi->owner && oi->owner->outputs_cb)
        oi->owner->outputs_cb(oi->owner->outputs_ud);
}

static void out_scale(void *data, struct wl_output *o, int32_t factor) {
    (void)o;
    WlOutputInfo *oi = data;
    oi->scale = factor;
}

static void out_name(void *data, struct wl_output *o, const char *name) {
    (void)o;
    WlOutputInfo *oi = data;
    snprintf(oi->name, sizeof(oi->name), "%s", name ? name : "");
}

static void out_description(void *data, struct wl_output *o, const char *d) {
    (void)data; (void)o; (void)d;
}

static const struct wl_output_listener output_listener = {
    .geometry = out_geometry,
    .mode = out_mode,
    .done = out_done,
    .scale = out_scale,
    .name = out_name,
    .description = out_description,
};

/* ------------------------------------------------------------------ */
/* Foreign toplevel list                                               */
/* ------------------------------------------------------------------ */

static void toplevel_unlink_and_destroy(Wl *wl, WlToplevel *tl) {
    if (!wl || !tl) return;
    if (wl->toplevels == tl) {
        wl->toplevels = tl->next;
    } else {
        for (WlToplevel *p = wl->toplevels; p; p = p->next) {
            if (p->next == tl) {
                p->next = tl->next;
                break;
            }
        }
    }
    if (tl->handle) {
        ext_foreign_toplevel_handle_v1_destroy(tl->handle);
        tl->handle = NULL;
    }
    free(tl);
}

static void toplevel_clear_all(Wl *wl) {
    while (wl->toplevels)
        toplevel_unlink_and_destroy(wl, wl->toplevels);
}

static void tl_closed(void *data,
                      struct ext_foreign_toplevel_handle_v1 *handle) {
    (void)handle;
    WlToplevel *tl = data;
    if (!tl || !tl->wl) return;
    toplevel_unlink_and_destroy(tl->wl, tl);
}

static void tl_done(void *data,
                    struct ext_foreign_toplevel_handle_v1 *handle) {
    (void)handle;
    WlToplevel *tl = data;
    if (tl->has_pending_identifier) {
        snprintf(tl->identifier, sizeof(tl->identifier), "%s",
                 tl->pending_identifier);
        tl->has_pending_identifier = false;
    }
    if (tl->has_pending_app_id) {
        snprintf(tl->app_id, sizeof(tl->app_id), "%s", tl->pending_app_id);
        tl->has_pending_app_id = false;
    }
    if (tl->has_pending_title) {
        snprintf(tl->title, sizeof(tl->title), "%s", tl->pending_title);
        tl->has_pending_title = false;
    }
    tl->ready = true;
}

static void tl_title(void *data,
                     struct ext_foreign_toplevel_handle_v1 *handle,
                     const char *title) {
    (void)handle;
    WlToplevel *tl = data;
    snprintf(tl->pending_title, sizeof(tl->pending_title), "%s",
             title ? title : "");
    tl->has_pending_title = true;
}

static void tl_app_id(void *data,
                      struct ext_foreign_toplevel_handle_v1 *handle,
                      const char *app_id) {
    (void)handle;
    WlToplevel *tl = data;
    snprintf(tl->pending_app_id, sizeof(tl->pending_app_id), "%s",
             app_id ? app_id : "");
    tl->has_pending_app_id = true;
}

static void tl_identifier(void *data,
                          struct ext_foreign_toplevel_handle_v1 *handle,
                          const char *identifier) {
    (void)handle;
    WlToplevel *tl = data;
    snprintf(tl->pending_identifier, sizeof(tl->pending_identifier), "%s",
             identifier ? identifier : "");
    tl->has_pending_identifier = true;
}

static const struct ext_foreign_toplevel_handle_v1_listener toplevel_handle_listener = {
    .closed = tl_closed,
    .done = tl_done,
    .title = tl_title,
    .app_id = tl_app_id,
    .identifier = tl_identifier,
};

static void tl_list_toplevel(void *data,
                             struct ext_foreign_toplevel_list_v1 *list,
                             struct ext_foreign_toplevel_handle_v1 *handle) {
    (void)list;
    Wl *wl = data;
    WlToplevel *tl = calloc(1, sizeof(*tl));
    if (!tl) {
        ext_foreign_toplevel_handle_v1_destroy(handle);
        return;
    }
    tl->wl = wl;
    tl->handle = handle;
    tl->next = wl->toplevels;
    wl->toplevels = tl;
    ext_foreign_toplevel_handle_v1_add_listener(handle,
                                                &toplevel_handle_listener, tl);
}

static void tl_list_finished(void *data,
                             struct ext_foreign_toplevel_list_v1 *list) {
    Wl *wl = data;
    toplevel_clear_all(wl);
    if (wl->toplevel_list == list) {
        ext_foreign_toplevel_list_v1_destroy(wl->toplevel_list);
        wl->toplevel_list = NULL;
        wl->toplevel_list_name = 0;
    }
}

static const struct ext_foreign_toplevel_list_v1_listener toplevel_list_listener = {
    .toplevel = tl_list_toplevel,
    .finished = tl_list_finished,
};

/* ------------------------------------------------------------------ */
/* Registry                                                            */
/* ------------------------------------------------------------------ */

static WlSurface *surface_from_wl_surface(Wl *wl, struct wl_surface *ws) {
    for (WlSurface *s = wl->surfaces; s; s = s->next_surface)
        if (s->surface == ws) return s;
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Drag and drop (wl_data_device_manager)                              */
/* ------------------------------------------------------------------ */

static void data_offer_destroy(Wl *wl, WlDataOffer *o) {
    if (!wl || !o) return;
    if (wl->dnd_offer == o) {
        wl->dnd_offer = NULL;
        wl->dnd_surface = NULL;
    }
    if (wl->offers == o) {
        wl->offers = o->next;
    } else {
        for (WlDataOffer *p = wl->offers; p; p = p->next) {
            if (p->next == o) {
                p->next = o->next;
                break;
            }
        }
    }
    if (o->offer) {
        wl_data_offer_destroy(o->offer);
        o->offer = NULL;
    }
    free(o);
}

static void data_offers_clear_all(Wl *wl) {
    while (wl->offers)
        data_offer_destroy(wl, wl->offers);
}

static WlDataOffer *data_offer_find(Wl *wl, struct wl_data_offer *offer) {
    if (!wl || !offer) return NULL;
    for (WlDataOffer *o = wl->offers; o; o = o->next)
        if (o->offer == offer) return o;
    return NULL;
}

static void data_offer_offer(void *data, struct wl_data_offer *offer,
                             const char *mime_type) {
    (void)offer;
    WlDataOffer *o = data;
    if (mime_type && strcmp(mime_type, "text/uri-list") == 0)
        o->has_uri_list = true;
}

static void data_offer_source_actions(void *data, struct wl_data_offer *offer,
                                      uint32_t source_actions) {
    (void)offer;
    WlDataOffer *o = data;
    o->source_actions = source_actions;
}

static void data_offer_action(void *data, struct wl_data_offer *offer,
                              uint32_t dnd_action) {
    (void)offer;
    WlDataOffer *o = data;
    o->dnd_action = dnd_action;
}

static const struct wl_data_offer_listener data_offer_listener = {
    .offer = data_offer_offer,
    .source_actions = data_offer_source_actions,
    .action = data_offer_action,
};

static void data_device_data_offer(void *data, struct wl_data_device *dev,
                                   struct wl_data_offer *offer) {
    (void)dev;
    Wl *wl = data;
    if (!offer) return;
    WlDataOffer *o = calloc(1, sizeof(*o));
    if (!o) {
        wl_data_offer_destroy(offer);
        return;
    }
    o->wl = wl;
    o->offer = offer;
    o->next = wl->offers;
    wl->offers = o;
    wl_data_offer_add_listener(offer, &data_offer_listener, o);
}

static void data_device_enter(void *data, struct wl_data_device *dev,
                              uint32_t serial, struct wl_surface *surface,
                              wl_fixed_t x, wl_fixed_t y,
                              struct wl_data_offer *offer) {
    (void)dev; (void)x; (void)y;
    Wl *wl = data;
    if (wl->dnd_active && wl->dnd_surface) {
        WlSurface *prev = wl->dnd_surface;
        wl->dnd_active = false;
        wl->dnd_surface = NULL;
        if (prev->cb.drag_leave) prev->cb.drag_leave(prev, prev->cb.ud);
    }
    if (wl->dnd_offer)
        data_offer_destroy(wl, wl->dnd_offer);
    WlSurface *s = surface_from_wl_surface(wl, surface);
    WlDataOffer *o = data_offer_find(wl, offer);
    wl->dnd_surface = s;
    wl->dnd_offer = o;
    wl->dnd_serial = serial;
    wl->dnd_active = false;
    if (!o) return;

    bool accept = s && s->cb.drop_uris && o->has_uri_list;
    wl_data_offer_accept(o->offer, serial, accept ? "text/uri-list" : NULL);
    if (wl->data_device_mgr_version >= 3) {
        uint32_t actions = accept ? WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY
                                  : WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
        wl_data_offer_set_actions(o->offer, actions, actions);
    }
    if (accept) {
        wl->dnd_active = true;
        if (s->cb.drag_enter) s->cb.drag_enter(s, s->cb.ud);
    }
}

static void data_device_leave(void *data, struct wl_data_device *dev) {
    (void)dev;
    Wl *wl = data;
    WlSurface *s = wl->dnd_surface;
    bool was_active = wl->dnd_active;
    wl->dnd_active = false;
    if (wl->dnd_offer)
        data_offer_destroy(wl, wl->dnd_offer);
    wl->dnd_surface = NULL;
    if (was_active && s && s->cb.drag_leave)
        s->cb.drag_leave(s, s->cb.ud);
}

static void data_device_motion(void *data, struct wl_data_device *dev,
                               uint32_t time, wl_fixed_t x, wl_fixed_t y) {
    (void)dev; (void)time; (void)x; (void)y;
    Wl *wl = data;
    if (!wl->dnd_offer) return;
    bool accept = wl->dnd_surface && wl->dnd_surface->cb.drop_uris &&
                  wl->dnd_offer->has_uri_list;
    wl_data_offer_accept(wl->dnd_offer->offer, wl->dnd_serial,
                         accept ? "text/uri-list" : NULL);
}

static char *read_fd_with_timeout(int fd, int timeout_ms, size_t max_bytes) {
    char *buf = malloc(max_bytes + 1);
    if (!buf) return NULL;
    size_t len = 0;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);

    while (len < max_bytes) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long elapsed = (long)((now.tv_sec - start.tv_sec) * 1000 +
                              (now.tv_nsec - start.tv_nsec) / 1000000);
        int rem = timeout_ms - (int)elapsed;
        if (rem <= 0) break;

        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int r = poll(&pfd, 1, rem);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        if (pfd.revents & (POLLIN | POLLHUP)) {
            ssize_t n = read(fd, buf + len, max_bytes - len);
            if (n > 0) {
                len += (size_t)n;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        break;
    }
    buf[len] = '\0';
    return buf;
}

static void data_device_drop(void *data, struct wl_data_device *dev) {
    (void)dev;
    Wl *wl = data;
    WlSurface *s = wl->dnd_surface;
    WlDataOffer *o = wl->dnd_offer;
    bool was_active = wl->dnd_active;
    wl->dnd_surface = NULL;
    wl->dnd_offer = NULL;
    wl->dnd_active = false;

    if (!o) {
        if (was_active && s && s->cb.drag_leave)
            s->cb.drag_leave(s, s->cb.ud);
        return;
    }
    if (!s || !s->cb.drop_uris || !o->has_uri_list) {
        data_offer_destroy(wl, o);
        if (was_active && s && s->cb.drag_leave)
            s->cb.drag_leave(s, s->cb.ud);
        return;
    }

    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0) {
        data_offer_destroy(wl, o);
        return;
    }

    wl_data_offer_receive(o->offer, "text/uri-list", pfd[1]);
    close(pfd[1]);
    wl_display_flush(wl->display);

    char *uri_list = read_fd_with_timeout(pfd[0], 1000, 65536);
    close(pfd[0]);

    if (wl->data_device_mgr_version >= 3 &&
        (o->dnd_action == WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY ||
         o->dnd_action == WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE)) {
        wl_data_offer_finish(o->offer);
        wl_display_flush(wl->display);
    }
    data_offer_destroy(wl, o);

    if (was_active && s->cb.drag_leave)
        s->cb.drag_leave(s, s->cb.ud);
    if (uri_list && uri_list[0])
        s->cb.drop_uris(s, uri_list, s->cb.ud);
    free(uri_list);
}

static void data_device_selection(void *data, struct wl_data_device *dev,
                                  struct wl_data_offer *offer) {
    (void)dev;
    Wl *wl = data;
    if (!offer) return;
    WlDataOffer *o = data_offer_find(wl, offer);
    if (o)
        data_offer_destroy(wl, o);
    else
        wl_data_offer_destroy(offer);
}

static const struct wl_data_device_listener data_device_listener = {
    .data_offer = data_device_data_offer,
    .enter = data_device_enter,
    .leave = data_device_leave,
    .motion = data_device_motion,
    .drop = data_device_drop,
    .selection = data_device_selection,
};

static void ensure_data_device(Wl *wl) {
    if (!wl || wl->data_device || !wl->data_device_mgr || !wl->seat) return;
    wl->data_device = wl_data_device_manager_get_data_device(
        wl->data_device_mgr, wl->seat);
    if (wl->data_device)
        wl_data_device_add_listener(wl->data_device, &data_device_listener, wl);
}

static void shm_format(void *data, struct wl_shm *shm, uint32_t format) {
    (void)data; (void)shm; (void)format;
}

static const struct wl_shm_listener shm_listener = { .format = shm_format };

/* wl_seat.capabilities is a one-shot event sent right after bind. It must be
 * delivered into a listener that is already installed, otherwise it is
 * discarded and the panel never obtains a wl_pointer / wl_keyboard. */
static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps);
static void seat_name(void *data, struct wl_seat *seat, const char *name);
static const struct wl_seat_listener seat_listener = {
    .capabilities = seat_capabilities,
    .name = seat_name,
};

static void registry_global(void *data, struct wl_registry *reg, uint32_t name,
                            const char *iface, uint32_t version) {
    Wl *wl = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        wl->compositor = wl_registry_bind(reg, name, &wl_compositor_interface,
                                          version < 4 ? version : 4);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        wl->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
        wl_shm_add_listener(wl->shm, &shm_listener, NULL);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        wl->seat = wl_registry_bind(reg, name, &wl_seat_interface,
                                    version < 7 ? version : 7);
        wl_seat_add_listener(wl->seat, &seat_listener, wl);
        ensure_data_device(wl);
    } else if (strcmp(iface, wl_data_device_manager_interface.name) == 0 &&
               !wl->data_device_mgr) {
        uint32_t ver = version < 3 ? version : 3;
        wl->data_device_mgr_name = name;
        wl->data_device_mgr_version = ver;
        wl->data_device_mgr = wl_registry_bind(reg, name,
                                  &wl_data_device_manager_interface, ver);
        ensure_data_device(wl);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        wl->layer_shell = wl_registry_bind(reg, name,
                                  &zwlr_layer_shell_v1_interface,
                                  version < 4 ? version : 4);
    } else if (strcmp(iface, zwp_idle_inhibit_manager_v1_interface.name) == 0) {
        wl->idle_inhibit_mgr_name = name;
        wl->idle_inhibit_mgr = wl_registry_bind(reg, name,
                                  &zwp_idle_inhibit_manager_v1_interface,
                                  version < 1 ? version : 1);
    } else if (strcmp(iface, wp_cursor_shape_manager_v1_interface.name) == 0) {
        wl->cursor_shape_mgr_name = name;
        wl->cursor_shape_mgr = wl_registry_bind(reg, name,
                                  &wp_cursor_shape_manager_v1_interface,
                                  version < 1 ? version : 1);
    } else if (strcmp(iface, ext_foreign_toplevel_list_v1_interface.name) == 0 &&
               !wl->toplevel_list) {
        wl->toplevel_list_name = name;
        wl->toplevel_list = wl_registry_bind(reg, name,
                                  &ext_foreign_toplevel_list_v1_interface, 1);
        ext_foreign_toplevel_list_v1_add_listener(wl->toplevel_list,
                                                  &toplevel_list_listener, wl);
    } else if (strcmp(iface,
                      ext_foreign_toplevel_image_capture_source_manager_v1_interface.name) == 0 &&
               !wl->toplevel_source_mgr) {
        wl->toplevel_source_mgr_name = name;
        wl->toplevel_source_mgr = wl_registry_bind(reg, name,
            &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1);
    } else if (strcmp(iface,
                      ext_output_image_capture_source_manager_v1_interface.name) == 0 &&
               !wl->output_source_mgr) {
        wl->output_source_mgr_name = name;
        wl->output_source_mgr = wl_registry_bind(reg, name,
            &ext_output_image_capture_source_manager_v1_interface, 1);
    } else if (strcmp(iface, ext_image_copy_capture_manager_v1_interface.name) == 0 &&
               !wl->copy_capture_mgr) {
        wl->copy_capture_mgr_name = name;
        wl->copy_capture_mgr = wl_registry_bind(reg, name,
                                  &ext_image_copy_capture_manager_v1_interface, 1);
    } else if (strcmp(iface, wl_output_interface.name) == 0 && wl->noutputs < MAX_OUTPUTS) {
        int idx = wl->noutputs++;
        WlOutputInfo *oi = &wl->outputs[idx];
        memset(oi, 0, sizeof(*oi));
        oi->scale = 1;
        oi->owner = wl;
        wl->output_names[idx] = name;
        wl->output_transforms[idx] = WL_OUTPUT_TRANSFORM_NORMAL;
        oi->output = wl_registry_bind(reg, name, &wl_output_interface,
                                      version < 4 ? version : 4);
        wl_output_add_listener(oi->output, &output_listener, oi);
        if (wl->outputs_cb) wl->outputs_cb(wl->outputs_ud);
    }
}

static void registry_global_remove(void *data, struct wl_registry *reg,
                                   uint32_t name) {
    (void)reg;
    Wl *wl = data;
    if (wl->data_device_mgr && wl->data_device_mgr_name == name) {
        if (wl->dnd_active && wl->dnd_surface && wl->dnd_surface->cb.drag_leave)
            wl->dnd_surface->cb.drag_leave(wl->dnd_surface, wl->dnd_surface->cb.ud);
        wl->dnd_active = false;
        data_offers_clear_all(wl);
        if (wl->data_device) {
            if (wl->data_device_mgr_version >= 2)
                wl_data_device_release(wl->data_device);
            else
                wl_data_device_destroy(wl->data_device);
            wl->data_device = NULL;
        }
        wl_data_device_manager_destroy(wl->data_device_mgr);
        wl->data_device_mgr = NULL;
        wl->data_device_mgr_name = 0;
        wl->data_device_mgr_version = 0;
        return;
    }
    if (wl->cursor_shape_mgr && wl->cursor_shape_mgr_name == name) {
        if (wl->cursor_shape_device) {
            wp_cursor_shape_device_v1_destroy(wl->cursor_shape_device);
            wl->cursor_shape_device = NULL;
        }
        wp_cursor_shape_manager_v1_destroy(wl->cursor_shape_mgr);
        wl->cursor_shape_mgr = NULL;
        wl->cursor_shape_mgr_name = 0;
        wl->has_applied_cursor = false;
        return;
    }
    if (wl->idle_inhibit_mgr && wl->idle_inhibit_mgr_name == name) {
        zwp_idle_inhibit_manager_v1_destroy(wl->idle_inhibit_mgr);
        wl->idle_inhibit_mgr = NULL;
        wl->idle_inhibit_mgr_name = 0;
        return;
    }
    if (wl->toplevel_list && wl->toplevel_list_name == name) {
        toplevel_clear_all(wl);
        ext_foreign_toplevel_list_v1_destroy(wl->toplevel_list);
        wl->toplevel_list = NULL;
        wl->toplevel_list_name = 0;
        return;
    }
    if (wl->toplevel_source_mgr && wl->toplevel_source_mgr_name == name) {
        ext_foreign_toplevel_image_capture_source_manager_v1_destroy(
            wl->toplevel_source_mgr);
        wl->toplevel_source_mgr = NULL;
        wl->toplevel_source_mgr_name = 0;
        return;
    }
    if (wl->output_source_mgr && wl->output_source_mgr_name == name) {
        ext_output_image_capture_source_manager_v1_destroy(wl->output_source_mgr);
        wl->output_source_mgr = NULL;
        wl->output_source_mgr_name = 0;
        return;
    }
    if (wl->copy_capture_mgr && wl->copy_capture_mgr_name == name) {
        ext_image_copy_capture_manager_v1_destroy(wl->copy_capture_mgr);
        wl->copy_capture_mgr = NULL;
        wl->copy_capture_mgr_name = 0;
        return;
    }
    for (int i = 0; i < wl->noutputs; i++) {
        if (wl->output_names[i] != name) continue;
        struct wl_output *removed = wl->outputs[i].output;
        for (WlSurface *s = wl->surfaces; s; s = s->next_surface) {
            if (s->output == removed) s->output = NULL;
        }
        if (removed) wl_output_destroy(removed);
        for (int j = i + 1; j < wl->noutputs; j++) {
            wl->outputs[j - 1] = wl->outputs[j];
            wl->output_names[j - 1] = wl->output_names[j];
            wl->output_transforms[j - 1] = wl->output_transforms[j];
            if (wl->outputs[j - 1].output)
                wl_proxy_set_user_data((struct wl_proxy *)wl->outputs[j - 1].output,
                                       &wl->outputs[j - 1]);
        }
        wl->noutputs--;
        memset(&wl->outputs[wl->noutputs], 0, sizeof(wl->outputs[wl->noutputs]));
        wl->output_names[wl->noutputs] = 0;
        wl->output_transforms[wl->noutputs] = WL_OUTPUT_TRANSFORM_NORMAL;
        if (wl->outputs_cb) wl->outputs_cb(wl->outputs_ud);
        return;
    }
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

/* ------------------------------------------------------------------ */
/* Seat / pointer / keyboard                                           */
/* ------------------------------------------------------------------ */

static WlCursorShape normalize_cursor_shape(WlCursorShape shape) {
    if (shape < WL_CURSOR_DEFAULT || shape > WL_CURSOR_GRABBING)
        return WL_CURSOR_DEFAULT;
    return shape;
}

static enum wp_cursor_shape_device_v1_shape to_wp_cursor_shape(WlCursorShape shape) {
    switch (shape) {
    case WL_CURSOR_POINTER:
        return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER;
    case WL_CURSOR_GRAB:
        return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRAB;
    case WL_CURSOR_GRABBING:
        return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRABBING;
    case WL_CURSOR_DEFAULT:
    default:
        return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
    }
}

static struct wl_cursor *lookup_fallback_cursor(struct wl_cursor_theme *theme,
                                                WlCursorShape shape) {
    static const char *const default_names[] = { "left_ptr", "default", NULL };
    static const char *const pointer_names[] = { "pointer", "hand2", "hand1", "left_ptr", "default", NULL };
    static const char *const grab_names[] = { "grab", "openhand", "hand2", "left_ptr", "default", NULL };
    static const char *const grabbing_names[] = { "grabbing", "closedhand", "fleur", "left_ptr", "default", NULL };
    const char *const *names = default_names;
    switch (shape) {
    case WL_CURSOR_POINTER:  names = pointer_names;  break;
    case WL_CURSOR_GRAB:     names = grab_names;     break;
    case WL_CURSOR_GRABBING: names = grabbing_names; break;
    case WL_CURSOR_DEFAULT:
    default:                 names = default_names;  break;
    }
    for (int i = 0; names[i]; i++) {
        struct wl_cursor *cur = wl_cursor_theme_get_cursor(theme, names[i]);
        if (cur && cur->image_count > 0) return cur;
    }
    return NULL;
}

static void apply_cursor(Wl *wl, struct wl_pointer *p, uint32_t serial,
                         WlCursorShape shape) {
    if (!wl || !p) return;
    shape = normalize_cursor_shape(shape);
    if (wl->has_applied_cursor && wl->applied_cursor_shape == shape) return;

    if (wl->cursor_shape_mgr) {
        if (!wl->cursor_shape_device)
            wl->cursor_shape_device = wp_cursor_shape_manager_v1_get_pointer(
                wl->cursor_shape_mgr, p);
        if (wl->cursor_shape_device) {
            wp_cursor_shape_device_v1_set_shape(
                wl->cursor_shape_device, serial, to_wp_cursor_shape(shape));
            wl->applied_cursor_shape = shape;
            wl->has_applied_cursor = true;
            return;
        }
    }
    if (!wl->shm || !wl->compositor) return;
    if (!wl->cursor_theme) {
        const char *theme_name = getenv("XCURSOR_THEME");
        const char *size_env = getenv("XCURSOR_SIZE");
        int size = 24;
        if (size_env && *size_env) {
            char *end = NULL;
            long v = strtol(size_env, &end, 10);
            if (end != size_env && v >= 8 && v <= 128) size = (int)v;
        }
        wl->cursor_theme = wl_cursor_theme_load(
            (theme_name && *theme_name) ? theme_name : NULL, size, wl->shm);
        if (!wl->cursor_theme) return;
    }
    struct wl_cursor *cur = lookup_fallback_cursor(wl->cursor_theme, shape);
    if (!cur) return;
    struct wl_cursor_image *img = cur->images[0];
    struct wl_buffer *buf = wl_cursor_image_get_buffer(img);
    if (!buf) return;
    if (!wl->cursor_surface)
        wl->cursor_surface = wl_compositor_create_surface(wl->compositor);
    if (!wl->cursor_surface) return;
    wl_surface_attach(wl->cursor_surface, buf, 0, 0);
    wl_surface_damage_buffer(wl->cursor_surface, 0, 0,
                             (int32_t)img->width, (int32_t)img->height);
    wl_surface_commit(wl->cursor_surface);
    wl_pointer_set_cursor(p, serial, wl->cursor_surface,
                          (int32_t)img->hotspot_x, (int32_t)img->hotspot_y);
    wl->applied_cursor_shape = shape;
    wl->has_applied_cursor = true;
}

static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial,
                          struct wl_surface *ws, wl_fixed_t sx, wl_fixed_t sy) {
    Wl *wl = data;
    WlSurface *s = surface_from_wl_surface(wl, ws);
    wl->pointer_surface = s;
    wl->last_pointer_serial = serial;
    wl->has_pointer_serial = (s != NULL);
    wl->has_applied_cursor = false;
    if (!s) return;
    apply_cursor(wl, p, serial, s->cursor_shape);
    s->inside = true;
    s->px = wl_fixed_to_int(sx);
    s->py = wl_fixed_to_int(sy);
    if (s->cb.enter) s->cb.enter(s, s->cb.ud);
    if (surface_from_wl_surface(wl, ws) != s) return;
    if (s->cb.motion) s->cb.motion(s, s->px, s->py, s->cb.ud);
}

static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial,
                          struct wl_surface *ws) {
    (void)p; (void)serial;
    Wl *wl = data;
    WlSurface *s = surface_from_wl_surface(wl, ws);
    if (s) {
        s->inside = false;
        if (s->cb.leave) s->cb.leave(s, s->cb.ud);
    }
    if (wl->pointer_surface == s) {
        wl->pointer_surface = NULL;
        wl->has_pointer_serial = false;
        wl->has_applied_cursor = false;
    }
}

static void pointer_motion(void *data, struct wl_pointer *p, uint32_t time,
                           wl_fixed_t sx, wl_fixed_t sy) {
    (void)p; (void)time;
    Wl *wl = data;
    WlSurface *s = wl->pointer_surface;
    if (!s) return;
    s->px = wl_fixed_to_int(sx);
    s->py = wl_fixed_to_int(sy);
    if (s->cb.motion) s->cb.motion(s, s->px, s->py, s->cb.ud);
}

static void pointer_button(void *data, struct wl_pointer *p, uint32_t serial,
                           uint32_t time, uint32_t button, uint32_t state) {
    (void)p; (void)serial; (void)time;
    Wl *wl = data;
    WlSurface *s = wl->pointer_surface;
    if (s && s->cb.button)
        s->cb.button(s, button, state, s->px, s->py, s->cb.ud);
}

static void pointer_axis(void *data, struct wl_pointer *p, uint32_t time,
                         uint32_t axis, wl_fixed_t value) {
    (void)p; (void)time;
    Wl *wl = data;
    WlSurface *s = wl->pointer_surface;
    if (s && s->cb.axis)
        s->cb.axis(s, (int32_t)axis, wl_fixed_to_int(value), s->cb.ud);
}

static void pointer_frame(void *data, struct wl_pointer *p) {
    (void)data; (void)p;
}

static void pointer_axis_source(void *data, struct wl_pointer *p, uint32_t src) {
    (void)data; (void)p; (void)src;
}

static void pointer_axis_stop(void *data, struct wl_pointer *p, uint32_t t,
                              uint32_t axis) {
    (void)data; (void)p; (void)t; (void)axis;
}

static void pointer_axis_discrete(void *data, struct wl_pointer *p,
                                  uint32_t axis, int32_t discrete) {
    (void)data; (void)p; (void)axis; (void)discrete;
}

static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
    .axis = pointer_axis,
    .frame = pointer_frame,
    .axis_source = pointer_axis_source,
    .axis_stop = pointer_axis_stop,
    .axis_discrete = pointer_axis_discrete,
};

static void keyboard_keymap(void *data, struct wl_keyboard *k, uint32_t fmt,
                            int32_t fd, uint32_t size) {
    (void)k;
    Wl *wl = data;
    if (fd < 0) return;
    if (wl->xkb_state) {
        xkb_state_unref(wl->xkb_state);
        wl->xkb_state = NULL;
    }
    if (wl->xkb_keymap) {
        xkb_keymap_unref(wl->xkb_keymap);
        wl->xkb_keymap = NULL;
    }
    if (fmt != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || size == 0 || !wl->xkb_ctx) {
        close(fd);
        return;
    }
    void *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map == MAP_FAILED) {
        close(fd);
        return;
    }
    wl->xkb_keymap = xkb_keymap_new_from_string(
        wl->xkb_ctx, (const char *)map, XKB_KEYMAP_FORMAT_TEXT_V1,
        XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    close(fd);
    if (wl->xkb_keymap)
        wl->xkb_state = xkb_state_new(wl->xkb_keymap);
}

static void keyboard_enter(void *data, struct wl_keyboard *k, uint32_t serial,
                           struct wl_surface *ws, struct wl_array *keys) {
    (void)k; (void)serial; (void)keys;
    Wl *wl = data;
    wl->keyboard_surface = surface_from_wl_surface(wl, ws);
}

static void keyboard_leave(void *data, struct wl_keyboard *k, uint32_t serial,
                           struct wl_surface *ws) {
    (void)k; (void)serial;
    Wl *wl = data;
    WlSurface *s = surface_from_wl_surface(wl, ws);
    if (s && s->cb.key_leave) s->cb.key_leave(s, s->cb.ud);
    if (wl->keyboard_surface == s) wl->keyboard_surface = NULL;
}

static uint32_t current_xkb_mods(struct xkb_state *st) {
    if (!st) return 0;
    uint32_t mods = 0;
    if (xkb_state_mod_name_is_active(st, XKB_MOD_NAME_SHIFT,
                                     XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= WL_MOD_SHIFT;
    if (xkb_state_mod_name_is_active(st, XKB_MOD_NAME_CTRL,
                                     XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= WL_MOD_CTRL;
    if (xkb_state_mod_name_is_active(st, XKB_MOD_NAME_ALT,
                                     XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= WL_MOD_ALT;
    if (xkb_state_mod_name_is_active(st, XKB_MOD_NAME_LOGO,
                                     XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= WL_MOD_SUPER;
    return mods;
}

static void keyboard_key(void *data, struct wl_keyboard *k, uint32_t serial,
                         uint32_t time, uint32_t key, uint32_t state) {
    (void)k; (void)serial; (void)time;
    Wl *wl = data;
    WlSurface *s = wl->keyboard_surface;
    if (!s) return;
    if (s->cb.key_utf8) {
        char utf8[32] = "";
        uint32_t sym = 0;
        uint32_t mods = 0;
        if (wl->xkb_state) {
            xkb_keycode_t kc = key + 8;
            sym = (uint32_t)xkb_state_key_get_one_sym(wl->xkb_state, kc);
            mods = current_xkb_mods(wl->xkb_state);
            if (state == WL_KEYBOARD_KEY_STATE_PRESSED) {
                int n = xkb_state_key_get_utf8(wl->xkb_state, kc, utf8,
                                               sizeof(utf8));
                if (n <= 0 || ((unsigned char)utf8[0] < 0x20 || utf8[0] == 0x7f))
                    utf8[0] = '\0';
            }
        }
        s->cb.key_utf8(s, key, state, utf8, sym, mods, s->cb.ud);
        return;
    }
    if (s->cb.key) s->cb.key(s, key, state, s->cb.ud);
}

static void keyboard_modifiers(void *data, struct wl_keyboard *k,
                               uint32_t serial, uint32_t dep, uint32_t lat,
                               uint32_t lock, uint32_t group) {
    (void)k; (void)serial;
    Wl *wl = data;
    if (wl->xkb_state)
        xkb_state_update_mask(wl->xkb_state, dep, lat, lock, 0, 0, group);
}

static void keyboard_repeat_info(void *data, struct wl_keyboard *k,
                                 int32_t rate, int32_t delay) {
    (void)k;
    Wl *wl = data;
    wl->repeat_rate = rate;
    wl->repeat_delay = delay;
}

static const struct wl_keyboard_listener keyboard_listener = {
    .keymap = keyboard_keymap,
    .enter = keyboard_enter,
    .leave = keyboard_leave,
    .key = keyboard_key,
    .modifiers = keyboard_modifiers,
    .repeat_info = keyboard_repeat_info,
};

static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps) {
    Wl *wl = data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !wl->pointer) {
        wl->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(wl->pointer, &pointer_listener, wl);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && wl->pointer) {
        if (wl->cursor_shape_device) {
            wp_cursor_shape_device_v1_destroy(wl->cursor_shape_device);
            wl->cursor_shape_device = NULL;
        }
        wl_pointer_destroy(wl->pointer);
        wl->pointer = NULL;
        wl->pointer_surface = NULL;
        wl->has_pointer_serial = false;
        wl->has_applied_cursor = false;
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !wl->keyboard) {
        wl->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(wl->keyboard, &keyboard_listener, wl);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && wl->keyboard) {
        wl_keyboard_destroy(wl->keyboard);
        wl->keyboard = NULL;
        wl->keyboard_surface = NULL;
    }
}

static void seat_name(void *data, struct wl_seat *seat, const char *name) {
    (void)data; (void)seat; (void)name;
}

/* ------------------------------------------------------------------ */
/* Layer surface                                                       */
/* ------------------------------------------------------------------ */

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                            uint32_t serial, uint32_t width, uint32_t height) {
    WlSurface *s = data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    bool same = s->configured &&
                s->width == (int32_t)width && s->height == (int32_t)height;
    if (s->wl->debug)
        log_warn("wl: configure %s %dx%d%s\n", s->cfg.ns, width, height,
                same ? " (unchanged)" : "");
    s->width = (int32_t)width;
    s->height = (int32_t)height;
    s->configured = true;
    /* Compositors may re-send a configure for every commit; recreating the
     * cairo surface and redrawing on an unchanged size would feed an endless
     * configure/commit loop (high CPU, sluggish redraws). */
    if (same) {
        return;
    }
    if (s->cb.configure) s->cb.configure(s, s->width, s->height, s->cb.ud);
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)ls;
    WlSurface *s = data;
    if (s->wl->debug)
        log_warn("wl: layer surface closed: %s\n", s->cfg.ns);
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure,
    .closed = layer_closed,
};

static void surf_enter(void *data, struct wl_surface *surface,
                       struct wl_output *output) {
    (void)surface; (void)output;
    WlSurface *s = data;
    s->has_enter = true;
}
static void surf_leave(void *data, struct wl_surface *surface,
                       struct wl_output *output) {
    (void)surface; (void)output;
    WlSurface *s = data;
    s->has_enter = false;
}
static void surf_pref_scale(void *data, struct wl_surface *surface, int32_t scale) {
    (void)data; (void)surface; (void)scale;
}
static void surf_pref_transform(void *data, struct wl_surface *surface,
                                uint32_t transform) {
    (void)data; (void)surface; (void)transform;
}
static const struct wl_surface_listener surface_listener = {
    .enter = surf_enter,
    .leave = surf_leave,
    .preferred_buffer_scale = surf_pref_scale,
    .preferred_buffer_transform = surf_pref_transform,
};

/* ------------------------------------------------------------------ */
/* Init / destroy                                                      */
/* ------------------------------------------------------------------ */

/* Client-side libwayland log handler: protocol errors from the compositor are
 * otherwise dropped silently (the default handler is only installed when the
 * library is built with debug logging), which turned every protocol error into
 * an unexplained "compositor connection lost". */
static void wl_log_to_stderr(const char *fmt, va_list args) {
    char msg[512];
    vsnprintf(msg, sizeof(msg), fmt, args);
    log_warn("wl-client: %s", msg);
}

void wayland_log_error(Wl *wl) {
    if (!wl || !wl->display) return;
    int e = wl_display_get_error(wl->display);
    int fd = wl_display_get_fd(wl->display);
    errno = 0;
    int fd_state = fcntl(fd, F_GETFD);
    int fd_err = errno;
    log_warn(
            "mbar: wayland display: errno=%d (%s) fd=%d open=%d fderrno=%d (%s)\n",
            e, e ? strerror(e) : "none", fd, fd_state >= 0, fd_err,
            fd_err ? strerror(fd_err) : "none");
    const struct wl_interface *iface = NULL;
    uint32_t id = 0;
    uint32_t code = wl_display_get_protocol_error(wl->display, &iface, &id);
    if (code) {
        log_warn("mbar: wayland protocol error: %s@%u code=%u\n",
                iface ? iface->name : "(unknown)", id, code);
    }
}

/* Print the failing syscall and its errno before the connection is torn down:
 * EPIPE/ECONNRESET means the compositor closed our socket, EBADF means mbar
 * closed the display fd itself. */
static void report_io_error(Wl *wl, const char *where, int err) {
    log_warn("mbar: wayland %s failed: errno=%d (%s)\n", where, err,
            strerror(err));
    wayland_log_error(wl);
}

Wl *wayland_init(char *err, unsigned errlen) {
    Wl *wl = calloc(1, sizeof(*wl));
    if (!wl) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    wl->debug = getenv("MBAR_DEBUG") != NULL;
    wl->xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    wl->repeat_rate = 25;
    wl->repeat_delay = 500;

    wl_log_set_handler_client(wl_log_to_stderr);
    wl->display = wl_display_connect(NULL);
    if (!wl->display) {
        snprintf(err, errlen, "cannot connect to Wayland display");
        free(wl);
        return NULL;
    }
    wl->registry = wl_display_get_registry(wl->display);
    wl_registry_add_listener(wl->registry, &registry_listener, wl);

    /* Two roundtrips: the first binds globals, the second collects
     * wl_output names/modes. */
    wl_display_roundtrip(wl->display);
    wl_display_roundtrip(wl->display);

    if (!wl->compositor || !wl->shm || !wl->layer_shell) {
        snprintf(err, errlen, "missing Wayland globals (compositor/shm/layer-shell)");
        wayland_destroy(wl);
        return NULL;
    }
    return wl;
}

void wayland_destroy(Wl *wl) {
    if (!wl) return;
    while (wl->surfaces) wayland_surface_destroy(wl->surfaces);
    toplevel_clear_all(wl);
    if (wl->toplevel_list) ext_foreign_toplevel_list_v1_destroy(wl->toplevel_list);
    if (wl->toplevel_source_mgr)
        ext_foreign_toplevel_image_capture_source_manager_v1_destroy(wl->toplevel_source_mgr);
    if (wl->output_source_mgr)
        ext_output_image_capture_source_manager_v1_destroy(wl->output_source_mgr);
    if (wl->copy_capture_mgr)
        ext_image_copy_capture_manager_v1_destroy(wl->copy_capture_mgr);
    if (wl->cursor_shape_device) wp_cursor_shape_device_v1_destroy(wl->cursor_shape_device);
    if (wl->cursor_shape_mgr) wp_cursor_shape_manager_v1_destroy(wl->cursor_shape_mgr);
    if (wl->cursor_surface) wl_surface_destroy(wl->cursor_surface);
    if (wl->cursor_theme) wl_cursor_theme_destroy(wl->cursor_theme);
    if (wl->keyboard) wl_keyboard_destroy(wl->keyboard);
    if (wl->xkb_state) xkb_state_unref(wl->xkb_state);
    if (wl->xkb_keymap) xkb_keymap_unref(wl->xkb_keymap);
    if (wl->xkb_ctx) xkb_context_unref(wl->xkb_ctx);
    data_offers_clear_all(wl);
    if (wl->data_device) {
        if (wl->data_device_mgr_version >= 2)
            wl_data_device_release(wl->data_device);
        else
            wl_data_device_destroy(wl->data_device);
    }
    if (wl->data_device_mgr)
        wl_data_device_manager_destroy(wl->data_device_mgr);
    if (wl->pointer) wl_pointer_destroy(wl->pointer);
    if (wl->seat) wl_seat_destroy(wl->seat);
    if (wl->shm) wl_shm_destroy(wl->shm);
    if (wl->compositor) wl_compositor_destroy(wl->compositor);
    if (wl->layer_shell) zwlr_layer_shell_v1_destroy(wl->layer_shell);
    if (wl->idle_inhibit_mgr) zwp_idle_inhibit_manager_v1_destroy(wl->idle_inhibit_mgr);
    if (wl->registry) wl_registry_destroy(wl->registry);
    for (int i = 0; i < wl->noutputs; i++)
        if (wl->outputs[i].output) wl_output_destroy(wl->outputs[i].output);
    if (wl->display) wl_display_disconnect(wl->display);
    free(wl);
}

int wayland_fd(Wl *wl) { return wl ? wl_display_get_fd(wl->display) : -1; }

/* Non-blocking event drain for code that is not in the main poll loop
 * (setup, callbacks). The main loop uses the prepare/read/cancel trio so a
 * blocking poll() can never race the Wayland reader. */
bool wayland_dispatch(Wl *wl) {
    if (!wl) return false;
    while (wl_display_prepare_read(wl->display) != 0) {
        if (wl_display_dispatch_pending(wl->display) < 0) return false;
    }
    if (wl_display_flush(wl->display) < 0 && errno != EAGAIN) {
        wl_display_cancel_read(wl->display);
        return false;
    }
    struct pollfd pfd = { .fd = wl_display_get_fd(wl->display), .events = POLLIN };
    int r = poll(&pfd, 1, 0);
    if (r > 0 && (pfd.revents & POLLIN)) {
        if (wl_display_read_events(wl->display) < 0) return false;
        if (wl_display_dispatch_pending(wl->display) < 0) return false;
    } else {
        wl_display_cancel_read(wl->display);
        if (r < 0 && errno != EINTR) return false;
    }
    return true;
}

/* Main-loop helpers: prepare must be called before poll(), read when the
 * display fd became readable, cancel when poll() timed out. */
bool wayland_prepare_read(Wl *wl) {
    if (!wl) return false;
    while (wl_display_prepare_read(wl->display) != 0) {
        if (wl_display_dispatch_pending(wl->display) < 0) {
            int err = errno;
            report_io_error(wl, "dispatch_pending (prepare)", err);
            return false;
        }
    }
    if (wl_display_flush(wl->display) < 0 && errno != EAGAIN) {
        int err = errno;
        report_io_error(wl, "flush (prepare)", err);
        wl_display_cancel_read(wl->display);
        return false;
    }
    return true;
}

bool wayland_read_events(Wl *wl) {
    if (!wl) return false;
    if (wl_display_read_events(wl->display) < 0) {
        int err = errno;
        report_io_error(wl, "read_events", err);
        return false;
    }
    if (wl_display_dispatch_pending(wl->display) < 0) {
        int err = errno;
        report_io_error(wl, "dispatch_pending (read)", err);
        return false;
    }
    return true;
}

void wayland_cancel_read(Wl *wl) {
    if (wl) wl_display_cancel_read(wl->display);
}

void wayland_flush(Wl *wl) {
    if (wl && wl->display) (void)wl_display_flush(wl->display);
}

void wayland_set_outputs_callback(Wl *wl, void (*cb)(void *ud), void *ud) {
    if (!wl) return;
    wl->outputs_cb = cb;
    wl->outputs_ud = ud;
}

int wayland_output_count(Wl *wl) { return wl ? wl->noutputs : 0; }

const WlOutputInfo *wayland_output(Wl *wl, int idx) {
    if (!wl || idx < 0 || idx >= wl->noutputs) return NULL;
    return &wl->outputs[idx];
}

/* ------------------------------------------------------------------ */
/* Buffers                                                             */
/* ------------------------------------------------------------------ */

static void retired_pool_free(RetiredPool *rp) {
    if (!rp) return;
    for (int i = 0; i < 2; i++) {
        if (rp->buffers[i]) {
            wl_buffer_destroy(rp->buffers[i]);
            rp->buffers[i] = NULL;
        }
    }
    if (rp->data) {
        munmap(rp->data, rp->size);
        rp->data = NULL;
    }
    if (rp->shm_fd >= 0) {
        close(rp->shm_fd);
        rp->shm_fd = -1;
    }
    free(rp);
}

static void retired_pools_free_all(WlSurface *s) {
    while (s->retired) {
        RetiredPool *next = s->retired->next;
        retired_pool_free(s->retired);
        s->retired = next;
    }
}

static void buffer_release(void *data, struct wl_buffer *buf) {
    WlSurface *s = data;
    for (int i = 0; i < s->buffer_count; i++) {
        if (s->buffers[i] == buf) {
            s->busy[i] = false;
            return;
        }
    }
    RetiredPool **pp = &s->retired;
    while (*pp) {
        RetiredPool *rp = *pp;
        bool matched = false;
        bool any_busy = false;
        for (int i = 0; i < rp->count; i++) {
            if (rp->buffers[i] == buf) {
                rp->busy[i] = false;
                wl_buffer_destroy(rp->buffers[i]);
                rp->buffers[i] = NULL;
                matched = true;
            }
            if (rp->busy[i]) any_busy = true;
        }
        if (matched) {
            if (!any_busy) {
                *pp = rp->next;
                retired_pool_free(rp);
            }
            return;
        }
        pp = &rp->next;
    }
}

static const struct wl_buffer_listener buffer_listener = {
    .release = buffer_release,
};

static void free_buffers_now(WlSurface *s) {
    for (int i = 0; i < 2; i++) {
        if (s->buffers[i]) { wl_buffer_destroy(s->buffers[i]); s->buffers[i] = NULL; }
        s->busy[i] = false;
    }
    if (s->buffer_data) { munmap(s->buffer_data, s->buffer_size); s->buffer_data = NULL; }
    if (s->shm_fd >= 0) { close(s->shm_fd); s->shm_fd = -1; }
    s->buffer_size = 0;
    s->buffer_w = s->buffer_h = 0;
    s->buffer_count = 0;
    s->next = 0;
}

/* Retire active buffers before reallocating on resize: any buffer currently
 * held by the compositor stays alive until wl_buffer.release arrives, so the
 * compositor never loses its front buffer and flashes blank. */
static void retire_or_free_buffers(WlSurface *s) {
    bool any_busy = false;
    for (int i = 0; i < s->buffer_count; i++) {
        if (s->buffers[i] && s->busy[i]) any_busy = true;
    }
    if (!any_busy) {
        free_buffers_now(s);
        return;
    }
    RetiredPool *rp = calloc(1, sizeof(*rp));
    if (!rp) {
        free_buffers_now(s);
        return;
    }
    rp->shm_fd = s->shm_fd;
    rp->data = s->buffer_data;
    rp->size = s->buffer_size;
    rp->count = s->buffer_count;
    for (int i = 0; i < s->buffer_count; i++) {
        if (s->busy[i]) {
            rp->buffers[i] = s->buffers[i];
            rp->busy[i] = true;
        } else if (s->buffers[i]) {
            wl_buffer_destroy(s->buffers[i]);
        }
        s->buffers[i] = NULL;
        s->busy[i] = false;
    }
    rp->next = s->retired;
    s->retired = rp;

    s->shm_fd = -1;
    s->buffer_data = NULL;
    s->buffer_size = 0;
    s->buffer_w = s->buffer_h = 0;
    s->buffer_count = 0;
    s->next = 0;
}

static bool alloc_buffers(WlSurface *s, uint32_t width, uint32_t height) {
    Wl *wl = s->wl;
    retire_or_free_buffers(s);
    int nbuf = s->single_buffer ? 1 : 2;
    if (width == 0 || height == 0 || width > (uint32_t)(INT32_MAX / 8))
        return false;
    size_t stride = (size_t)width * 4;
    if (height > (size_t)(INT32_MAX / nbuf) / stride)
        return false;
    size_t size = stride * (size_t)height;
    if (size == 0)
        return false;
    size_t total = size * (size_t)nbuf;
    s->shm_fd = memfd_create("mbar", MFD_CLOEXEC);
    if (s->shm_fd < 0) { perror("memfd_create"); return false; }
    if (ftruncate(s->shm_fd, (off_t)total) < 0) {
        perror("ftruncate");
        free_buffers_now(s);
        return false;
    }
    void *ptr = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_SHARED,
                     s->shm_fd, 0);
    if (ptr == MAP_FAILED) { perror("mmap"); free_buffers_now(s); return false; }
    struct wl_shm_pool *pool = wl_shm_create_pool(wl->shm, s->shm_fd,
                                                  (int32_t)total);
    if (!pool) { munmap(ptr, total); free_buffers_now(s); return false; }
    for (int i = 0; i < nbuf; i++) {
        s->buffers[i] = wl_shm_pool_create_buffer(pool, (int32_t)(size * (size_t)i),
                        (int32_t)width, (int32_t)height, (int32_t)stride,
                        WL_SHM_FORMAT_ARGB8888);
        if (!s->buffers[i]) {
            wl_shm_pool_destroy(pool);
            munmap(ptr, total);
            free_buffers_now(s);
            return false;
        }
        wl_buffer_add_listener(s->buffers[i], &buffer_listener, s);
        s->busy[i] = false;
    }
    wl_shm_pool_destroy(pool);
    s->buffer_data = ptr;
    s->buffer_size = total;
    s->buffer_w = width;
    s->buffer_h = height;
    s->buffer_count = nbuf;
    s->next = 0;
    return true;
}

void wayland_surface_set_single_buffer(WlSurface *s, bool single) {
    if (!s || s->single_buffer == single) return;
    s->single_buffer = single;
    if (s->buffer_count != 0)
        retire_or_free_buffers(s);
}

struct wl_buffer *wayland_surface_acquire(WlSurface *s, uint32_t width,
                                          uint32_t height, void **pixels,
                                          int32_t *stride) {
    if (!s || !s->wl->shm) return NULL;
    int want = s->single_buffer ? 1 : 2;
    if (s->buffer_w != width || s->buffer_h != height ||
        s->buffer_count != want || !s->buffers[0] ||
        (want == 2 && !s->buffers[1])) {
        if (!alloc_buffers(s, width, height)) return NULL;
    }
    if (s->single_buffer) {
        /* If the compositor still holds our sole buffer (e.g. a software
         * renderer that delays wl_buffer.release until another buffer is
         * attached), allocate a fresh single buffer rather than mutating a
         * busy buffer or dropping the update. */
        if (s->busy[0]) {
            if (!alloc_buffers(s, width, height)) return NULL;
        }
        if (pixels) *pixels = s->buffer_data;
        if (stride) *stride = (int32_t)((size_t)s->buffer_w * 4);
        return s->buffers[0];
    }
    for (int k = 0; k < 2; k++) {
        int i = (s->next + k) % 2;
        if (!s->busy[i]) {
            s->next = (i + 1) % 2;
            if (pixels)
                *pixels = (unsigned char *)s->buffer_data +
                          (size_t)s->buffer_w * 4 * (size_t)s->buffer_h * (size_t)i;
            if (stride) *stride = (int32_t)((size_t)s->buffer_w * 4);
            return s->buffers[i];
        }
    }
    return NULL;
}

bool wayland_surface_copy_current(WlSurface *s, void *dst, size_t dst_stride,
                                  uint32_t width, uint32_t height) {
    if (!s || !dst || !s->buffer_data) return false;
    if (s->buffer_w != width || s->buffer_h != height || s->buffer_count < 1)
        return false;
    size_t src_stride = (size_t)s->buffer_w * 4;
    if (dst_stride < src_stride) return false;
    const unsigned char *src = (const unsigned char *)s->buffer_data;
    unsigned char *out = dst;
    for (uint32_t y = 0; y < height; y++)
        memcpy(out + (size_t)y * dst_stride, src + (size_t)y * src_stride,
               src_stride);
    return true;
}

void wayland_surface_commit_damage(WlSurface *s, struct wl_buffer *buf,
                                   int32_t x, int32_t y, int32_t w, int32_t h) {
    if (!s || !buf) return;
    for (int i = 0; i < s->buffer_count; i++)
        if (s->buffers[i] == buf) s->busy[i] = true;
    wl_surface_attach(s->surface, buf, 0, 0);
    if (w > 0 && h > 0)
        wl_surface_damage_buffer(s->surface, x, y, w, h);
    wl_surface_commit(s->surface);
}

void wayland_surface_commit(WlSurface *s, struct wl_buffer *buf) {
    if (!s || !buf) return;
    wayland_surface_commit_damage(s, buf, 0, 0, s->width, s->height);
}

/* ------------------------------------------------------------------ */
/* Surface lifecycle                                                   */
/* ------------------------------------------------------------------ */

static void frame_done(void *data, struct wl_callback *cb, uint32_t time) {
    (void)time;
    WlSurface *s = data;
    wl_callback_destroy(cb);
    s->frame_cb = NULL;
    if (s->cb.frame) s->cb.frame(s, s->cb.ud);
}

static const struct wl_callback_listener frame_listener = {
    .done = frame_done,
};

void wayland_surface_request_frame(WlSurface *s) {
    if (!s || s->frame_cb) return;
    s->frame_cb = wl_surface_frame(s->surface);
    wl_callback_add_listener(s->frame_cb, &frame_listener, s);
}

void wayland_surface_cancel_frame(WlSurface *s) {
    if (s && s->frame_cb) {
        wl_callback_destroy(s->frame_cb);
        s->frame_cb = NULL;
    }
}

static void compute_margins(const WlSurfaceCfg *cfg,
                            int32_t margin_x, int32_t margin_y,
                            int32_t *mt, int32_t *mr, int32_t *mb, int32_t *ml) {
    *mt = *mr = *mb = *ml = 0;
    if (cfg->full_height) {
        *mt = *mb = margin_y;
        if (cfg->anchor_x == 1) *mr = margin_x;
        else *ml = margin_x;
        return;
    }
    *mt = cfg->anchor_top ? margin_y : 0;
    *mb = cfg->anchor_top ? 0 : margin_y;
    if (cfg->height != 0 && !cfg->full_width) {
        if (cfg->anchor_x == 1) *mr = margin_x;
        else if (cfg->anchor_x != 2) *ml = margin_x;
    } else {
        *ml = *mr = margin_x;
    }
}

WlSurface *wayland_surface_create(Wl *wl, const WlSurfaceCfg *cfg,
                                  const WlCallbacks *cb) {
    if (!wl || !cfg) return NULL;
    WlSurface *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->wl = wl;
    s->cfg = *cfg;
    s->cb = *cb;
    s->shm_fd = -1;
    s->single_buffer = cfg->single_buffer;
    s->exclusive = cfg->exclusive;
    s->margin_x = cfg->margin_x;
    s->margin_y = cfg->margin_y;

    s->output = NULL;
    s->output_name[0] = '\0';
    if (cfg->output && *cfg->output) {
        for (int i = 0; i < wl->noutputs; i++) {
            if (strcmp(wl->outputs[i].name, cfg->output) == 0) {
                s->output = wl->outputs[i].output;
                snprintf(s->output_name, sizeof(s->output_name), "%s",
                         wl->outputs[i].name);
                break;
            }
        }
        if (!s->output)
            log_warn("wl: output '%s' not found, using default\n",
                    cfg->output);
    }

    s->surface = wl_compositor_create_surface(wl->compositor);
    if (!s->surface) { free(s); return NULL; }
    wl_surface_add_listener(s->surface, &surface_listener, s);

    s->layer = zwlr_layer_shell_v1_get_layer_surface(wl->layer_shell,
            s->surface, s->output, (uint32_t)cfg->layer,
            cfg->ns ? cfg->ns : "panel");
    if (!s->layer) { wl_surface_destroy(s->surface); free(s); return NULL; }
    zwlr_layer_surface_v1_add_listener(s->layer, &layer_listener, s);

    uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                      ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    if (cfg->full_height) {
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                 (cfg->anchor_x == 1 ? ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT
                                     : ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
    } else if (cfg->height == 0) {
        anchor |= ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                  ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
    } else if (cfg->full_width) {
        anchor = (cfg->anchor_top ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP
                                  : ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM) |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    } else {
        anchor = cfg->anchor_top ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP
                                 : ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
        if (cfg->anchor_x == 1)
            anchor |= ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        else if (cfg->anchor_x == 2)
            ; /* centered: no horizontal anchor */
        else
            anchor |= ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    }

    zwlr_layer_surface_v1_set_size(s->layer,
            cfg->full_width ? 0 : (uint32_t)cfg->width,
            cfg->full_height ? 0 : (uint32_t)cfg->height);
    zwlr_layer_surface_v1_set_anchor(s->layer, anchor);
    zwlr_layer_surface_v1_set_exclusive_zone(s->layer, cfg->exclusive);
    int32_t mt = 0, mr = 0, mb = 0, ml = 0;
    compute_margins(cfg, cfg->margin_x, cfg->margin_y, &mt, &mr, &mb, &ml);
    zwlr_layer_surface_v1_set_margin(s->layer, mt, mr, mb, ml);
    if (cfg->keyboard_exclusive)
        zwlr_layer_surface_v1_set_keyboard_interactivity(s->layer,
            ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    else if (cfg->keyboard)
        zwlr_layer_surface_v1_set_keyboard_interactivity(s->layer,
            ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
    else
        zwlr_layer_surface_v1_set_keyboard_interactivity(s->layer,
            ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);

    wl_surface_commit(s->surface);
    wl_display_flush(wl->display);

    s->next_surface = wl->surfaces;
    wl->surfaces = s;
    return s;
}

void wayland_surface_destroy(WlSurface *s) {
    if (!s) return;
    Wl *wl = s->wl;
    if (wl->surfaces == s) {
        wl->surfaces = s->next_surface;
    } else {
        for (WlSurface *p = wl->surfaces; p; p = p->next_surface)
            if (p->next_surface == s) { p->next_surface = s->next_surface; break; }
    }
    if (wl->pointer_surface == s) {
        wl->pointer_surface = NULL;
        wl->has_pointer_serial = false;
        wl->has_applied_cursor = false;
    }
    if (wl->keyboard_surface == s) wl->keyboard_surface = NULL;
    if (wl->dnd_surface == s) {
        wl->dnd_surface = NULL;
        wl->dnd_active = false;
    }
    if (s->frame_cb) { wl_callback_destroy(s->frame_cb); s->frame_cb = NULL; }
    if (s->inhibitor) { zwp_idle_inhibitor_v1_destroy(s->inhibitor); s->inhibitor = NULL; }
    free_buffers_now(s);
    retired_pools_free_all(s);
    if (s->layer) zwlr_layer_surface_v1_destroy(s->layer);
    if (s->surface) wl_surface_destroy(s->surface);
    free(s);
}

void wayland_surface_set_exclusive(WlSurface *s, int32_t zone) {
    if (!s || s->exclusive == zone) return;
    s->exclusive = zone;
    zwlr_layer_surface_v1_set_exclusive_zone(s->layer, zone);
    wl_surface_commit(s->surface);
}

void wayland_surface_set_margin(WlSurface *s, int32_t margin_x, int32_t margin_y) {
    if (!s || (s->margin_x == margin_x && s->margin_y == margin_y)) return;
    s->margin_x = margin_x;
    s->margin_y = margin_y;
    int32_t mt = 0, mr = 0, mb = 0, ml = 0;
    compute_margins(&s->cfg, margin_x, margin_y, &mt, &mr, &mb, &ml);
    zwlr_layer_surface_v1_set_margin(s->layer, mt, mr, mb, ml);
    wl_surface_commit(s->surface);
}

void wayland_surface_set_size(WlSurface *s, int32_t width, int32_t height) {
    if (!s) return;
    s->cfg.full_width = false;
    s->cfg.full_height = false;
    s->cfg.width = width;
    s->cfg.height = height;
    s->configured = false;
    zwlr_layer_surface_v1_set_size(s->layer, (uint32_t)width, (uint32_t)height);
    wl_surface_commit(s->surface);
}

void wayland_surface_set_geometry(WlSurface *s, int32_t margin_x, int32_t margin_y,
                                  int32_t width, int32_t height) {
    if (!s) return;
    s->margin_x = margin_x;
    s->margin_y = margin_y;
    s->cfg.full_width = false;
    s->cfg.full_height = false;
    s->cfg.width = width;
    s->cfg.height = height;
    s->configured = false;
    int32_t mt = 0, mr = 0, mb = 0, ml = 0;
    compute_margins(&s->cfg, margin_x, margin_y, &mt, &mr, &mb, &ml);
    zwlr_layer_surface_v1_set_margin(s->layer, mt, mr, mb, ml);
    zwlr_layer_surface_v1_set_size(s->layer, (uint32_t)width, (uint32_t)height);
    wl_surface_commit(s->surface);
}

void wayland_surface_set_keyboard(WlSurface *s, bool keyboard, bool exclusive) {
    if (!s || !s->layer) return;
    s->cfg.keyboard = keyboard;
    s->cfg.keyboard_exclusive = exclusive;
    uint32_t mode = exclusive
        ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE
        : (keyboard ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND
                    : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    zwlr_layer_surface_v1_set_keyboard_interactivity(s->layer, mode);
}

void wayland_surface_set_input_region(WlSurface *s, int32_t x, int32_t y,
                                      int32_t w, int32_t h) {
    if (!s || !s->surface || !s->wl || !s->wl->compositor) return;
    struct wl_region *reg = wl_compositor_create_region(s->wl->compositor);
    if (!reg) return;
    if (w > 0 && h > 0)
        wl_region_add(reg, x, y, w, h);
    wl_surface_set_input_region(s->surface, reg);
    wl_region_destroy(reg);
}

bool wayland_surface_configured(WlSurface *s) { return s && s->configured; }
int32_t wayland_surface_width(WlSurface *s) { return s ? s->width : 0; }
int32_t wayland_surface_height(WlSurface *s) { return s ? s->height : 0; }
bool wayland_surface_pointer_inside(WlSurface *s) { return s && s->inside; }
void wayland_surface_pointer_pos(WlSurface *s, int32_t *x, int32_t *y) {
    if (x) *x = s ? s->px : 0;
    if (y) *y = s ? s->py : 0;
}
const char *wayland_surface_output_name(WlSurface *s) {
    return s ? s->output_name : "";
}

/* ------------------------------------------------------------------ */
/* Idle inhibition (caffeine widget)                                   */
/* ------------------------------------------------------------------ */

bool wayland_surface_set_idle_inhibit(WlSurface *s, bool on) {
    if (!s || !s->wl) return false;
    Wl *wl = s->wl;
    if (on) {
        if (s->inhibitor) return true;
        if (!wl->idle_inhibit_mgr) return false;
        s->inhibitor = zwp_idle_inhibit_manager_v1_create_inhibitor(
            wl->idle_inhibit_mgr, s->surface);
        return s->inhibitor != NULL;
    }
    if (s->inhibitor) {
        zwp_idle_inhibitor_v1_destroy(s->inhibitor);
        s->inhibitor = NULL;
    }
    return true;
}

bool wayland_has_idle_inhibit(Wl *wl) {
    return wl && wl->idle_inhibit_mgr != NULL;
}

void wayland_surface_set_cursor(WlSurface *s, WlCursorShape shape) {
    if (!s || !s->wl) return;
    Wl *wl = s->wl;
    shape = normalize_cursor_shape(shape);
    if (s->cursor_shape == shape &&
        (wl->pointer_surface != s ||
         (wl->has_applied_cursor && wl->applied_cursor_shape == shape))) {
        return;
    }
    s->cursor_shape = shape;
    if (wl->pointer_surface == s && wl->pointer && wl->has_pointer_serial) {
        apply_cursor(wl, wl->pointer, wl->last_pointer_serial, shape);
    }
}

void wayland_keyboard_repeat_info(Wl *wl, int32_t *rate, int32_t *delay) {
    if (rate) *rate = wl ? wl->repeat_rate : 0;
    if (delay) *delay = wl ? wl->repeat_delay : 0;
}

/* ------------------------------------------------------------------ */
/* Capture helpers (ext-image-copy-capture-v1)                         */
/* ------------------------------------------------------------------ */

bool wayland_capture_available(const Wl *wl) {
    return wl && wl->shm && wl->copy_capture_mgr &&
           (wl->toplevel_source_mgr || wl->output_source_mgr);
}

bool wayland_has_toplevel_list(const Wl *wl) {
    return wl && wl->toplevel_list != NULL;
}

struct wl_shm *wayland_shm(const Wl *wl) {
    return wl ? wl->shm : NULL;
}

struct ext_image_copy_capture_manager_v1 *wayland_copy_capture_mgr(const Wl *wl) {
    return wl ? wl->copy_capture_mgr : NULL;
}

struct ext_foreign_toplevel_image_capture_source_manager_v1 *
wayland_toplevel_source_mgr(const Wl *wl) {
    return wl ? wl->toplevel_source_mgr : NULL;
}

struct ext_output_image_capture_source_manager_v1 *
wayland_output_source_mgr(const Wl *wl) {
    return wl ? wl->output_source_mgr : NULL;
}

struct ext_foreign_toplevel_handle_v1 *wayland_find_toplevel(
    const Wl *wl, const char *identifier, const char *app_id,
    const char *title, bool *ambiguous) {
    if (ambiguous) *ambiguous = false;
    if (!wl) return NULL;

    if (identifier && identifier[0]) {
        for (const WlToplevel *tl = wl->toplevels; tl; tl = tl->next) {
            if (tl->ready && tl->identifier[0] &&
                strcmp(tl->identifier, identifier) == 0) {
                return tl->handle;
            }
        }
    }

    if (app_id && app_id[0] && title) {
        struct ext_foreign_toplevel_handle_v1 *match = NULL;
        int nmatches = 0;
        for (const WlToplevel *tl = wl->toplevels; tl; tl = tl->next) {
            if (!tl->ready) continue;
            if (strcmp(tl->app_id, app_id) == 0 &&
                strcmp(tl->title, title) == 0) {
                match = tl->handle;
                nmatches++;
            }
        }
        if (nmatches == 1) return match;
        if (nmatches > 1 && ambiguous) *ambiguous = true;
    }

    return NULL;
}

struct wl_output *wayland_find_output_for_rect(const Wl *wl,
                                               int x, int y, int w, int h,
                                               int *out_x, int *out_y,
                                               int *out_scale) {
    if (!wl || w <= 0 || h <= 0) return NULL;
    int64_t rx0 = x;
    int64_t ry0 = y;
    int64_t rx1 = (int64_t)x + w;
    int64_t ry1 = (int64_t)y + h;

    int best_idx = -1;
    int64_t best_area = 0;
    for (int i = 0; i < wl->noutputs; i++) {
        const WlOutputInfo *oi = &wl->outputs[i];
        if (!oi->output || oi->width <= 0 || oi->height <= 0) continue;
        int scale = oi->scale > 0 ? oi->scale : 1;
        int ow = oi->width / scale;
        int oh = oi->height / scale;
        int32_t tr = wl->output_transforms[i];
        if (tr == WL_OUTPUT_TRANSFORM_90 ||
            tr == WL_OUTPUT_TRANSFORM_270 ||
            tr == WL_OUTPUT_TRANSFORM_FLIPPED_90 ||
            tr == WL_OUTPUT_TRANSFORM_FLIPPED_270) {
            int tmp = ow;
            ow = oh;
            oh = tmp;
        }
        if (ow <= 0 || oh <= 0) continue;
        int64_t ox0 = oi->x;
        int64_t oy0 = oi->y;
        int64_t ox1 = ox0 + ow;
        int64_t oy1 = oy0 + oh;
        int64_t ix0 = rx0 > ox0 ? rx0 : ox0;
        int64_t iy0 = ry0 > oy0 ? ry0 : oy0;
        int64_t ix1 = rx1 < ox1 ? rx1 : ox1;
        int64_t iy1 = ry1 < oy1 ? ry1 : oy1;
        if (ix1 > ix0 && iy1 > iy0) {
            int64_t area = (ix1 - ix0) * (iy1 - iy0);
            if (area > best_area) {
                best_area = area;
                best_idx = i;
            }
        }
    }
    if (best_idx < 0) return NULL;
    const WlOutputInfo *best = &wl->outputs[best_idx];
    if (out_x) *out_x = best->x;
    if (out_y) *out_y = best->y;
    if (out_scale) *out_scale = best->scale > 0 ? best->scale : 1;
    return best->output;
}
