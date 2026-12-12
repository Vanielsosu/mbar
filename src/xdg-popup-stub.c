/* Stub xdg_popup_interface definition for the layer-shell protocol.
 * The wlr-layer-shell protocol references xdg_popup for get_popup(),
 * but we never use popups. This provides the minimal symbol needed
 * to satisfy the linker. */
#include <wayland-client.h>

const struct wl_interface xdg_popup_interface = {
    "xdg_popup",
    1,  /* version */
    0, NULL,  /* methods */
    0, NULL,  /* events */
};
