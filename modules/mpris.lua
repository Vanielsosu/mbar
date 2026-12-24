-- mpris.lua — MPRIS media player widget (playerctl preferred, gdbus fallback).
-- Events: `playerctl -F status` drives coalesced async refreshes via
-- `panel.exec_async`, so M.text() and M.icon() read cached state with zero
-- blocking forks. Active player selection prefers Playing > Paused and honours
-- opts.player / dropdown-selected player.
-- Requires: playerctl OR gdbus (glib2) + a session D-Bus with MPRIS players.

local U = require("_util")

local M = {}

local BUS      = "org.mpris.MediaPlayer2."
local BUS_PAT  = BUS:gsub("%.", "%%.")
local OBJ      = "/org/mpris/MediaPlayer2"
local IFACE    = "org.mpris.MediaPlayer2.Player"
local STALE_MS = 12000

local GDBUS_METHODS = {
    ["play-pause"] = "PlayPause",
    play           = "Play",
    pause          = "Pause",
    next           = "Next",
    previous       = "Previous",
    stop           = "Stop",
}

local state = {
    player          = nil,
    status          = nil,
    title           = nil,
    artist          = nil,
    initialized     = false,
    inflight        = false,
    pending_refresh = false,
    pending_opts    = nil,
    last_opts       = nil,
    last_opt_player = nil,
    last_refresh_ms = nil,
    waiters         = {},
}

local function now_ms()
    return (panel and panel.now) and panel.now() or 0
end

local function is_stale()
    if not state.last_refresh_ms then return true end
    local elapsed = now_ms() - state.last_refresh_ms
    return elapsed < 0 or elapsed >= STALE_MS
end

local function strip_bus(p)
    if not p then return nil end
    return (p:gsub("^" .. BUS_PAT, ""))
end

local function display_name(p)
    if not p then return "no player" end
    local n = strip_bus(p)
    return (n ~= "" and n) or p
end

local function gdbus_get_cmd(busname, prop)
    return "gdbus call --session --dest " .. U.shq(busname) ..
        " --object-path " .. OBJ ..
        " --method org.freedesktop.DBus.Properties.Get " .. IFACE .. " " ..
        prop .. " 2>/dev/null"
end

local GDBUS_LIST_CMD =
    "gdbus call --session --dest org.freedesktop.DBus " ..
    "--object-path /org/freedesktop/DBus " ..
    "--method org.freedesktop.DBus.ListNames 2>/dev/null"

local function parse_gdbus_status(out)
    if not out then return nil end
    return out:match("'(Playing)'") or out:match("'(Paused)'")
        or out:match("'(Stopped)'")
end

local function unescape(s)
    return (s:gsub("\\'", "'"):gsub('\\"', '"'):gsub("\\\\", "\\"))
end

local function parse_gdbus_title(out)
    if not out then return nil end
    local t = out:match("'xesam:title':%s*<'([^']*)'>")
    if not t then return nil end
    t = unescape(t)
    return t ~= "" and t or nil
end

local function parse_gdbus_artist(out)
    if not out then return nil end
    local a = out:match("'xesam:artist':%s*<%['([^']*)'")
    if not a then return nil end
    a = unescape(a)
    return a ~= "" and a or nil
end

