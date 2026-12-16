-- hello.lua — minimal example custom widget for mbar.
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

function M.dropdown(opts)
    return {
        width = 200,
        lines = {"hello", "click to cycle"},
    }
end

return M
