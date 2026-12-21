/* xdg-popup-stub.c — generated Wayland protocols reference interfaces for
 * requests that mbar never calls (wlr-layer-shell's get_popup -> xdg_popup,
 * cursor-shape-v1's get_tablet_tool_v2 -> zwp_tablet_tool_v2). Provide dummy
 * definitions so the link succeeds without depending on xdg-shell/tablet-v2. */

#include <wayland-util.h>

const struct wl_interface xdg_popup_interface = {
    .name = "xdg_popup",
    .version = 6,
    .method_count = 0,
    .methods = NULL,
    .event_count = 0,
    .events = NULL,
};

const struct wl_interface zwp_tablet_tool_v2_interface = {
    .name = "zwp_tablet_tool_v2",
    .version = 1,
    .method_count = 0,
    .methods = NULL,
    .event_count = 0,
    .events = NULL,
};
