-- audio.lua — default output sink volume/mute/sink picker via pactl.
-- Thin wrapper around modules/_pactl.lua.

local pactl = require("_pactl")

return pactl.make(function() return panel end, {
    kind              = "sink",
    target            = "@DEFAULT_SINK@",
    prefix            = "vol ",
    default_icon      = "volume",
    default_mute_icon = "mute",
    dropdown_title    = "Audio",
    skip_monitors     = false,
    step_default      = 5,
})
