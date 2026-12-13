-- pomodoro.lua — pure-Lua 25/5 timer. No external deps, no os.time drift:
-- a counter is decremented once per tick in text().
-- Click toggles start/pause. Dropdown shows the schedule.

local M = {}

local WORK, BREAK = 25 * 60, 5 * 60
local remaining = WORK
local running = false
local is_break = false

local function fmt(s)
    return string.format("%02d:%02d", math.floor(s / 60), s % 60)
end

function M.text(opts)
    if running then
        remaining = remaining - 1
        if remaining <= 0 then
            is_break = not is_break
            remaining = is_break and BREAK or WORK
            panel.log("pomodoro: " .. (is_break and "break" or "work"))
        end
        return "pomodoro " .. fmt(remaining)
    end
    return "pomodoro paused " .. fmt(remaining)
end

function M.tick_ms()
    return 1000
end

function M.click(button, x, y, opts)
    if button ~= panel.BTN_LEFT then return false end
    running = not running
    panel.log("pomodoro: " .. (running and "started" or "paused"))
    return true
end

function M.dropdown(opts)
    return {
        width = 200,
        height = 60,
        lines = {"25:00 work", "5:00 break"},
    }
end

return M