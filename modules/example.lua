-- Example MangoWM panel Lua module.
-- This module is loaded automatically at startup.
-- The `panel` global provides:
--   panel.dispatch(func, ...)  — call a MangoWM dispatch function
--   panel.query(cmd)           — run a one-shot IPC query, returns JSON string
--   panel.config(key)          — read a config value (stub)
--   panel.log(msg)             — print to stderr

panel.log("example module loaded")

-- Example: log the current keymode on startup.
local keymode = panel.query("get keymode")
if keymode then
    panel.log("keymode: " .. keymode)
end

-- Example: define a function that can be called later.
function on_tick()
    -- Called periodically by the host (if implemented).
    -- panel.log("tick")
end
