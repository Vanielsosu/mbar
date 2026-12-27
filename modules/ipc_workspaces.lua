-- ipc_workspaces.lua — multi-compositor workspaces / tags widget via custom IPC.
-- Supports: Hyprland (legacy .conf & 0.56+ Lua config), Sway, Niri, River (classic).
-- Options:
--   backend         = "auto" | "hyprland" | "hyprland-lua" | "sway" | "niri" | "river"
--   monitor         = "<output>"        -- filter to one monitor/output
--   tags            = "1,2,3,4,5,6,7,8,9" -- River fallback tags when river-bedload is absent
--   inline_controls = true              -- clickable per-workspace controls (horizontal bars, max 8)
--   empty           = "-"

local U = require("_util")
local I = require("_ipc")

local M = {}

local workspaces = {}
local active_key = nil
local dirty = true
local bstate = {}
local watching_cmd = nil
local inflight = false
local pending = false
local loaded_once = false

local function mon_match(opts, mon)
    local want = opts and opts.monitor and U.trim(opts.monitor) or ""
    if want == "" then return true end
    return mon == want
end

local function refresh_cmd(backend)
    if I.is_hypr(backend) then
        return "hyprctl -j activeworkspace 2>/dev/null | jq -r '.id // empty' 2>/dev/null"
            .. "; " .. I.SPLIT_SHELL .. "; "
            .. "hyprctl -j workspaces 2>/dev/null | jq -r 'sort_by(.id)[] | select(.id > 0) | \"\\(.id)\\t\\(.name)\\t\\(.windows)\\t\\(.monitor // \"\")\"' 2>/dev/null"
    elseif backend == "sway" then
        return "swaymsg -rt get_workspaces 2>/dev/null | jq -r 'sort_by(.num)[] | \"\\(.num)\\t\\(.name)\\t\\(.focused)\\t\\(.urgent // false)\\t\\(.output // \"\")\"' 2>/dev/null"
            .. "; " .. I.SPLIT_SHELL .. "; "
            .. [[swaymsg -rt get_tree 2>/dev/null | jq -r '
.. | objects | select(.type? == "workspace" and .name != "__i3_scratch") as $ws
| [$ws | .. | objects | select((.type? == "con" or .type? == "floating_con") and (.app_id? != null or .window? != null))] | length as $c
| "\($ws.name)\t\($c)"' 2>/dev/null]]
    elseif backend == "niri" then
        return "niri msg -j workspaces 2>/dev/null | jq -r 'sort_by(.idx)[] | \"\\(.id)\\t\\(.idx)\\t\\(.name // .idx)\\t\\(.is_focused)\\t\\(.is_urgent // false)\\t\\(.output // \"\")\"' 2>/dev/null"
            .. "; " .. I.SPLIT_SHELL .. "; "
            .. "niri msg -j windows 2>/dev/null | jq -r '.[] | (.workspace_id // \"\")' 2>/dev/null"
    elseif backend == "river" then
        return "river-bedload -print active -minified 2>/dev/null | jq -r 'sort_by(.id)[] | \"\\(.id)\\t\\(.focused)\\t\\(.occupied)\\t\\(.urgent)\\t\\(.output // \"\")\"' 2>/dev/null"
    end
    return nil
end

local function apply_hypr(out, opts)
    local act, list_out = I.split_output(out)
    active_key = tonumber(act)
    workspaces = {}
    if not list_out or list_out == "" then return end
    for line in list_out:gmatch("[^\n]+") do
        local id, name, wins, mon = line:match("^(%-?%d+)\t([^\t]*)\t(%d+)\t(.*)$")
        if id and mon_match(opts, mon) then
            local nid = tonumber(id)
            workspaces[#workspaces + 1] = {
                key = nid,
                id = nid,
                name = (name ~= "" and name) or id,
                windows = tonumber(wins) or 0,
                urgent = false,
                monitor = mon,
            }
        end
    end
end

local function apply_sway(out, opts)
    local ws_out, cnt_out = I.split_output(out)
    local counts = {}
    for line in (cnt_out or ""):gmatch("[^\n]+") do
        local wname, cnt = line:match("^([^\t]+)\t(%d+)$")
        if wname then counts[wname] = tonumber(cnt) or 0 end
    end
    workspaces = {}
    active_key = nil
    for line in (ws_out or ""):gmatch("[^\n]+") do
        local num, name, foc, urg, mon = line:match("^(%-?%d+)\t([^\t]*)\t(%a+)\t(%a+)\t(.*)$")
        if num and mon_match(opts, mon) then
            local disp = (name ~= "" and name) or num
            if foc == "true" then active_key = disp end
            workspaces[#workspaces + 1] = {
                key = disp,
                id = tonumber(num),
                name = disp,
                windows = counts[disp] or 0,
                urgent = (urg == "true"),
                monitor = mon,
            }
        end
    end
end

local function apply_niri(out, opts)
    local ws_out, win_out = I.split_output(out)
    local counts = {}
    for line in (win_out or ""):gmatch("[^\n]+") do
        local wid = U.trim(line)
        if wid ~= "" then
            counts[wid] = (counts[wid] or 0) + 1
        end
    end
    workspaces = {}
    active_key = nil
    for line in (ws_out or ""):gmatch("[^\n]+") do
        local wid, idx, name, foc, urg, mon = line:match("^(%d+)\t(%d+)\t([^\t]*)\t(%a+)\t(%a+)\t(.*)$")
        if wid and mon_match(opts, mon) then
            local nidx = tonumber(idx)
            if foc == "true" then active_key = nidx end
            workspaces[#workspaces + 1] = {
                key = nidx,
                id = nidx,
                ws_id = wid,
                name = (name ~= "" and name) or idx,
                windows = counts[wid] or 0,
                urgent = (urg == "true"),
                monitor = mon,
            }
        end
    end
end

local function apply_river(out, opts)
    workspaces = {}
    active_key = nil
    local seen = {}
    for line in (out or ""):gmatch("[^\n]+") do
        local id, foc, occ, urg, mon = line:match("^(%d+)\t(%a+)\t(%a+)\t(%a+)\t(.*)$")
        if id and mon_match(opts, mon) then
            local nid = tonumber(id)
            if not seen[nid] then
                seen[nid] = true
                if foc == "true" and not active_key then active_key = nid end
                workspaces[#workspaces + 1] = {
                    key = nid,
                    id = nid,
                    name = id,
                    occupied = (occ == "true"),
                    urgent = (urg == "true"),
                    monitor = mon,
                }
            end
        end
    end
    if #workspaces == 0 and opts and opts.tags and opts.tags ~= "" then
        for _, raw in ipairs(I.parse_csv_list(opts.tags, {})) do
            local nid = tonumber(raw)
            if nid and nid >= 1 and nid <= 32 then
                workspaces[#workspaces + 1] = {
                    key = nid,
                    id = nid,
                    name = tostring(nid),
                    occupied = false,
                    urgent = false,
                }
            end
        end
    end
end

local function apply_output(backend, out, opts)
    if I.is_hypr(backend) then
        apply_hypr(out, opts)
    elseif backend == "sway" then
        apply_sway(out, opts)
    elseif backend == "niri" then
        apply_niri(out, opts)
    elseif backend == "river" then
        apply_river(out, opts)
    else
        workspaces = {}
        active_key = nil
    end
end

local function refresh(opts)
    local backend = I.resolve_backend(panel, opts, bstate)
    local cmd = refresh_cmd(backend)
    if not cmd then
        dirty = false
        workspaces = {}
        active_key = nil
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
        loaded_once = true
        apply_output(backend, out, opts)
        if pending then
            pending = false
            dirty = true
        end
    end)
    return backend
end

local function switch_ws(opts, target)
    local backend = I.resolve_backend(panel, opts, bstate)
    local cmd
    if backend == "hyprland-lua" then
        local expr = "hl.dsp.focus({ workspace = " .. I.lua_quote(target) .. " })"
        cmd = "hyprctl dispatch " .. U.shq(expr)
    elseif backend == "hyprland" then
        cmd = "hyprctl dispatch workspace " .. U.shq(target)
    elseif backend == "sway" then
        cmd = "swaymsg workspace " .. U.shq(target)
    elseif backend == "niri" then
        cmd = "niri msg action focus-workspace " .. U.shq(target)
    elseif backend == "river" then
        local mask = I.river_tag_mask(target)
        if not mask then return end
        cmd = "riverctl set-focused-tags " .. tostring(mask)
    else
        return
    end
    U.exec_async(panel, cmd, function() dirty = true end)
end

local function switch_next_empty(opts, backend)
    if I.is_hypr(backend) then
        switch_ws(opts, "empty")
    elseif backend == "sway" then
        switch_ws(opts, tostring(I.next_free_num(workspaces)))
    elseif backend == "niri" then
        for _, ws in ipairs(workspaces) do
            if (ws.windows or 0) == 0 then
                switch_ws(opts, tostring(ws.key))
                return
            end
        end
        local max_idx = 0
        for _, ws in ipairs(workspaces) do
            if ws.id and ws.id > max_idx then max_idx = ws.id end
        end
        switch_ws(opts, tostring(max_idx + 1))
    end
end

local function cycle_ws(opts, step)
    local backend = I.resolve_backend(panel, opts, bstate)
    if I.is_hypr(backend) then
        switch_ws(opts, step > 0 and "e+1" or "e-1")
        return
    end
    if dirty and not loaded_once then refresh(opts) end
    if #workspaces == 0 then
        if backend == "sway" then
            switch_ws(opts, step > 0 and "next" or "prev")
        elseif backend == "niri" then
            U.exec_async(panel,
                step > 0 and "niri msg action focus-workspace-down"
                         or "niri msg action focus-workspace-up",
                function() dirty = true end)
        end
        return
    end
    local idx = 0
    for i, ws in ipairs(workspaces) do
        if ws.key == active_key then idx = i break end
    end
    local next_idx = (idx == 0) and 1 or (((idx - 1 + step) % #workspaces) + 1)
    switch_ws(opts, tostring(workspaces[next_idx].key))
end

local function ensure_watch(backend)
    if not (panel and panel.watch) then return end
    local wcmd = I.watch_cmd(backend, "workspaces")
    if not wcmd or wcmd == watching_cmd then return end
    watching_cmd = wcmd
    if I.is_hypr(backend) then
        panel.watch(wcmd, function(line)
            if line:match("^workspace>>") or line:match("^focusedmon>>")
                or line:match("^createworkspace>>")
                or line:match("^destroyworkspace>>") or line:match("^movewindow>>") then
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
    if #workspaces == 0 then return (opts and opts.empty) or "-" end
    if opts and U.opt_bool(opts.inline_controls, false) then
        local ctrls = {}
        local limit = math.min(#workspaces, 8)
        for i = 1, limit do
            local ws = workspaces[i]
            local label = (ws.key == active_key) and ("[" .. ws.name .. "]") or ws.name
            if ws.urgent then label = label .. "!" end
            local target = tostring(ws.key)
            ctrls[i] = {
                label = label,
                side = "left",
                callback = function() switch_ws(opts, target) end,
            }
        end
        return { text = "", controls = ctrls }
    end
    local parts = {}
    for _, ws in ipairs(workspaces) do
        local label = (ws.key == active_key) and ("[" .. ws.name .. "]") or ws.name
        if ws.urgent then label = label .. "!" end
        parts[#parts + 1] = label
    end
    return table.concat(parts, " ")
end

function M.tick_ms() return 3000 end

function M.click(button, _x, _y, opts)
    if button == panel.BTN_LEFT then
        cycle_ws(opts, 1)
        return true
    end
    return false
end

function M.scroll(delta, opts)
    if delta > 0 then
        cycle_ws(opts, 1)
    elseif delta < 0 then
        cycle_ws(opts, -1)
    end
end

function M.dropdown(opts)
    local backend = refresh(opts)
    local items = {}
    for _, ws in ipairs(workspaces) do
        local mark = (ws.key == active_key) and "● " or "  "
        local suffix = ws.windows and string.format(" (%d)", ws.windows) or ""
        if ws.urgent then suffix = suffix .. " !" end
        local target = tostring(ws.key)
        items[#items + 1] = {
            label = string.format("%sWorkspace %s%s", mark, ws.name, suffix),
            callback = function() switch_ws(opts, target) end,
        }
    end
    if I.is_hypr(backend) or backend == "sway" or backend == "niri" then
        if #items > 0 then items[#items + 1] = { sep = true } end
        items[#items + 1] = {
            label = "+ Next empty workspace",
            callback = function() switch_next_empty(opts, backend) end,
        }
    elseif #items == 0 then
        items[1] = { label = "No workspaces" }
    end
    return { width = 230, title = "Workspaces", items = items }
end

return M
