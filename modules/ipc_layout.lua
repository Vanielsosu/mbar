-- ipc_layout.lua — multi-compositor window layout switcher via custom IPC.
-- Supports: Hyprland (legacy .conf & 0.56+ Lua config), Sway, Niri, River (classic).
-- Set backend = "auto" | "hyprland" | "hyprland-lua" | "sway" | "niri" | "river".

local U = require("_util")
local I = require("_ipc")

local M = {}

local LAYOUT_ICONS = {
    dwindle = "layout-dwindle",
    master = "layout-tile",
    scrolling = "layout-scroller",
    splith = "layout-tile",
    splitv = "layout-tile",
    tabbed = "layout-monocle",
    stacking = "layout-monocle",
    stacked = "layout-monocle",
    left = "layout-tile",
    right = "layout-tile",
    top = "layout-tile",
    bottom = "layout-tile",
}

local DEFAULT_LAYOUTS = {
    hyprland = { "dwindle", "master" },
    ["hyprland-lua"] = { "dwindle", "master" },
    sway = { "splith", "splitv", "tabbed", "stacking" },
    river = { "left", "right", "top", "bottom" },
}

local current = nil          -- displayed/active layout name
local river_layout = nil     -- generator name reported by river-bedload (e.g. "rivertile")
local river_location = nil   -- last main-location sent to rivertile (cannot be queried)

local function layouts_for(backend, opts)
    local fb = DEFAULT_LAYOUTS[backend] or { "dwindle", "master" }
    return I.parse_csv_list(opts and opts.layouts, fb)
end

local function refresh_cmd(backend)
    if backend == "hyprland-lua" then
        return "hyprctl -j getoption general.layout 2>/dev/null | jq -r '.str // empty' 2>/dev/null"
    elseif backend == "hyprland" then
        return "hyprctl -j getoption general:layout 2>/dev/null | jq -r '.str // empty' 2>/dev/null"
    elseif backend == "sway" then
        -- Read the parent container's layout for the focused window (falling back
        -- to the focused workspace layout), because Sway applies `layout toggle`
        -- on the focused container rather than always on the workspace node.
        return [[swaymsg -rt get_tree 2>/dev/null | jq -r '
first(
  (.. | objects | select((.nodes // [] | any(.focused? == true))) | .layout),
  (.. | objects | select(.type? == "workspace" and .name != "__i3_scratch" and (.focused? == true or (.. | objects | .focused? == true))) | .layout)
) // empty' 2>/dev/null]]
    elseif backend == "river" then
        return "river-bedload -print layout -minified 2>/dev/null | jq -r '.[0].layout // empty' 2>/dev/null"
    end
    return nil
end

local function apply_output(backend, out, opts)
    out = U.trim(out or "")
    if backend == "sway" then
        if out ~= "" then current = I.normalize_sway_layout(out) end
    elseif backend == "river" then
        if out ~= "" then
            river_layout = out
        elseif not river_layout then
            river_layout = (opts and opts.label and opts.label ~= "") and opts.label or "rivertile"
        end
        current = river_layout
    elseif out ~= "" then
        current = out
    end
end

local poller = I.make_poller(function() return panel end, {
    kind = "layout",
    refresh_cmd = refresh_cmd,
    on_output = apply_output,
    on_no_cmd = function(backend, opts)
        if backend == "niri" then
            current = (opts and opts.label and opts.label ~= "") and opts.label or "scroll"
        else
            current = nil
        end
    end,
    watch_skip = function(backend) return backend == "niri" end,
    on_watch_line = function(backend, line, _opts, p)
        if I.is_hypr(backend) then
            if line:match("^configreloaded>>") then p.mark_dirty() end
        else
            p.mark_dirty()
        end
    end,
})

local function active_choice(backend)
    if backend == "river" then return river_location end
    return current
end

local function set_layout(backend, name)
    local cmd
    if backend == "hyprland-lua" then
        local expr = "hl.config({ general = { layout = " .. I.lua_quote(name) .. " } })"
        cmd = "hyprctl eval " .. U.shq(expr)
    elseif backend == "hyprland" then
        cmd = "hyprctl keyword general:layout " .. U.shq(name)
    elseif backend == "sway" then
        cmd = "swaymsg layout " .. U.shq(name)
    elseif backend == "river" then
        cmd = "riverctl send-layout-cmd rivertile " .. U.shq("main-location " .. name)
    else
        return
    end
    U.exec_async(panel, cmd, function()
        if backend == "river" then
            river_location = name
        else
            current = name
        end
        poller.mark_dirty()
    end)
end

local function cycle(opts, step)
    local backend = poller.backend(opts)
    if backend == "niri" then
        local cmd = (step > 0) and "niri msg action switch-preset-column-width"
                               or  "niri msg action switch-preset-column-width-back"
        U.exec_async(panel, cmd, function() poller.mark_dirty() end)
        return
    end
    if not backend then return end
    local list = layouts_for(backend, opts)
    local cur = active_choice(backend)
    local idx = 0
    for i, name in ipairs(list) do
        if name == cur then idx = i break end
    end
    local next_idx = (idx == 0) and ((step > 0) and 1 or #list)
                                or (((idx - 1 + step) % #list) + 1)
    set_layout(backend, list[next_idx])
end

function M.init(opts)
    poller.init(opts)
end

function M.text(opts)
    poller.refresh_if_dirty(opts)
    if opts and U.opt_bool(opts.icon_only, false) then return "" end
    return current or "?"
end

function M.icon(opts)
    if not opts or (not U.opt_bool(opts.show_icon, false) and not U.opt_bool(opts.icon_only, false)) then
        return nil
    end
    local key = river_location or current
    return (key and LAYOUT_ICONS[key]) or "layout"
end

function M.tick_ms() return 30000 end

function M.click(button, _x, _y, opts)
    if button == panel.BTN_LEFT then
        cycle(opts, 1)
        return true
    end
    return false
end

function M.scroll(delta, opts)
    if delta ~= 0 then cycle(opts, delta > 0 and 1 or -1) end
end

function M.dropdown(opts)
    local backend = poller.refresh(opts)
    if backend == "niri" then
        return {
            width = 210,
            title = "Column width",
            items = {
                {
                    label = "Next preset width",
                    icon = "layout-scroller",
                    callback = function()
                        U.exec_async(panel, "niri msg action switch-preset-column-width", function() dirty = true end)
                    end,
                },
                {
                    label = "Previous preset width",
                    icon = "layout-scroller",
                    callback = function()
                        U.exec_async(panel, "niri msg action switch-preset-column-width-back", function() dirty = true end)
                    end,
                },
            },
        }
    end
    local list = layouts_for(backend, opts)
    local cur = active_choice(backend)
    local items = {}
    for _, name in ipairs(list) do
        local mark = (name == cur) and "● " or "  "
        items[#items + 1] = {
            label = mark .. name,
            icon = LAYOUT_ICONS[name] or "layout",
            callback = function() set_layout(backend, name) end,
        }
    end
    return { width = 180, title = "Layout", items = items }
end

return M
