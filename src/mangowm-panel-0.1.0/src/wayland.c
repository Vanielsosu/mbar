#include "wayland.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <fcntl.h>
#include <wayland-client.h>
#include <wayland-cursor.h>

/* ------------------------------------------------------------------ */
/* Globals                                                             */
/* ------------------------------------------------------------------ */

static Wayland *g_wl = NULL;

/* ------------------------------------------------------------------ */
/* Registry                                                            */
/* ------------------------------------------------------------------ */

static void registry_global(void *data, struct wl_registry *registry,
                            uint32_t name, const char *interface,
                            uint32_t version) {
    (void)data;
    (void)version;
    Wayland *wl = g_wl;
    if (strcmp(interface, wl_compositor_interface.name) == 0) {
        wl->compositor = wl_registry_bind(registry, name,
                        &wl_compositor_interface, 4);
    } else if (strcmp(interface, wl_shm_interface.name) == 0) {
        wl->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    } else if (strcmp(interface, wl_seat_interface.name) == 0) {
        wl->seat = wl_registry_bind(registry, name, &wl_seat_interface, 7);
        wl->pointer = wl_seat_get_pointer(wl->seat);
    } else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
        wl->layer_shell = wl_registry_bind(registry, name,
                        &zwlr_layer_shell_v1_interface, 4);
    }
}

