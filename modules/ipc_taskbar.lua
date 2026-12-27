-- ipc_taskbar.lua — multi-compositor active-window taskbar & switcher via custom IPC.
-- Supports: Hyprland (legacy .conf & 0.56+ Lua config), Sway, Niri, River (classic).
-- Options:
--   backend         = "auto" | "hyprland" | "hyprland-lua" | "sway" | "niri" | "river"
--   max_chars       = 32
--   show_icon       = false
--   icon            = "app"
--   empty           = "Desktop"
--   inline_controls = false             -- adds clickable ‹ / › window-cycle controls

local U = require("_util")
local I = require("_ipc")

local M = {}

local active_title = ""
local active_id = ""
local clients = {}
local dirty = true
local bstate = {}
local watching_cmd = nil
local inflight = false
local pending = false

local function refresh_cmd(backend)
    if I.is_hypr(backend) then
        return "hyprctl -j activewindow 2>/dev/null | jq -r '[.address // \"\", .title // \"\"] | @tsv' 2>/dev/null"
            .. "; " .. I.SPLIT_SHELL .. "; "
            .. "hyprctl -j clients 2>/dev/null | jq -r '.[] | select(.mapped == true) | \"\\(.address)\\t\\(.workspace.id)\\t\\(.class)\\t\\(.title)\"' 2>/dev/null"
    elseif backend == "sway" then
        return [[swaymsg -rt get_tree 2>/dev/null | jq -r '
def ws_leaves(w):
  .. | objects | select((.type? == "con" or .type? == "floating_con") and (.app_id? != null or .window? != null))
  | "\(.id)\t\(w)\t\(.focused)\t\(.app_id // .window_properties.class // "")\t\(.name // "")";
.. | objects | select(.type? == "workspace" and .name != "__i3_scratch") as $ws
| $ws | ws_leaves($ws.name)' 2>/dev/null]]
    elseif backend == "niri" then
        return "niri msg -j workspaces 2>/dev/null | jq -r '.[] | \"\\(.id)\\t\\(.name // .idx)\"' 2>/dev/null"
            .. "; " .. I.SPLIT_SHELL .. "; "
            .. "niri msg -j windows 2>/dev/null | jq -r '.[] | \"\\(.id)\\t\\(.workspace_id // \"\")\\t\\(.is_focused)\\t\\(.app_id // \"\")\\t\\(.title // \"\")\"' 2>/dev/null"
    elseif backend == "river" then
        -- Prefer `lswt -c iat`: `lswt -j` v2.0.0 emits unquoted hex identifiers.
        return "lswt -c iat 2>/dev/null"
            .. "; " .. I.SPLIT_SHELL .. "; "
            .. "wlrctl toplevel list 2>/dev/null"
            .. "; " .. I.SPLIT_SHELL .. "; "
            .. "river-bedload -print title -minified 2>/dev/null | jq -r '.[0].title // empty' 2>/dev/null"
    end
    return nil
end

local function apply_hypr(out)
    local act, list_out = I.split_output(out)
    if act and act ~= "" then
        local addr, title = act:match("^([^\t]*)\t(.*)$")
        active_id = addr or ""
        active_title = title or ""
    else
        active_id, active_title = "", ""
    end
    clients = {}
    for line in (list_out or ""):gmatch("[^\n]+") do
        local addr, ws, cls, title = line:match("^([^\t]+)\t([^\t]+)\t([^\t]*)\t(.*)$")
        if addr then
            clients[#clients + 1] = {
                id = addr,
                ws = ws,
                class = cls,
                title = (title ~= "" and title) or cls,
            }
        end
    end
end

local function apply_sway(out)
    clients = {}
    active_id, active_title = "", ""
    for line in (out or ""):gmatch("[^\n]+") do
        local id, ws, foc, cls, title = line:match("^(%d+)\t([^\t]*)\t(%a+)\t([^\t]*)\t(.*)$")
        if id then
            local disp = (title ~= "" and title) or cls
            clients[#clients + 1] = {
                id = id,
                ws = ws,
                class = cls,
                title = disp,
            }
            if foc == "true" then
                active_id = id
                active_title = disp
            end
        end
    end
end

local function apply_niri(out)
    local ws_out, win_out = I.split_output(out)
    local ws_labels = {}
    for line in (ws_out or ""):gmatch("[^\n]+") do
        local wid, label = line:match("^(%d+)\t(.*)$")
        if wid then ws_labels[wid] = label end
    end
    clients = {}
    active_id, active_title = "", ""
    for line in (win_out or ""):gmatch("[^\n]+") do
        local id, ws_id, foc, cls, title = line:match("^(%d+)\t([^\t]*)\t(%a+)\t([^\t]*)\t(.*)$")
        if id then
            local disp = (title ~= "" and title) or cls
            clients[#clients + 1] = {
                id = id,
                ws = ws_labels[ws_id] or ws_id,
                class = cls,
                title = disp,
            }
            if foc == "true" then
                active_id = id
                active_title = disp
            end
        end
    end
end

local function apply_river(out)
    local lswt_out, rest = I.split_output(out)
    local wlr_out, ft = I.split_output(rest)
    clients = {}
    active_id, active_title = "", ""

    if lswt_out and lswt_out ~= "" then
        for line in lswt_out:gmatch("[^\n]+") do
            local id, app_id, title = I.parse_lswt_csv_line(line)
            if id then
                clients[#clients + 1] = {
                    id = id,
                    ws = "",
                    class = app_id,
                    title = (title ~= "" and title) or app_id,
                    raw_title = title,
                }
            end
        end
    elseif wlr_out and wlr_out ~= "" then
        local idx = 0
        for line in wlr_out:gmatch("[^\n]+") do
            local app_id, title = I.parse_wlrctl_line(line)
            if app_id then
                idx = idx + 1
                clients[#clients + 1] = {
                    id = tostring(idx),
                    ws = "",
                    class = app_id,
                    title = (title ~= "" and title) or app_id,
                    raw_title = title,
                }
            end
        end
    end

    ft = U.trim(ft or "")
    if ft ~= "" then
        active_title = ft
        for _, c in ipairs(clients) do
            if c.raw_title == ft or c.title == ft then
                active_id = c.id
                break
            end
        end
    elseif #clients > 0 then
        active_title = clients[1].title
    end
end

local function apply_output(backend, out)
    if I.is_hypr(backend) then
        apply_hypr(out)
    elseif backend == "sway" then
        apply_sway(out)
    elseif backend == "niri" then
        apply_niri(out)
    elseif backend == "river" then
        apply_river(out)
    else
        clients = {}
        active_id, active_title = "", ""
    end
end

local function refresh(opts)
    local backend = I.resolve_backend(panel, opts, bstate)
    local cmd = refresh_cmd(backend)
    if not cmd then
        dirty = false
        clients = {}
        active_id, active_title = "", ""
        return backend
    end
    if inflight then
        pending = true
        return backend
    end
    dirty = false
    inflight = true
    U.exec_async(panel, cmd, function(out)
        inflight = false
        apply_output(backend, out)
        if pending then
            pending = false
            dirty = true
        end
    end)
    return backend
end

local function focus_client(backend, c)
    local cmd
    if backend == "hyprland-lua" then
        local expr = "hl.dsp.focus({ window = " .. I.lua_quote("address:" .. c.id) .. " })"
        cmd = "hyprctl dispatch " .. U.shq(expr)
    elseif backend == "hyprland" then
        cmd = "hyprctl dispatch focuswindow address:" .. U.shq(c.id)
    elseif backend == "sway" then
        cmd = "swaymsg " .. U.shq("[con_id=" .. c.id .. "] focus")
    elseif backend == "niri" then
        cmd = "niri msg action focus-window --id " .. U.shq(c.id)
    elseif backend == "river" then
        cmd = "wlrctl toplevel focus " .. U.shq("app_id:" .. c.class)
        if c.raw_title and c.raw_title ~= "" then
            cmd = cmd .. " " .. U.shq("title:" .. c.raw_title)
        end
    else
        return
    end
    U.exec_async(panel, cmd, function() dirty = true end)
end

local function close_active(backend)
    local cmd
    if backend == "hyprland-lua" then
        cmd = "hyprctl dispatch 'hl.dsp.window.close()'"
    elseif backend == "hyprland" then
        cmd = "hyprctl dispatch killactive"
    elseif backend == "sway" then
        cmd = "swaymsg kill"
    elseif backend == "niri" then
        cmd = "niri msg action close-window"
    elseif backend == "river" then
        cmd = "riverctl close"
    else
        return
    end
    U.exec_async(panel, cmd, function() dirty = true end)
end

-- Unified window cycling across the cached `clients` list on every backend
-- (falls back to compositor-native commands when no active window is known).
local function cycle_windows(opts, step)
    local backend = I.resolve_backend(panel, opts, bstate)
    if not backend then return end
    if #clients > 1 and active_id ~= "" then
        local idx = 0
        for i, c in ipairs(clients) do
            if c.id == active_id then idx = i break end
        end
        if idx > 0 then
            local next_idx = ((idx - 1 + step) % #clients) + 1
            focus_client(backend, clients[next_idx])
            return
        end
    end
    local cmd
    if backend == "hyprland-lua" then
        cmd = (step > 0) and "hyprctl dispatch 'hl.dsp.window.cycle_next()'"
                         or  "hyprctl dispatch 'hl.dsp.window.cycle_next({ next = false })'"
    elseif backend == "hyprland" then
        cmd = (step > 0) and "hyprctl dispatch cyclenext"
                         or  "hyprctl dispatch cyclenext prev"
    elseif backend == "sway" then
        cmd = (step > 0) and "swaymsg focus next" or "swaymsg focus prev"
    elseif backend == "niri" then
        cmd = (step > 0) and "niri msg action focus-column-right-or-first"
                         or  "niri msg action focus-column-left-or-last"
    elseif backend == "river" then
        cmd = (step > 0) and "riverctl focus-view next"
                         or  "riverctl focus-view previous"
    else
        return
    end
    U.exec_async(panel, cmd, function() dirty = true end)
end

local function ensure_watch(backend)
    if not (panel and panel.watch) then return end
    local wcmd = I.watch_cmd(backend, "taskbar")
    if not wcmd or wcmd == watching_cmd then return end
    watching_cmd = wcmd
    if I.is_hypr(backend) then
        panel.watch(wcmd, function(line)
            if line:match("^activewindow>>") or line:match("^openwindow>>")
                or line:match("^closewindow>>") or line:match("^windowtitle>>") then
                dirty = true
            end
        end)
    else
        panel.watch(wcmd, function(_line)
            dirty = true
        end)
    end
end

function M.init(opts)
    local backend = refresh(opts)
    ensure_watch(backend)
end

function M.text(opts)
    if dirty then refresh(opts) end
    local max_chars = U.opt_num(opts and opts.max_chars, 32)
    local text
    if active_title == "" then
        text = (opts and opts.empty) or "Desktop"
    else
        local label = U.truncate_utf8(active_title, max_chars)
        if #clients > 1 then
            text = string.format("%s (%d)", label, #clients)
        else
            text = label
        end
    end
    if opts and U.opt_bool(opts.inline_controls, false) then
        return {
            text = text,
            controls = {
                { label = "‹", side = "left",  callback = function() cycle_windows(opts, -1) end },
                { label = "›", side = "right", callback = function() cycle_windows(opts, 1) end },
            },
        }
    end
    return text
end

function M.icon(opts)
    if opts and U.opt_bool(opts.show_icon, false) then
        return opts.icon or "app"
    end
    return nil
end

function M.tick_ms() return 3000 end

function M.scroll(delta, opts)
    if delta ~= 0 then
        cycle_windows(opts, delta > 0 and 1 or -1)
    end
end

function M.dropdown(opts)
    local backend = refresh(opts)
    local items = {}
    for _, c in ipairs(clients) do
        local mark = (active_id ~= "" and c.id == active_id) and "● " or "  "
        local prefix = (c.ws and c.ws ~= "") and ("[" .. c.ws .. "] ") or ""
        local client = c
        items[#items + 1] = {
            label = string.format("%s%s%s", mark, prefix, U.truncate_utf8(c.title, 30)),
            callback = function() focus_client(backend, client) end,
        }
    end
    if #items == 0 then
        items[1] = { label = "No open windows" }
    else
        items[#items + 1] = { sep = true }
        items[#items + 1] = {
            label = "Close focused window",
            callback = function() close_active(backend) end,
        }
    end
    return { width = 320, title = "Windows", items = items }
end

return M
