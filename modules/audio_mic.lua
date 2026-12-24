-- audio_mic.lua — default microphone (source) volume/mute/picker via pactl.
-- Thin wrapper around modules/_pactl.lua (skips ".monitor" sources).

local pactl = require("_pactl")

return pactl.make(function() return panel end, {
    kind              = "source",
    target            = "@DEFAULT_SOURCE@",
    prefix            = "mic ",
    default_icon      = "mic",
    default_mute_icon = "mic_mute",
    dropdown_title    = "Microphone",
    skip_monitors     = true,
    step_default      = 5,
})
