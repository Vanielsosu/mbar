-- layout.lua — per-tag MangoWM layout switcher for mbar.
--
-- Shows the active layout of the current tag and switches layouts on the
-- current tag only (via MangoWM's `setlayout` IPC command).
--
-- Controls:
--   - Left click:  cycle to the next layout on the current tag
--   - Scroll:      cycle forward / backward through layouts on the current tag
--   - Right click: open drop-down menu to pick any layout for the current tag
--
-- Optional [widget.lua.layout] settings in config.toml:
--   layouts  = "tile,scroller,monocle,grid,deck,dwindle,fair"
--   monitor  = "DP-1"          -- default: currently focused monitor
--   show_icon = true           -- per-layout icon before the name
--   icon_only = true           -- icon only (no text; implies show_icon)

local M = {}

-- Per-layout icons (icons/layout-<name>.png); unknown names fall back to the
-- generic icons/layout.png. `icon = "..."` in the widget options overrides.
local LAYOUT_ICONS = {
    tile = "layout-tile",
    scroller = "layout-scroller",
    monocle = "layout-monocle",
    grid = "layout-grid",
    deck = "layout-deck",
    dwindle = "layout-dwindle",
    fair = "layout-fair",
}

local state = { last_layout = nil }

local DEFAULT_LAYOUTS = {
    "tile",
    "scroller",
    "monocle",
    "grid",
    "deck",
    "dwindle",
    "fair",
}

local function parse_layouts(opts)
    local raw = opts and opts.layouts
    if not raw or raw == "" then
        return DEFAULT_LAYOUTS
    end
    local list = {}
    for item in raw:gmatch("[^,]+") do
        local trimmed = item:match("^%s*(.-)%s*$")
        if trimmed ~= "" then
            list[#list + 1] = trimmed
        end
    end
    return (#list > 0) and list or DEFAULT_LAYOUTS
end

-- Extract the balanced JSON object/array starting at `pos` in `s`.
local function extract_balanced(s, pos, open_ch, close_ch)
    local depth = 0
    local in_str = false
    local esc = false
    for i = pos, #s do
        local c = s:sub(i, i)
        if in_str then
            if esc then
                esc = false
            elseif c == "\\" then
                esc = true
            elseif c == '"' then
                in_str = false
            end
        else
            if c == '"' then
                in_str = true
            elseif c == open_ch then
                depth = depth + 1
            elseif c == close_ch then
                depth = depth - 1
                if depth == 0 then
                    return s:sub(pos, i), i + 1
                end
            end
        end
    end
    return nil, #s + 1
end

-- Map MangoWM layout symbols ("DW", "F", ...) to layout names ("dwindle",
-- "fair", ...) using `get layouts`. The map is cached once it is non-empty;
-- an empty/failed query is retried on the next call.
local layout_names

local function get_layout_names()
    if layout_names and next(layout_names) then
        return layout_names
    end
    local map = {}
    local json = panel and panel.query and panel.query("get layouts")
    if json and json ~= "" then
        local arr_start = json:find('"layouts"%s*:%s*%[')
        local pos = 1
        if arr_start then
            pos = (json:find("%[", arr_start) or 0) + 1
        end
        while pos <= #json do
            local obj_start = json:find("{", pos)
            if not obj_start then break end
            local obj, next_pos = extract_balanced(json, obj_start, "{", "}")
            if not obj then break end
            pos = next_pos
            local symbol = obj:match('"symbol"%s*:%s*"([^"]*)"')
            local name = obj:match('"name"%s*:%s*"([^"]*)"')
            if symbol and symbol ~= "" and name and name ~= "" then
                map[symbol] = name
            end
        end
    end
    if next(map) then
        layout_names = map
    end
    return map
end

-- Parse the active tag's layout and index from `get all-monitors` JSON.
local function query_current_tag(opts)
    local json = panel and panel.query and panel.query("get all-monitors")
    if not json or json == "" then
        return nil, nil
    end

    local mon_arr_start = json:find('"monitors"%s*:%s*%[')
    if not mon_arr_start then
        return nil, nil
    end
    local bracket = json:find("%[", mon_arr_start)
    local mon_arr = extract_balanced(json, bracket, "[", "]")
    if not mon_arr then
        return nil, nil
    end

    local target_mon = opts and opts.monitor
    local chosen_mon = nil
    local first_mon = nil

    local pos = 2
    while pos < #mon_arr do
        local obj_start = mon_arr:find("{", pos)
        if not obj_start then break end
        local mon_obj, next_pos = extract_balanced(mon_arr, obj_start, "{", "}")
        if not mon_obj then break end
        pos = next_pos

        if not first_mon then
            first_mon = mon_obj
        end

        local name = mon_obj:match('"name"%s*:%s*"([^"]*)"')
        local is_active = mon_obj:match('"active"%s*:%s*true') ~= nil

        if target_mon and target_mon ~= "" then
            if name == target_mon then
                chosen_mon = mon_obj
                break
            end
        elseif is_active then
            chosen_mon = mon_obj
            break
        end
    end

    chosen_mon = chosen_mon or first_mon
    if not chosen_mon then
        return nil, nil
    end

    -- Inspect the monitor's tags array for the currently active tag.
    local tag_layout, tag_idx
    local tags_key = chosen_mon:find('"tags"%s*:%s*%[')
    if tags_key then
        local t_bracket = chosen_mon:find("%[", tags_key)
        local tags_arr = extract_balanced(chosen_mon, t_bracket, "[", "]")
        if tags_arr then
            local tpos = 2
            while tpos < #tags_arr do
                local t_start = tags_arr:find("{", tpos)
                if not t_start then break end
                local tag_obj, t_next = extract_balanced(tags_arr, t_start, "{", "}")
                if not tag_obj then break end
                tpos = t_next

                if tag_obj:match('"is_active"%s*:%s*true') then
                    tag_layout = tag_obj:match('"layout"%s*:%s*"([^"]*)"')
                    tag_idx = tonumber(tag_obj:match('"index"%s*:%s*(%d+)'))
                    break
                end
            end
        end
    end

    -- The JSON reports a short symbol (e.g. "DW"); the drop-down and the
    -- cycle list use full names ("dwindle"). Fall back to the symbol when
    -- the layout is unknown to `get layouts`.
    local symbol = tag_layout
    if not symbol or symbol == "" then
        symbol = chosen_mon:match('"layout_symbol"%s*:%s*"([^"]*)"')
    end
    local layout = nil
    if symbol and symbol ~= "" then
        layout = get_layout_names()[symbol] or symbol
    end
    return layout, tag_idx
end

local function set_layout(name)
    if not name or name == "" then
        return false
    end
    -- MangoWM dispatches arguments comma-separated: `setlayout,<name>`.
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

-- MangoWM's `mmsg watch all-monitors` makes the widget refresh as soon as the
-- active tag or layout changes, instead of waiting for the next tick.
-- panel.watch() runs its argument through /bin/sh, so the `mmsg` prefix is
-- required (unlike panel.query(), which runs mmsg itself).
function M.init(opts)
    if panel and panel.watch then
        panel.watch("mmsg watch all-monitors", function(_line) end)
    end
end

function M.text(opts)
    local layout = query_current_tag(opts)
    state.last_layout = layout
    if opts and opts.icon_only then
        return ""
    end
    return layout or "?"
end

function M.icon(opts)
    opts = opts or {}
    if not opts.icon_only and not opts.show_icon then return nil end
    if opts.icon then return opts.icon end
    local layout = state.last_layout or query_current_tag(opts)
    return (layout and LAYOUT_ICONS[layout]) or "layout"
end

function M.tick_ms()
    return 300
end

function M.click(button, _x, _y, opts)
    local left = (panel and panel.BTN_LEFT) or 0x110
    if button == left or button == 1 then
        return cycle_layout(opts, 1)
    end
    -- Right-click (panel.BTN_RIGHT) returns false so mbar opens M.dropdown().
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
