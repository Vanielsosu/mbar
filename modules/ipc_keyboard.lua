-- ipc_keyboard.lua — multi-compositor keyboard layout indicator & switcher.
-- Supports: Hyprland (legacy .conf & 0.56+ Lua config), Sway, Niri, River (classic, set-only).
-- Set backend = "auto" | "hyprland" | "hyprland-lua" | "sway" | "niri" | "river".

local U = require("_util")
local I = require("_ipc")

local M = {}

local kb_name = nil
local active_keymap = ""
local active_idx = nil
local layout_list = {}

local function format_short(name)
    if not name or name == "" then return "--" end
    local paren = name:match("%(([^)]+)%)")
    if paren and paren ~= "" then return paren end
    local w = name:match("^%s*(%S+)") or name
    return w:sub(1, 2):upper()
end

local function refresh_cmd(backend)
    if I.is_hypr(backend) then
        return "hyprctl -j devices 2>/dev/null | jq -r '(.keyboards | map(select(.main == true)) | .[0] // .keyboards[0]) | [(.name // \"\"), (.active_keymap // \"\"), (.active_layout_index // \"\"), (.layout // \"\")] | @tsv' 2>/dev/null"
    elseif backend == "sway" then
        return "swaymsg -rt get_inputs 2>/dev/null | jq -r '([.[] | select(.type == \"keyboard\")] | .[0]) // empty | [(.identifier // \"\"), (.xkb_active_layout_name // \"\"), (.xkb_active_layout_index // \"\"), ((.xkb_layout_names // []) | join(\",\"))] | @tsv' 2>/dev/null"
    elseif backend == "niri" then
        return "niri msg -j keyboard-layouts 2>/dev/null | jq -r '[(.current_idx // 0), ((.names // []) | join(\"\\u001f\"))] | @tsv' 2>/dev/null"
    end
    return nil
end

local function apply_hypr(out, opts)
    if not out or out == "" then return end
    local dev, keymap, idx, csv = out:match("^([^\t]*)\t([^\t]*)\t([^\t]*)\t(.*)$")
    if opts and opts.device and opts.device ~= "" then
        kb_name = opts.device
    elseif dev and dev ~= "" then
        kb_name = dev
    end
    if keymap and keymap ~= "" then active_keymap = keymap end
    active_idx = tonumber(idx)
    layout_list = I.parse_csv_list(csv, {})
end

local function apply_sway(out, opts)
    if not out or out == "" then return end
    local dev, keymap, idx, csv = out:match("^([^\t]*)\t([^\t]*)\t([^\t]*)\t(.*)$")
    if opts and opts.device and opts.device ~= "" then
        kb_name = opts.device
    elseif dev and dev ~= "" then
        kb_name = dev
    end
    if keymap and keymap ~= "" then active_keymap = keymap end
    active_idx = tonumber(idx)
    layout_list = I.parse_csv_list(csv, {})
end

