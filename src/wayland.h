#ifndef MP_WAYLAND_H
#define MP_WAYLAND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct wl_display;
struct wl_registry;
struct wl_compositor;
struct wl_shm;
struct wl_surface;
struct wl_seat;
struct wl_pointer;
struct zwlr_layer_shell_v1;
struct zwlr_layer_surface_v1;

/* Panel geometry (set by configure event). */
typedef struct {
    int32_t x, y;
    int32_t width, height;
} PanelGeometry;

/* Callback when the panel surface is configured. */
typedef void (*PanelConfigureCb)(PanelGeometry geom, void *userdata);

/* Callback when a pointer button is pressed. */
typedef void (*PanelButtonCb)(uint32_t button, uint32_t state,
                              int32_t x, int32_t y, void *userdata);

/* Callback when pointer moves. */
typedef void (*PanelMotionCb)(int32_t x, int32_t y, void *userdata);

/* Wayland panel state. */
typedef struct Wayland {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;

    /* geometry */
    PanelGeometry geom;
    bool configured;
    bool anchored_top;
    int32_t exclusive_zone;

    /* callbacks */
    PanelConfigureCb on_configure;
    PanelButtonCb on_button;
    PanelMotionCb on_motion;
    void *userdata;

    /* runtime flags */
    bool debug;             /* MANGOWM_PANEL_DEBUG=1 */
    bool pointer_inside;

    /* double-buffered shm rendering */
    int shm_fd;
    void *buffer_data;      /* mmap'd pointer to both shm buffers */
    size_t buffer_size;     /* total mapping size (two buffers) */
    uint32_t buffer_width, buffer_height;
    struct wl_buffer *buffers[2];
    bool buffer_busy[2];
    int buffer_next;
} Wayland;

/* Initialize Wayland connection and create the panel surface.
 * Returns NULL on failure. */
Wayland *wayland_init(const char *app_id, bool top, int32_t height,
                      bool exclusive, int32_t margin_top, int32_t margin_right,
                      int32_t margin_bottom, int32_t margin_left,
                      PanelConfigureCb on_configure,
                      PanelButtonCb on_button,
                      PanelMotionCb on_motion,
                      void *userdata);

/* Destroy the Wayland connection. */
void wayland_destroy(Wayland *wl);

/* Run the event loop until disconnected. */
int wayland_run(Wayland *wl);

/* Queue a frame and wait for it to be drawn (blocking). */
void wayland_sync(Wayland *wl);

/* Acquire a free shm buffer for drawing. Sets *data to its pixel memory.
 * Returns NULL while both buffers are held by the compositor. */
struct wl_buffer *wayland_acquire_buffer(Wayland *wl, uint32_t width,
                                         uint32_t height, void **data);

/* Attach a buffer and commit the surface. */
void wayland_commit(Wayland *wl, struct wl_buffer *buffer);

/* Set the layer-shell exclusive zone (0 = reserve no space). */
void wayland_set_exclusive_zone(Wayland *wl, int32_t zone);

/* Current exclusive zone. */
int32_t wayland_exclusive_zone(Wayland *wl);

/* True while the pointer is inside the panel surface. */
bool wayland_pointer_inside(Wayland *wl);

/* Get the current pointer position (last motion event). */
void wayland_pointer_pos(Wayland *wl, int32_t *x, int32_t *y);

#endif /* MP_WAYLAND_H */