static void registry_global_remove(void *data, struct wl_registry *registry,
                                   uint32_t name) {
    (void)data; (void)registry; (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

/* ------------------------------------------------------------------ */
/* Surface                                                             */
/* ------------------------------------------------------------------ */

static void surface_enter(void *data, struct wl_surface *surface,
                          struct wl_output *output) {
    (void)data; (void)surface; (void)output;
}

static void surface_leave(void *data, struct wl_surface *surface,
                          struct wl_output *output) {
    (void)data; (void)surface; (void)output;
}

static const struct wl_surface_listener surface_listener = {
    .enter = surface_enter,
    .leave = surface_leave,
};

/* ------------------------------------------------------------------ */
/* Layer surface                                                       */
/* ------------------------------------------------------------------ */

static void layer_surface_configure(void *data,
        struct zwlr_layer_surface_v1 *surface,
        uint32_t serial, uint32_t width, uint32_t height) {
    (void)data;
    Wayland *wl = g_wl;
    if (wl->debug) {
        fprintf(stderr, "panel: layer configure %ux%u serial %u\n",
                width, height, serial);
    }
    zwlr_layer_surface_v1_ack_configure(surface, serial);
    wl->geom.width = (int32_t)width;
    wl->geom.height = (int32_t)height;
    wl->configured = true;
    if (wl->on_configure) wl->on_configure(wl->geom, wl->userdata);
}

static void layer_surface_closed(void *data,
        struct zwlr_layer_surface_v1 *surface) {
    (void)data; (void)surface;
    if (g_wl && g_wl->debug) fprintf(stderr, "panel: layer surface closed\n");
    /* Compositor closed the surface; disconnect. */
    if (g_wl && g_wl->display) wl_display_disconnect(g_wl->display);
}

static const struct zwlr_layer_surface_v1_listener layer_surface_listener = {
    .configure = layer_surface_configure,
    .closed = layer_surface_closed,
};

/* ------------------------------------------------------------------ */
/* Pointer                                                             */
/* ------------------------------------------------------------------ */

static int32_t g_ptr_x = 0, g_ptr_y = 0;

static void pointer_enter(void *data, struct wl_pointer *pointer,
                          uint32_t serial, struct wl_surface *surface,
                          wl_fixed_t surface_x, wl_fixed_t surface_y) {
    (void)data; (void)pointer; (void)serial; (void)surface;
    Wayland *wl = g_wl;
    g_ptr_x = wl_fixed_to_int(surface_x);
    g_ptr_y = wl_fixed_to_int(surface_y);
    wl->pointer_inside = true;
    if (wl->on_motion) wl->on_motion(g_ptr_x, g_ptr_y, wl->userdata);
}

static void pointer_leave(void *data, struct wl_pointer *pointer,
                          uint32_t serial, struct wl_surface *surface) {
    (void)data; (void)pointer; (void)serial; (void)surface;
    if (g_wl) g_wl->pointer_inside = false;
}

static void pointer_motion(void *data, struct wl_pointer *pointer,
                           uint32_t time, wl_fixed_t surface_x,
                           wl_fixed_t surface_y) {
    (void)data; (void)pointer; (void)time;
    Wayland *wl = g_wl;
    g_ptr_x = wl_fixed_to_int(surface_x);
    g_ptr_y = wl_fixed_to_int(surface_y);
    if (wl->on_motion) wl->on_motion(g_ptr_x, g_ptr_y, wl->userdata);
}

static void pointer_button(void *data, struct wl_pointer *pointer,
                           uint32_t serial, uint32_t time, uint32_t button,
                           uint32_t state) {
    (void)data; (void)pointer; (void)serial; (void)time;
    Wayland *wl = g_wl;
    if (wl->on_button) wl->on_button(button, state, g_ptr_x, g_ptr_y,
                                     wl->userdata);
}

static void pointer_axis(void *data, struct wl_pointer *pointer,
                         uint32_t time, uint32_t axis, wl_fixed_t value) {
    (void)data; (void)pointer; (void)time; (void)axis; (void)value;
}

static void pointer_frame(void *data, struct wl_pointer *pointer) {
    (void)data; (void)pointer;
    /* Frame event: nothing to do, events are already delivered. */
}

static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
    .axis = pointer_axis,
    .frame = pointer_frame,
};

/* ------------------------------------------------------------------ */
/* Seat                                                                */
/* ------------------------------------------------------------------ */

static void seat_capabilities(void *data, struct wl_seat *seat,
                              uint32_t capabilities) {
    (void)data; (void)seat; (void)capabilities;
}

static void seat_name(void *data, struct wl_seat *seat, const char *name) {
    (void)data; (void)seat; (void)name;
}

static const struct wl_seat_listener seat_listener = {
    .capabilities = seat_capabilities,
    .name = seat_name,
};

/* ------------------------------------------------------------------ */
/* Shm format                                                          */
/* ------------------------------------------------------------------ */

static void shm_format(void *data, struct wl_shm *shm, uint32_t format) {
    (void)data; (void)shm; (void)format;
}

static const struct wl_shm_listener shm_listener = {
    .format = shm_format,
};

/* ------------------------------------------------------------------ */
/* Init                                                                */
/* ------------------------------------------------------------------ */

Wayland *wayland_init(const char *app_id, bool top, int32_t height,
                      bool exclusive, int32_t margin_top, int32_t margin_right,
                      int32_t margin_bottom, int32_t margin_left,
                      PanelConfigureCb on_configure,
                      PanelButtonCb on_button,
                      PanelMotionCb on_motion,
                      void *userdata) {
    Wayland *wl = calloc(1, sizeof(Wayland));
    if (!wl) return NULL;
    g_wl = wl;
    wl->on_configure = on_configure;
    wl->on_button = on_button;
    wl->on_motion = on_motion;
    wl->userdata = userdata;
    wl->anchored_top = top;
    wl->exclusive_zone = exclusive ? height : 0;
    wl->shm_fd = -1;
    wl->debug = getenv("MANGOWM_PANEL_DEBUG") != NULL;

    wl->display = wl_display_connect(NULL);
    if (!wl->display) {
        fprintf(stderr, "wayland: cannot connect to display\n");
        free(wl);
        return NULL;
    }

    wl->registry = wl_display_get_registry(wl->display);
    wl_registry_add_listener(wl->registry, &registry_listener, NULL);
    wl_display_roundtrip(wl->display);

    if (!wl->compositor || !wl->shm || !wl->layer_shell) {
        fprintf(stderr, "wayland: missing required globals "
                "(compositor=%p shm=%p layer_shell=%p)\n",
                (void*)wl->compositor, (void*)wl->shm, (void*)wl->layer_shell);
        wl_display_disconnect(wl->display);
        free(wl);
        return NULL;
    }

    wl_shm_add_listener(wl->shm, &shm_listener, NULL);
    if (wl->seat) wl_seat_add_listener(wl->seat, &seat_listener, NULL);
    if (wl->pointer) wl_pointer_add_listener(wl->pointer, &pointer_listener, NULL);

    wl->surface = wl_compositor_create_surface(wl->compositor);
    wl_surface_add_listener(wl->surface, &surface_listener, NULL);

    uint32_t layer = top ? ZWLR_LAYER_SHELL_V1_LAYER_TOP
                         : ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM;
    uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT
                    | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT
                    | (top ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP
                           : ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);

    wl->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
            wl->layer_shell, wl->surface, NULL, layer, app_id);
    zwlr_layer_surface_v1_add_listener(wl->layer_surface,
                                       &layer_surface_listener, NULL);
    zwlr_layer_surface_v1_set_size(wl->layer_surface, 0, height);
    zwlr_layer_surface_v1_set_anchor(wl->layer_surface, anchor);
    zwlr_layer_surface_v1_set_exclusive_zone(wl->layer_surface,
                                             wl->exclusive_zone);
    zwlr_layer_surface_v1_set_margin(wl->layer_surface, margin_top,
                                     margin_right, margin_bottom, margin_left);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
            wl->layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);

    wl_surface_commit(wl->surface);
    wl_display_roundtrip(wl->display);
    if (wl->debug) {
        fprintf(stderr, "panel: layer surface committed, configured=%d "
                "geom=%dx%d\n", wl->configured, wl->geom.width, wl->geom.height);
    }

    return wl;
}

