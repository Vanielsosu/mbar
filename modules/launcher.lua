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

local U = require("_util")

local M = {}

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

local function split_list(s)
    local list = {}
    if not s or s == "" then return list end
    for entry in s:gmatch("[^,]+") do
        local e = U.trim(entry)
        if e ~= "" then list[#list + 1] = e end
    end
    return list
end

local function launch_favorite(fav)
    if fav:find(" ") or fav:find("/") then
        U.exec_detached(panel, fav)
    else
        U.exec_detached(panel, "gtk-launch " .. fav)
    end
end

function M.text(opts)
    opts = opts or {}
    return U.truncate_utf8(opts.label or "apps", U.opt_num(opts.max_chars, 16), false)
end

function M.icon(opts)
    opts = opts or {}
    if not U.opt_bool(opts.show_icon, false) then return nil end
    return opts.icon or "launcher"
end

function M.tick_ms()
    return 1000
end

function M.click(button, _x, _y, opts)
    opts = opts or {}
    if button == 0x110 or button == 1 then
        U.exec_detached(panel, launcher_cmd(opts))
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
            U.exec_detached(panel, launcher_cmd(opts))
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
