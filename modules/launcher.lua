-- launcher.lua — application launcher widget.
-- Bar text: opts.label or "apps" (truncated to 16 chars).
-- Icon: "launcher" named icon when show_icon is set (host falls back to
-- text gracefully when the icon file is missing).
-- Click: left runs the "all applications" command detached. Precedence:
-- opts.cmd (full command, e.g. "fuzzel") > opts.launcher (command, e.g.
-- "tablonch") plus optional opts.launcher_args > default "rofi -show drun".
-- Right returns false (bar opens the drop-down).
-- Drop-down: "All applications" (same precedence as the click), then one
-- row per opts.favorites entry (comma-separated): raw commands (containing
-- a space or '/') run detached, bare names go through gtk-launch.
-- Requires: rofi / any opts.launcher or opts.cmd, optionally gtk-launch.

local M = {}

-- The command for the "All applications" action (click + dropdown row).
local function launcher_cmd(opts)
    opts = opts or {}
    if opts.cmd then return opts.cmd end
    if opts.launcher then
        local cmd = opts.launcher
        if opts.launcher_args and opts.launcher_args ~= "" then
            cmd = cmd .. " " .. opts.launcher_args
        end
        return cmd
    end
    return "rofi -show drun"
end

-- Run a shell command detached from the bar process.
local function run_detached(cmd)
    local full = "setsid " .. cmd .. " >/dev/null 2>&1 < /dev/null &"
    if panel and panel.exec then
        return panel.exec(full)
    end
    os.execute(full)
    return ""
end

-- Split a comma-separated list, trimming whitespace around entries.
local function split_list(s)
    local list = {}
    if not s or s == "" then return list end
    for entry in s:gmatch("[^,]+") do
        local e = (entry:gsub("^%s+", ""):gsub("%s+$", ""))
        if e ~= "" then list[#list + 1] = e end
    end
    return list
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

-- Launch a favorite: raw command if it looks like one, else gtk-launch.
local function launch_favorite(fav)
    if fav:find(" ") or fav:find("/") then
        run_detached(fav)
    else
        run_detached("gtk-launch " .. fav)
    end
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
    return truncate(opts.label or "apps", opt_num(opts.max_chars, 16))
end

function M.icon(opts)
    opts = opts or {}
    if not opt_bool(opts.show_icon, false) then return nil end
    return opts.icon or "launcher"
end

function M.tick_ms()
    return 1000
end

function M.click(button, x, y, opts)
    opts = opts or {}
    if button == 0x110 or button == 1 then
        run_detached(launcher_cmd(opts))
        return true
    end
    return false
end

function M.dropdown(opts)
    opts = opts or {}
    local items = {}

    items[#items + 1] = {
        label = "All applications",
        callback = function()
            run_detached(launcher_cmd(opts))
        end,
    }
    items[#items + 1] = { sep = true }

    local favorites = split_list(opts.favorites)
    if #favorites == 0 then
        items[#items + 1] = { label = "No favorites configured" }
    else
        for _, fav in ipairs(favorites) do
            items[#items + 1] = {
                label = fav,
                callback = function() launch_favorite(fav) end,
            }
        end
    end

    return {
        width = 260,
        title = opts.title or "Launcher",
        items = items,
    }
end

return M