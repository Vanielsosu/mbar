-- quickmenu.lua — drop-down-only custom widget.
-- A module without M.click() opens its M.dropdown() when the bar entry is
-- clicked (like the built-in clock). Clicking anywhere else closes it.

local M = {}

function M.text(opts)
    return opts.label or "menu"
end

function M.tick_ms()
    return 1000
end

function M.dropdown(opts)
    return {
        width = 300,
        height = 132,
        lines = {
            "quickmenu.lua example",
            "",
            "super+return  terminal",
            "super+d       launcher",
            "super+q       close window",
        },
    }
end

return M
