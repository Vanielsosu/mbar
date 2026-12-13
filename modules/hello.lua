-- hello.lua — minimal example custom widget for mangowm-panel.
-- Shows "hello", rotates greetings on click, two dropdown lines.

local M = {}

local greetings = {"hello", "привет", "hola", "salut", "ciao"}
local idx = 1

function M.text(opts)
    return greetings[idx]
end

function M.tick_ms()
    return 1000
end

function M.click(button, x, y, opts)
    if button ~= panel.BTN_LEFT then return false end
    idx = idx % #greetings + 1
    panel.log("hello: greeting -> " .. greetings[idx])
    return true
end

return M