local function apply_niri(out)
    if not out or out == "" then return end
    local idx, joined = out:match("^(%d+)\t(.*)$")
    active_idx = tonumber(idx)
    layout_list = {}
    if joined and joined ~= "" then
        for name in joined:gmatch("[^\31]+") do
            layout_list[#layout_list + 1] = name
        end
    end
    if active_idx and layout_list[active_idx + 1] then
        active_keymap = layout_list[active_idx + 1]
    end
end

local function apply_output(backend, out, opts)
    if I.is_hypr(backend) then
        apply_hypr(out, opts)
    elseif backend == "sway" then
        apply_sway(out, opts)
    elseif backend == "niri" then
        apply_niri(out)
    end
end

local poller = I.make_poller(function() return panel end, {
    kind = "keyboard",
    refresh_cmd = refresh_cmd,
    on_output = apply_output,
    on_no_cmd = function(backend, opts)
        if backend == "river" then
            layout_list = I.parse_csv_list(opts and opts.layouts, {})
        else
            active_keymap = ""
            active_idx = nil
            layout_list = {}
        end
    end,
    watch_skip = function(backend) return backend == "river" end,
    on_watch_line = function(backend, line, opts, p)
        if I.is_hypr(backend) then
            local dev, layout = line:match("^activelayout>>([^,]*),(.+)$")
            if layout then
                if not opts or not opts.device or opts.device == "" or opts.device == dev then
                    if dev ~= "" then kb_name = dev end
                    active_keymap = layout
                end
            end
        elseif backend == "niri" then
            local idx = line:match('"KeyboardLayoutSwitched"%s*:%s*{%s*"idx"%s*:%s*(%d+)')
            if idx then
                local nidx = tonumber(idx)
                active_idx = nidx
                if layout_list[nidx + 1] then
                    active_keymap = layout_list[nidx + 1]
                else
                    p.mark_dirty()
                end
                return
            end
            if line:find('"KeyboardLayoutsChanged"', 1, true) then
                p.mark_dirty()
            end
        else
            p.mark_dirty()
        end
    end,
})

local function switch_layout(opts, arg)
    local backend = poller.backend(opts)
    local cmd
    if I.is_hypr(backend) then
        local dev = kb_name or "current"
        cmd = "hyprctl switchxkblayout " .. U.shq(dev) .. " " .. U.shq(arg)
    elseif backend == "sway" then
        local target = (opts and opts.device and opts.device ~= "") and opts.device or "type:keyboard"
        cmd = "swaymsg input " .. U.shq(target) .. " xkb_switch_layout " .. U.shq(arg)
    elseif backend == "niri" then
        cmd = "niri msg action switch-layout " .. U.shq(arg)
    elseif backend == "river" then
        if arg == "next" or arg == "prev" then return end
        cmd = "riverctl keyboard-layout " .. U.shq(arg)
    else
        return
    end
    U.exec_async(panel, cmd, function()
        if backend == "river" then active_keymap = arg end
        poller.mark_dirty()
    end)
end

function M.init(opts)
    poller.init(opts)
end

function M.text(opts)
    poller.refresh_if_dirty(opts)
    if active_keymap == "" then return (opts and opts.unknown) or "--" end
    if opts and opts.format == "full" then return active_keymap end
    return format_short(active_keymap)
end

function M.icon(opts)
    if opts and U.opt_bool(opts.show_icon, false) then
        return opts.icon or "keyboard"
    end
    return nil
end

function M.tick_ms() return 30000 end

function M.click(button, _x, _y, opts)
    if button == panel.BTN_LEFT then
        local backend = I.resolve_backend(panel, opts, bstate)
        if backend == "river" then return false end
        switch_layout(opts, "next")
        return true
    end
    return false
end

function M.scroll(delta, opts)
    local backend = I.resolve_backend(panel, opts, bstate)
    if backend == "river" then return end
    if delta > 0 then
        switch_layout(opts, "next")
    elseif delta < 0 then
        switch_layout(opts, "prev")
    end
end

function M.dropdown(opts)
    local backend = poller.refresh(opts)
    local items = {}
    if backend == "river" then
        for _, code in ipairs(layout_list) do
            local mark = (code == active_keymap) and "● " or "  "
            items[#items + 1] = {
                label = mark .. code,
                callback = function() switch_layout(opts, code) end,
            }
        end
        if #items == 0 then
            items[1] = { label = "No query IPC on river-classic" }
        end
        return { width = 220, title = "Keyboard layout", items = items }
    end
    for i, code in ipairs(layout_list) do
        local idx = i - 1
        local mark = (active_idx == idx) and "● " or "  "
        items[#items + 1] = {
            label = string.format("%s%d. %s", mark, i, code),
            callback = function() switch_layout(opts, tostring(idx)) end,
        }
    end
    if #items == 0 then
        items[1] = {
            label = "Next layout (" .. (active_keymap ~= "" and active_keymap or "--") .. ")",
            callback = function() switch_layout(opts, "next") end,
        }
    end
    return { width = 210, title = "Keyboard layout", items = items }
end

return M