local function parse_playerctl_list(out)
    if not out or out == "" then return nil end
    local list = {}
    for line in out:gmatch("[^\r\n]+") do
        local name = U.trim(line)
        if name ~= "" then list[#list + 1] = name end
    end
    return (#list > 0) and list or nil
end

local function parse_gdbus_list(out)
    local list = {}
    if not out or out == "" then return list end
    for name in out:gmatch("(" .. BUS_PAT .. "[%w%._%-]+)") do
        list[#list + 1] = name
    end
    return list
end

local function order_candidates(preferred, list)
    local out, seen = {}, {}
    if preferred then
        local p = strip_bus(preferred)
        for _, name in ipairs(list) do
            if not seen[name] and strip_bus(name) == p then
                out[#out + 1] = name
                seen[name] = true
            end
        end
    end
    for _, name in ipairs(list) do
        if not seen[name] then
            out[#out + 1] = name
            seen[name] = true
        end
    end
    return out
end

local refresh_async

local function finish_refresh(player, status, title, artist)
    state.player = player
    state.status = status
    state.title = title
    state.artist = artist
    state.initialized = true
    state.last_refresh_ms = now_ms()
    state.inflight = false

    local waiters = state.waiters
    state.waiters = {}
    for _, fn in ipairs(waiters) do fn() end

    if state.pending_refresh then
        local next_opts = state.pending_opts
        state.pending_refresh = false
        state.pending_opts = nil
        refresh_async(next_opts)
    end
end

-- Async gdbus fallback: scan bus names (Playing > Paused), then fetch Metadata.
local function refresh_gdbus_async(preferred, explicit_player)
    U.exec_async(panel, GDBUS_LIST_CMD, function(list_out)
        local bus_list = parse_gdbus_list(list_out)
        local candidates = order_candidates(preferred, bus_list)
        local paused_fallback = nil

        local function scan(i)
            if i > #candidates then
                if paused_fallback then
                    U.exec_async(panel, gdbus_get_cmd(paused_fallback, "Metadata"), function(meta)
                        finish_refresh(paused_fallback, "Paused",
                                       parse_gdbus_title(meta), parse_gdbus_artist(meta))
                    end)
                elseif #bus_list > 0 then
                    finish_refresh(preferred or bus_list[1], "Stopped", nil, nil)
                elseif explicit_player then
                    finish_refresh(explicit_player, "Stopped", nil, nil)
                else
                    finish_refresh(nil, nil, nil, nil)
                end
                return
            end
            local busname = candidates[i]
            U.exec_async(panel, gdbus_get_cmd(busname, "PlaybackStatus"), function(st_out)
                local st = parse_gdbus_status(st_out)
                if st == "Playing" then
                    U.exec_async(panel, gdbus_get_cmd(busname, "Metadata"), function(meta)
                        finish_refresh(busname, "Playing",
                                       parse_gdbus_title(meta), parse_gdbus_artist(meta))
                    end)
                else
                    if st == "Paused" and not paused_fallback then
                        paused_fallback = busname
                    end
                    scan(i + 1)
                end
            end)
        end

        scan(1)
    end)
end

-- Async playerctl path (preferred) with gdbus fallback when playerctl returns
-- no players. Coalesces concurrent requests via inflight/pending_refresh.
refresh_async = function(opts, on_done)
    opts = opts or state.last_opts or {}
    if on_done then
        state.waiters[#state.waiters + 1] = on_done
    end
    if state.inflight then
        state.pending_refresh = true
        state.pending_opts = opts
        return
    end
    state.inflight = true
    local explicit_player = opts.player
    local preferred = explicit_player or state.player

    U.exec_async(panel, "playerctl -l 2>/dev/null", function(list_out)
        local pc_list = parse_playerctl_list(list_out)
        if not pc_list then
            refresh_gdbus_async(preferred, explicit_player)
            return
        end

        local candidates = order_candidates(preferred, pc_list)
        local paused_fallback = nil

        local function fetch_meta(chosen, chosen_status)
            U.exec_async(panel,
                "playerctl -p " .. U.shq(chosen) .. " metadata --format " ..
                U.shq("{{title}}|{{artist}}") .. " 2>/dev/null",
                function(meta)
                    local title, artist = (meta or ""):match("^([^|]*)|(.*)$")
                    if title and title ~= "" then
                        if not artist or artist == "" then artist = nil end
                    else
                        title, artist = nil, nil
                    end
                    finish_refresh(chosen, chosen_status, title, artist)
                end)
        end

        local function scan(i)
            if i > #candidates then
                if paused_fallback then
                    fetch_meta(paused_fallback, "Paused")
                else
                    local fallback_player = preferred and strip_bus(preferred) or pc_list[1]
                    finish_refresh(fallback_player, "Stopped", nil, nil)
                end
                return
            end
            local name = candidates[i]
            U.exec_async(panel,
                "playerctl -p " .. U.shq(name) .. " status 2>/dev/null",
                function(st_out)
                    local status = (st_out or ""):match("(Playing)") or (st_out or ""):match("(Paused)")
                    if status == "Playing" then
                        fetch_meta(name, "Playing")
                    else
                        if status == "Paused" and not paused_fallback then
                            paused_fallback = name
                        end
                        scan(i + 1)
                    end
                end)
        end

        scan(1)
    end)
end

local function control_cmd(player, action)
    if not player then return nil end
    if not player:find("^org%.") then
        return "playerctl -p " .. U.shq(player) .. " " .. action .. " 2>/dev/null"
    end
    local method = GDBUS_METHODS[action]
    if not method then return nil end
    return "gdbus call --session --dest " .. U.shq(player) ..
        " --object-path " .. OBJ .. " --method " .. IFACE .. "." ..
        method .. " 2>/dev/null"
end

local function control_async(action, opts)
    local function send()
        local cmd = control_cmd(state.player, action)
        if not cmd then return end
        U.exec_async(panel, cmd, function()
            refresh_async(opts)
        end)
    end
    if state.player then
        send()
    else
        refresh_async(opts, send)
    end
end

function M.text(opts)
    opts = opts or {}
    state.last_opts = opts
    local opt_player = opts.player
    local player_changed = (opt_player ~= nil and opt_player ~= state.last_opt_player)
    if player_changed then
        state.last_opt_player = opt_player
    end
    if not state.inflight and (not state.initialized or player_changed or is_stale()) then
        refresh_async(opts)
    end
    if state.status == nil or state.status == "Stopped" or not state.title then
        return opts.label or "Nothing playing"
    end
    local s = state.title
    if state.artist then s = s .. " — " .. state.artist end
    return U.truncate_utf8(s, opts.max_chars or 28, true)
end

function M.icon(opts)
    opts = opts or {}
    if not U.opt_bool(opts.show_icon, false) then return nil end
    if state.status == "Playing" then
        return opts.icon_play or opts.icon or "play"
    elseif state.status == "Paused" then
        return opts.icon_pause or opts.icon or "pause"
    end
    return nil
end

function M.tick_ms()
    return 15000
end

function M.on_event(_line)
    refresh_async(state.last_opts)
end

function M.init(opts)
    state.last_opts = opts or {}
    if panel and panel.watch then
        panel.watch("playerctl -F status", function(line) M.on_event(line) end)
    end
    refresh_async(state.last_opts)
end

function M.click(button, _x, _y, opts)
    opts = opts or {}
    if button == 0x110 or button == 1 then
        control_async("play-pause", opts)
        return true
    end
    return false
end

function M.scroll(delta, opts)
    opts = opts or {}
    if delta > 0 then
        control_async("next", opts)
    elseif delta < 0 then
        control_async("previous", opts)
    end
    return true
end

local function list_players_sync()
    local pc = parse_playerctl_list(U.exec(panel, "playerctl -l 2>/dev/null"))
    if pc then return pc end
    return parse_gdbus_list(U.exec(panel, GDBUS_LIST_CMD))
end

function M.dropdown(opts)
    opts = opts or {}
    local players = list_players_sync()
    if #players == 0 then
        state.player = nil
        state.status = nil
        state.title = nil
        state.artist = nil
    elseif not state.player then
        state.player = opts.player or players[1]
    end

    local items = {}
    items[#items + 1] = {
        label = "Play/Pause",
        callback = function() control_async("play-pause", opts) end,
    }
    items[#items + 1] = {
        label = "Next",
        callback = function() control_async("next", opts) end,
    }
    items[#items + 1] = {
        label = "Previous",
        callback = function() control_async("previous", opts) end,
    }
    items[#items + 1] = { sep = true }

    if #players == 0 then
        items[#items + 1] = { label = "No media player running" }
    else
        for _, name in ipairs(players) do
            items[#items + 1] = {
                label = "Switch to " .. display_name(name),
                callback = function()
                    state.player = name
                    refresh_async({})
                end,
            }
        end
    end

    items[#items + 1] = { sep = true }
    items[#items + 1] = {
        label = "Stop",
        callback = function() control_async("stop", opts) end,
    }

    return {
        width = 280,
        title = "Media — " .. display_name(state.player),
        items = items,
    }
end

return M