static void free_buffers(Wayland *wl);

void wayland_destroy(Wayland *wl) {
    if (!wl) return;
    if (wl->layer_surface) zwlr_layer_surface_v1_destroy(wl->layer_surface);
    if (wl->surface) wl_surface_destroy(wl->surface);
    if (wl->pointer) wl_pointer_destroy(wl->pointer);
    if (wl->seat) wl_seat_destroy(wl->seat);
    if (wl->shm) wl_shm_destroy(wl->shm);
    if (wl->compositor) wl_compositor_destroy(wl->compositor);
    if (wl->layer_shell) zwlr_layer_shell_v1_destroy(wl->layer_shell);
    if (wl->registry) wl_registry_destroy(wl->registry);
    if (wl->display) wl_display_disconnect(wl->display);
    free_buffers(wl);
    free(wl);
}

int wayland_run(Wayland *wl) {
    while (wl_display_dispatch(wl->display) != -1) {
        /* run until disconnect */
    }
    return 0;
}

void wayland_sync(Wayland *wl) {
    wl_display_flush(wl->display);
    while (wl_display_dispatch(wl->display) != -1) {
        /* drain */
    }
}

/* ------------------------------------------------------------------ */
/* Shm buffers                                                         */
/* ------------------------------------------------------------------ */

static void buffer_release(void *data, struct wl_buffer *buffer) {
    Wayland *wl = data;
    for (int i = 0; i < 2; i++) {
        if (wl->buffers[i] == buffer) wl->buffer_busy[i] = false;
    }
}

static const struct wl_buffer_listener buffer_listener = {
    .release = buffer_release,
};

static void free_buffers(Wayland *wl) {
    for (int i = 0; i < 2; i++) {
        if (wl->buffers[i]) {
            wl_buffer_destroy(wl->buffers[i]);
            wl->buffers[i] = NULL;
        }
        wl->buffer_busy[i] = false;
    }
    if (wl->buffer_data) {
        munmap(wl->buffer_data, wl->buffer_size);
        wl->buffer_data = NULL;
    }
    wl->buffer_size = 0;
    if (wl->shm_fd >= 0) {
        close(wl->shm_fd);
        wl->shm_fd = -1;
    }
    wl->buffer_width = wl->buffer_height = 0;
}

