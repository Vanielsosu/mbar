-- power.lua — power/session menu widget.
-- Bar text: battery "<n>%" when opts.show_battery is true and a numeric
-- capacity is readable from /sys/class/power_supply, else opts.label or
-- "power" (truncated to 16 chars).
-- Icon: "power" named icon when show_icon is set (host falls back to text
-- gracefully when the icon file is missing).
-- Click: left returns false (the bar opens the drop-down).
-- Drop-down: Lock, Log out, Suspend, Reboot, Shutdown — each runs its
-- command detached via opts.cmd_* overrides.
-- Requires: loginctl / systemctl (or opts.cmd_* overrides).

local U = require("_util")

local M = {}

local function battery_capacity()
    local out = U.exec(panel, "cat /sys/class/power_supply/BAT*/capacity 2>/dev/null | head -n1")
    if not out then return nil end
    local n = tonumber(out:match("(%d+)"))
    if n == nil or n < 0 or n > 100 then return nil end
    return n
end

function M.text(opts)
    opts = opts or {}
    local max_chars = U.opt_num(opts.max_chars, 16)
    if U.opt_bool(opts.show_battery, false) then
        local n = battery_capacity()
        if n then
            local s = tostring(n) .. "%"
            if opts.label then s = opts.label .. " " .. s end
            return U.truncate_utf8(s, max_chars, false)
        end
    end
    return U.truncate_utf8(opts.label or "power", max_chars, false)
end

function M.icon(opts)
    opts = opts or {}
    if not U.opt_bool(opts.show_icon, false) then return nil end
    return opts.icon or "power"
end

function M.tick_ms()
    return 5000
end

function M.click(_button, _x, _y, _opts)
    -- The bar opens the drop-down on left click; no direct action.
    return false
end

function M.dropdown(opts)
    opts = opts or {}
    local items = {}

    items[#items + 1] = {
        label = "Lock",
        callback = function()
            U.exec_detached(panel, opts.cmd_lock or "loginctl lock-session", true)
        end,
    }
    items[#items + 1] = {
        label = "Log out",
        callback = function()
            U.exec_detached(panel, opts.cmd_logout or
                'loginctl terminate-session "$XDG_SESSION_ID"', true)
        end,
    }
    items[#items + 1] = { sep = true }
    items[#items + 1] = {
        label = "Suspend",
        callback = function()
            U.exec_detached(panel, opts.cmd_suspend or "systemctl suspend", true)
        end,
    }
    items[#items + 1] = {
        label = "Reboot",
        callback = function()
            U.exec_detached(panel, opts.cmd_reboot or "systemctl reboot", true)
        end,
    }
    items[#items + 1] = {
        label = "Shutdown",
        callback = function()
            U.exec_detached(panel, opts.cmd_shutdown or "systemctl poweroff", true)
        end,
    }

    return {
        width = 240,
        title = opts.title or "Session",
        items = items,
    }
end

return M
