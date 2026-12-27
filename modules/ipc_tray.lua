-- ipc_tray.lua — custom IPC / D-Bus StatusNotifier tray widget in Lua.
-- Queries org.kde.StatusNotifierWatcher over the session D-Bus via `gdbus`,
-- or plugs into any custom daemon via opts.list_cmd / opts.watch_cmd / opts.activate_cmd.

local U = require("_util")

local M = {}

local items_cache = {}
local dirty = true
local inflight = false
local pending = false
local gen = 0

local function parse_gvariant_str(out)
    if not out then return nil end
    -- GVariant wraps strings in '...' normally, or "..." when the string
    -- contains an apostrophe.
    local q, val = out:match("<(['\"])(.-)%1>")
    if q then return val end
    return out:match("'([^']+)'") or out:match('"([^"]+)"')
end

local function finish_refresh(my_gen, next_items)
    if my_gen ~= gen then return end
    items_cache = next_items
    inflight = false
    if pending then
        pending = false
        dirty = true
    end
end

local function fetch_sni_titles_async(my_gen, entries, idx, acc)
    if my_gen ~= gen then return end
    if idx > #entries then
        finish_refresh(my_gen, acc)
        return
    end
    local entry = entries[idx]
    local bus, path = entry:match("^([^/]+)(/.+)$")
    if not bus then
        bus, path = entry, "/StatusNotifierItem"
    end
    local title_cmd =
        "gdbus call --session --dest " .. U.shq(bus)
        .. " --object-path " .. U.shq(path)
        .. " --method org.freedesktop.DBus.Properties.Get "
        .. "org.kde.StatusNotifierItem Title 2>/dev/null"
    U.exec_async(panel, title_cmd, function(out)
        if my_gen ~= gen then return end
        local title = parse_gvariant_str(out)
        if title and title ~= "" then
            acc[#acc + 1] = { id = entry, bus = bus, path = path, label = title }
            fetch_sni_titles_async(my_gen, entries, idx + 1, acc)
            return
        end
        local id_cmd =
            "gdbus call --session --dest " .. U.shq(bus)
            .. " --object-path " .. U.shq(path)
            .. " --method org.freedesktop.DBus.Properties.Get "
            .. "org.kde.StatusNotifierItem Id 2>/dev/null"
        U.exec_async(panel, id_cmd, function(id_out)
            if my_gen ~= gen then return end
            local id = parse_gvariant_str(id_out)
            acc[#acc + 1] = {
                id = entry,
                bus = bus,
                path = path,
                label = (id and id ~= "" and id) or bus,
            }
            fetch_sni_titles_async(my_gen, entries, idx + 1, acc)
        end)
    end)
end

local function fetch_items(opts)
    if inflight then
        pending = true
        return
    end
    dirty = false
    inflight = true
    gen = gen + 1
    local my_gen = gen

    -- Custom IPC override: opts.list_cmd prints "id<TAB>label" per line.
    if opts and opts.list_cmd and opts.list_cmd ~= "" then
        U.exec_async(panel, opts.list_cmd, function(out)
            local next_items = {}
            for line in (out or ""):gmatch("[^\n]+") do
                local id, label = line:match("^([^\t]+)\t(.+)$")
                if id then
                    next_items[#next_items + 1] = { id = id, label = label }
                end
            end
            finish_refresh(my_gen, next_items)
        end)
        return
    end

    -- Default: query org.kde.StatusNotifierWatcher over the session D-Bus.
    local list_cmd =
        "gdbus call --session --dest org.kde.StatusNotifierWatcher "
        .. "--object-path /StatusNotifierWatcher "
        .. "--method org.freedesktop.DBus.Properties.Get "
        .. "org.kde.StatusNotifierWatcher RegisteredStatusNotifierItems 2>/dev/null"
    U.exec_async(panel, list_cmd, function(raw)
        if my_gen ~= gen then return end
        local entries = {}
        for entry in (raw or ""):gmatch("'([^']+)'") do
            entries[#entries + 1] = entry
        end
        if #entries == 0 then
            finish_refresh(my_gen, {})
            return
        end
        fetch_sni_titles_async(my_gen, entries, 1, {})
    end)
end

local function activate_item(it, opts)
    if opts and opts.activate_cmd and opts.activate_cmd ~= "" then
        U.exec_async(panel, opts.activate_cmd .. " " .. U.shq(it.id), function()
            dirty = true
        end)
        return
    end
    if not it.bus or not it.path then return end
    U.exec_async(
        panel,
        "gdbus call --session --dest " .. U.shq(it.bus)
        .. " --object-path " .. U.shq(it.path)
        .. " --method org.kde.StatusNotifierItem.Activate 0 0 2>/dev/null",
        function() dirty = true end
    )
end

function M.init(opts)
    gen = gen + 1
    inflight = false
    pending = false
    fetch_items(opts)
    if panel and panel.watch then
        local watch_cmd = (opts and opts.watch_cmd and opts.watch_cmd ~= "")
            and opts.watch_cmd
            or "gdbus monitor --session --dest org.kde.StatusNotifierWatcher --object-path /StatusNotifierWatcher 2>/dev/null"
        panel.watch(watch_cmd, function(_line)
            dirty = true
        end)
    end
end

function M.text(opts)
    if dirty then fetch_items(opts) end
    if #items_cache == 0 then return (opts and opts.empty) or "tray 0" end
    return string.format("tray %d", #items_cache)
end

function M.icon(opts)
    if opts and U.opt_bool(opts.show_icon, false) then
        return opts.icon or "app"
    end
    return nil
end

function M.tick_ms() return 5000 end

function M.dropdown(opts)
    fetch_items(opts)
    local rows = {}
    for _, it in ipairs(items_cache) do
        local item = it
        rows[#rows + 1] = {
            label = item.label,
            callback = function() activate_item(item, opts) end,
        }
    end
    if #rows == 0 then
        rows[1] = { label = "No tray items" }
    end
    return { width = 240, title = "Tray", items = rows }
end

return M
