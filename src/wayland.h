/* wayland.h — shared Wayland client layer for mbar. */
#ifndef MP_WAYLAND_H
#define MP_WAYLAND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct wl_buffer;
struct wl_output;
struct wl_shm;
struct ext_foreign_toplevel_handle_v1;
struct ext_foreign_toplevel_image_capture_source_manager_v1;
struct ext_image_copy_capture_manager_v1;
struct ext_output_image_capture_source_manager_v1;

typedef enum WlCursorShape {
    WL_CURSOR_DEFAULT = 0,
    WL_CURSOR_POINTER,
    WL_CURSOR_GRAB,
    WL_CURSOR_GRABBING,
} WlCursorShape;

enum {
    WL_MOD_SHIFT = 1u << 0,
    WL_MOD_CTRL  = 1u << 1,
    WL_MOD_ALT   = 1u << 2,
    WL_MOD_SUPER = 1u << 3,
};

typedef struct Wl Wl;
typedef struct WlSurface WlSurface;

typedef struct {
    struct wl_output *output;
    char name[64];
    int32_t x, y;          /* position in the global layout */
    int32_t width, height; /* current mode */
    int32_t scale;
    bool done;
    Wl *owner;             /* internal: owning Wl, for hotplug callbacks */
} WlOutputInfo;

typedef struct {
    void (*configure)(WlSurface *s, int32_t w, int32_t h, void *ud);
    void (*button)(WlSurface *s, uint32_t button, uint32_t state,
                   int32_t x, int32_t y, void *ud);
    void (*motion)(WlSurface *s, int32_t x, int32_t y, void *ud);
    void (*axis)(WlSurface *s, int32_t axis, int32_t value, void *ud);
    void (*enter)(WlSurface *s, void *ud);
    void (*leave)(WlSurface *s, void *ud);
    void (*key)(WlSurface *s, uint32_t key, uint32_t state, void *ud);
    void (*key_utf8)(WlSurface *s, uint32_t key, uint32_t state,
                     const char *utf8, uint32_t sym, uint32_t mods, void *ud);
    void (*key_leave)(WlSurface *s, void *ud);
    void (*frame)(WlSurface *s, void *ud);
    /* Called when files (RFC 2483 text/uri-list) are dragged over / dropped onto the surface. */
    void (*drag_enter)(WlSurface *s, void *ud);
    void (*drag_leave)(WlSurface *s, void *ud);
    void (*drop_uris)(WlSurface *s, const char *uri_list, void *ud);
    void *ud;
} WlCallbacks;

typedef struct {
    const char *ns;        /* layer-shell namespace */
    const char *output;    /* monitor name, NULL = compositor default */
    int layer;             /* 0=background 1=bottom 2=top 3=overlay */
    bool anchor_top;       /* anchor top (else bottom); ignored when full_height */
    /* Horizontal anchor for fixed-size or full_height surfaces:
     * 0=left, 1=right, 2=center (center ignored for full_height).
     * Ignored when full_width or (height==0 && !full_height). */
    int anchor_x;
    bool full_width;       /* anchor left+right, width = output width */
    bool full_height;      /* anchor top+bottom, height = output height */
    int32_t width;         /* used when !full_width, 0 = ask compositor */
    int32_t height;        /* used when !full_height; 0 = fullscreen (with full_width) */
    int32_t exclusive;     /* exclusive zone, 0 = none */
    int32_t margin_x;      /* left/right margin */
    int32_t margin_y;      /* top or bottom margin depending on anchor */
    bool keyboard;         /* keyboard interactivity on demand */
    bool keyboard_exclusive; /* exclusive keyboard focus while open (overrides on-demand) */
    bool single_buffer;    /* allocate 1 SHM buffer instead of 2 (for static surfaces) */
} WlSurfaceCfg;

Wl *wayland_init(char *err, unsigned errlen);
void wayland_destroy(Wl *wl);
int wayland_fd(Wl *wl);
/* Pump events without blocking. Returns false on display disconnect. */
bool wayland_dispatch(Wl *wl);
/* Main-loop trio: prepare before poll(), read when the fd is readable,
 * cancel when poll() timed out. */
bool wayland_prepare_read(Wl *wl);
bool wayland_read_events(Wl *wl);
void wayland_cancel_read(Wl *wl);
void wayland_flush(Wl *wl);
/* Print why the display connection died (errno + protocol error details).
 * Diagnostic only: call before tearing down after a failed read/prepare. */
