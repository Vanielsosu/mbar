-- pomodoro.lua — pure-Lua 25/5 timer. No external deps, no render-driven
-- drift: the remaining seconds are derived from panel.now() timestamps, so
-- the countdown is correct no matter how often (or rarely) text() is called.
-- Click toggles start/pause. Dropdown shows the schedule.

local M = {}

local WORK, BREAK = 25 * 60, 5 * 60
local remaining = WORK
local running = false
local is_break = false
local last_ms = nil

local function now_ms()
    if panel and panel.now then return panel.now() end
    return os.time() * 1000
end

local function fmt(s)
    return string.format("%02d:%02d", math.floor(s / 60), s % 60)
end

-- Decrement `remaining` by whole elapsed seconds since last_ms, switching
-- WORK/BREAK across boundaries. Returns nothing; updates module state.
local function advance(now)
    if not last_ms then return end
    local elapsed = now - last_ms
    if elapsed <= 0 then return end
    local whole = math.floor(elapsed / 1000)
    if whole <= 0 then return end
    last_ms = last_ms + whole * 1000
    remaining = remaining - whole
    while remaining <= 0 do
        is_break = not is_break
        remaining = remaining + (is_break and BREAK or WORK)
        panel.log("pomodoro: " .. (is_break and "break" or "work"))
    end
end

function M.text(opts)
    local now = now_ms()
    if running then
        advance(now)
        return "pomodoro " .. fmt(remaining)
    end
    last_ms = now
    return "pomodoro paused " .. fmt(remaining)
end

function M.tick_ms()
    return 1000
end

function M.click(button, x, y, opts)
    if button ~= panel.BTN_LEFT then return false end
    running = not running
    -- Reset the clock anchor on toggle so paused time never accumulates.
    last_ms = now_ms()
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