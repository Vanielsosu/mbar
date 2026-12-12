/* xdg-popup-stub.c — the generated layer-shell protocol references
 * xdg_popup_interface for get_popup, which mangowm-panel never calls. Provide
 * a dummy definition so the link succeeds without depending on xdg-shell. */

#include <wayland-util.h>

const struct wl_interface xdg_popup_interface = {
    .name = "xdg_popup",
    .version = 6,
    .method_count = 0,
    .methods = NULL,
    .event_count = 0,
    .events = NULL,
};