void wayland_log_error(Wl *wl);

int wayland_output_count(Wl *wl);
const WlOutputInfo *wayland_output(Wl *wl, int idx);
/* Called from Wayland event dispatch when an output appears, is removed, or
 * sends wl_output.done (geometry/name/scale changed). Rebuild bars safely
 * from the main loop after the flag, never from inside the callback. */
void wayland_set_outputs_callback(Wl *wl, void (*cb)(void *ud), void *ud);

WlSurface *wayland_surface_create(Wl *wl, const WlSurfaceCfg *cfg,
                                  const WlCallbacks *cb);
void wayland_surface_destroy(WlSurface *s);
void wayland_surface_set_exclusive(WlSurface *s, int32_t zone);
void wayland_surface_set_margin(WlSurface *s, int32_t margin_x, int32_t margin_y);
void wayland_surface_set_size(WlSurface *s, int32_t width, int32_t height);
/* Atomically update margin and size in a single wl_surface_commit(). */
void wayland_surface_set_geometry(WlSurface *s, int32_t margin_x, int32_t margin_y,
                                  int32_t width, int32_t height);
void wayland_surface_set_keyboard(WlSurface *s, bool keyboard, bool exclusive);
/* Restrict pointer input on `s` to (x, y, w, h) (takes effect on next commit). */
void wayland_surface_set_input_region(WlSurface *s, int32_t x, int32_t y,
                                      int32_t w, int32_t h);
/* Switch between single-buffered (1 SHM buffer) and double-buffered (2 SHM
 * buffers, default) allocation. Takes effect on the next acquire. */
void wayland_surface_set_single_buffer(WlSurface *s, bool single);
struct wl_buffer *wayland_surface_acquire(WlSurface *s, uint32_t width,
                                          uint32_t height, void **pixels,
                                          int32_t *stride);
/* Copy the contents of the most recently committed SHM frame into `dst`
 * (row stride `dst_stride`). Used to snapshot the displayed static wallpaper
 * for drag-and-drop overlays without decoding the image file again. Returns
 * false when no matching frame is available. */
bool wayland_surface_copy_current(WlSurface *s, void *dst, size_t dst_stride,
                                  uint32_t width, uint32_t height);
void wayland_surface_commit(WlSurface *s, struct wl_buffer *buf);
/* Commit `buf` with damage restricted to the given surface rectangle. */
void wayland_surface_commit_damage(WlSurface *s, struct wl_buffer *buf,
                                   int32_t x, int32_t y, int32_t w, int32_t h);
void wayland_surface_request_frame(WlSurface *s);
void wayland_surface_cancel_frame(WlSurface *s);
bool wayland_surface_configured(WlSurface *s);
int32_t wayland_surface_width(WlSurface *s);
int32_t wayland_surface_height(WlSurface *s);
bool wayland_surface_pointer_inside(WlSurface *s);
void wayland_surface_pointer_pos(WlSurface *s, int32_t *x, int32_t *y);
const char *wayland_surface_output_name(WlSurface *s);
bool wayland_surface_set_idle_inhibit(WlSurface *s, bool on);
bool wayland_has_idle_inhibit(Wl *wl);
void wayland_surface_set_cursor(WlSurface *s, WlCursorShape shape);
void wayland_keyboard_repeat_info(Wl *wl, int32_t *rate, int32_t *delay);

/* ext-image-copy-capture-v1 & ext-foreign-toplevel-list-v1 helpers. */
bool wayland_capture_available(const Wl *wl);
bool wayland_has_toplevel_list(const Wl *wl);
struct wl_shm *wayland_shm(const Wl *wl);
struct ext_image_copy_capture_manager_v1 *wayland_copy_capture_mgr(const Wl *wl);
struct ext_foreign_toplevel_image_capture_source_manager_v1 *
wayland_toplevel_source_mgr(const Wl *wl);
struct ext_output_image_capture_source_manager_v1 *
wayland_output_source_mgr(const Wl *wl);
struct ext_foreign_toplevel_handle_v1 *wayland_find_toplevel(
    const Wl *wl, const char *identifier, const char *app_id,
    const char *title, bool *ambiguous);
struct wl_output *wayland_find_output_for_rect(const Wl *wl,
                                               int x, int y, int w, int h,
                                               int *out_x, int *out_y,
                                               int *out_scale);

#endif
