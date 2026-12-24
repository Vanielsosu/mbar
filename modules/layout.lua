-- layout.lua — per-tag MangoWM layout switcher for mbar.
--
-- Purely event-driven via StateBus (`mbar.subscribe("monitors", ...)`) and
-- native C IPC bindings (`panel.active_layout` / `panel.monitors`) — zero
-- subprocesses and zero polling.
--
-- Controls:
--   - Left click:  cycle to the next layout on the current tag
--   - Scroll:      cycle forward / backward through layouts on the current tag
--   - Right click: open drop-down menu to pick any layout for the current tag
--
-- Optional [widget.lua.layout] settings in config.toml:
--   layouts   = "tile,scroller,monocle,grid,deck,dwindle,fair"
--   monitor   = "DP-1"          -- default: currently focused monitor
--   show_icon = true            -- per-layout icon before the name
--   icon_only = true            -- icon only (no text; implies show_icon)

local U = require("_util")

local M = {}

local LAYOUT_ICONS = {
    tile     = "layout-tile",
    scroller = "layout-scroller",
    monocle  = "layout-monocle",
    grid     = "layout-grid",
    deck     = "layout-deck",
    dwindle  = "layout-dwindle",
    fair     = "layout-fair",
}

local DEFAULT_LAYOUTS = {
    "tile",
    "scroller",
    "monocle",
    "grid",
    "deck",
    "dwindle",
    "fair",
}

local SYMBOL_NAMES = {
    T  = "tile",
    S  = "scroller",
    M  = "monocle",
    G  = "grid",
    K  = "deck",
    D  = "deck",
    DW = "dwindle",
    F  = "fair",
}

local state = {
    last_layout = nil,
    dirty = false,
}

local queried_layouts = false

local function parse_layouts(opts)
    local raw = opts and opts.layouts
    if not raw or raw == "" then
        return DEFAULT_LAYOUTS
    end
    local list = {}
    for item in raw:gmatch("[^,]+") do
        local trimmed = U.trim(item)
        if trimmed ~= "" then
            list[#list + 1] = trimmed
        end
    end
    return (#list > 0) and list or DEFAULT_LAYOUTS
end

-- Map MangoWM layout symbols ("DW", "F", ...) to full names ("dwindle",
-- "fair", ...). Falls back to one lazy `get layouts` lookup for unknown
-- symbols, or to the symbol itself when unknown.
local function resolve_symbol(sym)
    if not sym or sym == "" then return nil end
    if SYMBOL_NAMES[sym] then return SYMBOL_NAMES[sym] end
    if not queried_layouts and panel and panel.query then
        local json = panel.query("get layouts")
        if json and json ~= "" then
            queried_layouts = true
            for obj in json:gmatch("{[^{}]-}") do
                local s = obj:match('"symbol"%s*:%s*"([^"]*)"')
                local n = obj:match('"name"%s*:%s*"([^"]*)"')
                if s and s ~= "" and n and n ~= "" then
                    SYMBOL_NAMES[s] = n
                end
            end
        end
    end
    return SYMBOL_NAMES[sym] or sym
end

-- Read the active tag's layout name and index from the native C monitor state.
local function query_current_tag(opts)
    local mon_name = opts and opts.monitor
    if mon_name == "" then mon_name = nil end

    if panel and panel.active_layout then
        local sym, tag_idx = panel.active_layout(mon_name)
        if sym and sym ~= "" then
            return resolve_symbol(sym), tag_idx
        end
    end

    if panel and panel.monitors then
        local mons = panel.monitors()
        if type(mons) == "table" and #mons > 0 then
            local chosen = nil
            for _, m in ipairs(mons) do
                if mon_name then
                    if m.name == mon_name then chosen = m; break end
                elseif m.is_active then
                    chosen = m; break
                end
            end
            chosen = chosen or mons[1]
            local sym, tag_idx = nil, nil
            if type(chosen.tags) == "table" then
                for _, t in ipairs(chosen.tags) do
                    if t.is_active then
                        sym = t.layout
                        tag_idx = t.index
                        break
                    end
                end
            end
            if not sym or sym == "" then sym = chosen.layout_symbol end
            if sym and sym ~= "" then
                return resolve_symbol(sym), tag_idx
            end
        end
    end

    return nil, nil
end

local function set_layout(name)
    if not name or name == "" then return false end
    return panel.dispatch("setlayout," .. name)
end

local function cycle_layout(opts, step)
    local layouts = parse_layouts(opts)
    local current = query_current_tag(opts)
    local cur_idx = 0
    for i, name in ipairs(layouts) do
        if name == current then
            cur_idx = i
            break
        end
    end
    local next_idx
    if cur_idx == 0 then
        next_idx = (step > 0) and 1 or #layouts
    else
        next_idx = ((cur_idx - 1 + step) % #layouts) + 1
    end
    return set_layout(layouts[next_idx])
end

function M.init(_opts)
    if mbar and mbar.subscribe then
        mbar.subscribe("monitors", function()
            state.dirty = true
        end)
    end
end

function M.text(opts)
    opts = opts or {}
    state.dirty = false
    local layout = query_current_tag(opts)
    state.last_layout = layout
    if U.opt_bool(opts.icon_only, false) then
        return ""
    end
    return layout or "?"
end

function M.icon(opts)
    opts = opts or {}
    local icon_only = U.opt_bool(opts.icon_only, false)
    local show_icon = U.opt_bool(opts.show_icon, false)
    if not icon_only and not show_icon then return nil end
    if opts.icon and opts.icon ~= "" then return opts.icon end
    local layout = (not state.dirty and state.last_layout) or query_current_tag(opts)
    return (layout and LAYOUT_ICONS[layout]) or "layout"
end

function M.tick_ms()
    return 0
end

function M.click(button, _x, _y, opts)
    local left = (panel and panel.BTN_LEFT) or 0x110
    if button == left or button == 1 then
        return cycle_layout(opts, 1)
    end
    return false
end

function M.scroll(delta, opts)
    if delta > 0 then
        return cycle_layout(opts, 1)
    elseif delta < 0 then
        return cycle_layout(opts, -1)
    end
    return false
end

function M.dropdown(opts)
    local layouts = parse_layouts(opts)
    local current, tag_idx = query_current_tag(opts)
    local title = tag_idx and ("Layout — tag " .. tostring(tag_idx)) or "Layout"

    local items = {}
    for _, name in ipairs(layouts) do
        local marker = (name == current) and "● " or "  "
        items[#items + 1] = {
            label = marker .. name,
            icon = LAYOUT_ICONS[name] or "layout",
            callback = function()
                set_layout(name)
            end,
        }
    end

    return {
        width = 180,
        title = title,
        items = items,
    }
end

return M
