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

local M = {}

-- Run a shell command detached from the bar process.
local function run_detached(cmd)
    local full = "setsid sh -c " ..
        "'" .. (tostring(cmd):gsub("'", "'\\''")) ..
        "' >/dev/null 2>&1 < /dev/null &"
    if panel and panel.exec then
        return panel.exec(full)
    end
    os.execute(full)
    return ""
end

-- Battery capacity as a number (0-100), or nil when unreadable.
local function battery_capacity()
    local out
    if panel and panel.exec then
        out = panel.exec("cat /sys/class/power_supply/BAT*/capacity " ..
            "2>/dev/null | head -n1")
    else
        local p = io.popen("cat /sys/class/power_supply/BAT*/capacity " ..
            "2>/dev/null | head -n1", "r")
        out = p and p:read("*a") or ""
        if p then p:close() end
    end
    if not out then return nil end
    local n = out:match("(%d+)")
    if not n then return nil end
    n = tonumber(n)
    if n == nil or n < 0 or n > 100 then return nil end
    return n
end

-- Truncate to max chars, UTF-8-safely (never cut a multibyte sequence).
local function truncate(s, max)
    if not s or max == nil or #s <= max then return s end
    local cut = max + 1
    while cut > 1 do
        local b = s:byte(cut)
        if b == nil or b < 0x80 or b >= 0xC0 then break end
        cut = cut - 1
    end
    local head = s:sub(1, cut - 1)
    if #head > max then head = s:sub(1, max) end
    return head
end

local function opt_num(v, default)
    local n = tonumber(v)
    return n ~= nil and n or default
end

local function opt_bool(v, default)
    if v == nil then return default end
    if type(v) == "boolean" then return v end
    local s = tostring(v):lower()
    if s == "true" or s == "1" or s == "yes" or s == "on" then return true end
    if s == "false" or s == "0" or s == "no" or s == "off" then return false end
    return default
end

function M.text(opts)
    opts = opts or {}
    local max_chars = opt_num(opts.max_chars, 16)
    if opt_bool(opts.show_battery, false) then
        local n = battery_capacity()
        if n then
            local s = tostring(n) .. "%"
            if opts.label then s = opts.label .. " " .. s end
            return truncate(s, max_chars)
        end
    end
    return truncate(opts.label or "power", max_chars)
end

function M.icon(opts)
    opts = opts or {}
    if not opt_bool(opts.show_icon, false) then return nil end
    return opts.icon or "power"
end

function M.tick_ms()
    return 5000
end

function M.click(button, x, y, opts)
    -- The bar opens the drop-down on left click; no direct action.
    return false
end

function M.dropdown(opts)
    opts = opts or {}
    local items = {}

    items[#items + 1] = {
        label = "Lock",
        callback = function()
            run_detached(opts.cmd_lock or "loginctl lock-session")
        end,
    }
    items[#items + 1] = {
        label = "Log out",
        callback = function()
            run_detached(opts.cmd_logout or
                'loginctl terminate-session "$XDG_SESSION_ID"')
        end,
    }
    items[#items + 1] = { sep = true }
    items[#items + 1] = {
        label = "Suspend",
        callback = function()
            run_detached(opts.cmd_suspend or "systemctl suspend")
        end,
    }
    items[#items + 1] = {
        label = "Reboot",
        callback = function()
            run_detached(opts.cmd_reboot or "systemctl reboot")
        end,
    }
    items[#items + 1] = {
        label = "Shutdown",
        callback = function()
            run_detached(opts.cmd_shutdown or "systemctl poweroff")
        end,
    }

    return {
        width = 240,
        title = opts.title or "Session",
        items = items,
    }
end

return M