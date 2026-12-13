-- clock_extra.lua — date + time with seconds.
-- opts.format overrides the os.date format; click toggles 12h/24h.

local M = {}

local hour12 = false

function M.text(opts)
    opts = opts or {}
    local fmt = opts.format
    if not fmt then
        fmt = hour12 and "%a %d %b %I:%M:%S %p" or "%a %d %b %H:%M:%S"
    end
    return os.date(fmt)
end

function M.tick_ms()
    return 1000
end

function M.click(button, x, y, opts)
    if button ~= panel.BTN_LEFT then return false end
    hour12 = not hour12
    panel.log("clock_extra: " .. (hour12 and "12h" or "24h"))
    return true
end

function M.dropdown(opts)
    return {
        width = 240,
        height = 60,
        lines = {os.date("%Y-%m-%d"), os.date("week %V")},
    }
end

return M