/* Allocate (or reallocate) a double buffer of the given size. */
static bool alloc_buffers(Wayland *wl, uint32_t width, uint32_t height) {
    free_buffers(wl);
    uint32_t stride = width * 4;
    uint32_t size = stride * height;

    wl->shm_fd = memfd_create("mangowm-panel", MFD_CLOEXEC);
    if (wl->shm_fd < 0) {
        perror("memfd_create");
        return false;
    }
    if (ftruncate(wl->shm_fd, (off_t)(size * 2)) < 0) {
        perror("ftruncate");
        free_buffers(wl);
        return false;
    }
    void *ptr = mmap(NULL, (size_t)size * 2, PROT_READ | PROT_WRITE,
                     MAP_SHARED, wl->shm_fd, 0);
    if (ptr == MAP_FAILED) {
        perror("mmap");
        free_buffers(wl);
        return false;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(wl->shm, wl->shm_fd,
                                                  (int32_t)(size * 2));
    if (!pool) {
        munmap(ptr, (size_t)size * 2);
        free_buffers(wl);
        return false;
    }
    for (int i = 0; i < 2; i++) {
        wl->buffers[i] = wl_shm_pool_create_buffer(pool, (int32_t)(size * i),
                                                   (int32_t)width,
                                                   (int32_t)height,
                                                   (int32_t)stride,
                                                   WL_SHM_FORMAT_ARGB8888);
        if (!wl->buffers[i]) {
            wl_shm_pool_destroy(pool);
            munmap(ptr, (size_t)size * 2);
            free_buffers(wl);
            return false;
        }
        wl_buffer_add_listener(wl->buffers[i], &buffer_listener, wl);
        wl->buffer_busy[i] = false;
    }
    wl_shm_pool_destroy(pool);

    wl->buffer_data = ptr;
    wl->buffer_size = (size_t)size * 2;
    wl->buffer_width = width;
    wl->buffer_height = height;
    wl->buffer_next = 0;
    return true;
}

/* Return a free buffer suitable for drawing (and a pointer to its pixels).
 * Returns NULL when both buffers are still held by the compositor; the
 * caller should retry after the next event round. */
struct wl_buffer *wayland_acquire_buffer(Wayland *wl, uint32_t width,
                                         uint32_t height, void **data) {
    if (!wl || !wl->shm) return NULL;
    if (wl->buffer_width != width || wl->buffer_height != height ||
        !wl->buffers[0] || !wl->buffers[1]) {
        if (!alloc_buffers(wl, width, height)) return NULL;
    }
    for (int k = 0; k < 2; k++) {
        int i = (wl->buffer_next + k) % 2;
        if (!wl->buffer_busy[i]) {
            uint32_t stride = width * 4;
            wl->buffer_next = (i + 1) % 2;
            if (data)
                *data = (unsigned char *)wl->buffer_data +
                        (size_t)stride * height * i;
            return wl->buffers[i];
        }
    }
    return NULL;
}

void wayland_commit(Wayland *wl, struct wl_buffer *buffer) {
    if (!buffer || !wl->surface) return;
    for (int i = 0; i < 2; i++) {
        if (wl->buffers[i] == buffer) wl->buffer_busy[i] = true;
    }
    wl_surface_attach(wl->surface, buffer, 0, 0);
    wl_surface_damage_buffer(wl->surface, 0, 0,
                             (int32_t)wl->buffer_width,
                             (int32_t)wl->buffer_height);
    wl_surface_commit(wl->surface);
}

/* Update the exclusive zone (0 hides the reserved space). */
void wayland_set_exclusive_zone(Wayland *wl, int32_t zone) {
    if (!wl || !wl->layer_surface) return;
    if (wl->exclusive_zone == zone) return;
    wl->exclusive_zone = zone;
    zwlr_layer_surface_v1_set_exclusive_zone(wl->layer_surface, zone);
    wl_surface_commit(wl->surface);
}

int32_t wayland_exclusive_zone(Wayland *wl) {
    return wl ? wl->exclusive_zone : 0;
}

bool wayland_pointer_inside(Wayland *wl) {
    return wl && wl->pointer_inside;
}

void wayland_pointer_pos(Wayland *wl, int32_t *x, int32_t *y) {
    (void)wl;
    if (x) *x = g_ptr_x;
    if (y) *y = g_ptr_y;
}

