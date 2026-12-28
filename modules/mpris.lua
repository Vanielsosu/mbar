-- mpris.lua — MPRIS media player widget (playerctl preferred, gdbus fallback).
-- Events: `playerctl -F metadata` drives coalesced async refreshes via
-- `panel.exec_async`, so M.text(), M.icon(), and M.dropdown() read cached state
-- with zero blocking forks. Active player selection prefers Playing > Paused
-- and honours opts.player / dropdown-selected player.
-- Requires: playerctl OR gdbus (glib2) + a session D-Bus with MPRIS players.

local U = require("_util")

local M = {}

local BUS      = "org.mpris.MediaPlayer2."
local BUS_PAT  = BUS:gsub("%.", "%%.")
local OBJ      = "/org/mpris/MediaPlayer2"
local IFACE    = "org.mpris.MediaPlayer2.Player"
local STALE_MS = 12000
local SEP      = string.char(31)

local GDBUS_METHODS = {
    ["play-pause"] = "PlayPause",
    play           = "Play",
    pause          = "Pause",
    next           = "Next",
    previous       = "Previous",
    stop           = "Stop",
}

local function lc(cmd)
    return U.lc_c and U.lc_c(cmd) or ("LC_ALL=C " .. cmd)
end

local async = U.make_async_state({
    stale_ms  = STALE_MS,
    get_panel = function() return panel end,
})

local state = {
    player          = nil,
    players         = {},
    status          = nil,
    title           = nil,
    artist          = nil,
    art_url         = nil,
    track_id        = nil,
    length_sec      = 0,
    pos_sec         = 0,
    can_seek        = false,
    is_dragging     = false,
    pending_opts    = nil,
    pos_inflight    = false,
    last_opts       = nil,
    last_opt_player = nil,
    waiters         = {},
}

local function strip_bus(p)
    if not p then return nil end
    return (p:gsub("^" .. BUS_PAT, ""))
end

local function ensure_bus(p)
    if not p then return nil end
    if p:find("^org%.") then return p end
    return BUS .. p
end

local function display_name(p)
    if not p then return "no player" end
    local n = strip_bus(p)
    return (n ~= "" and n) or p
end

local function fmt_time(sec)
    local s = math.floor(tonumber(sec) or 0)
    if s < 0 then s = 0 end
    local h = math.floor(s / 3600)
    local m = math.floor((s % 3600) / 60)
    local rem = s % 60
    if h > 0 then
        return string.format("%d:%02d:%02d", h, m, rem)
    end
    return string.format("%d:%02d", m, rem)
end

local function split_sep(s, sep)
    local out = {}
    local start = 1
    while true do
        local i = s:find(sep, start, true)
        if not i then
            out[#out + 1] = s:sub(start)
            break
        end
        out[#out + 1] = s:sub(start, i - 1)
        start = i + #sep
    end
    return out
end

local function gdbus_get_cmd(busname, prop)
    return lc("gdbus call --session --dest " .. U.shq(busname) ..
        " --object-path " .. OBJ ..
        " --method org.freedesktop.DBus.Properties.Get " .. IFACE .. " " ..
        prop .. " 2>/dev/null")
end

local function gdbus_get_all_cmd(busname)
    return lc("gdbus call --session --dest " .. U.shq(busname) ..
        " --object-path " .. OBJ ..
        " --method org.freedesktop.DBus.Properties.GetAll " .. IFACE ..
        " 2>/dev/null")
end

local GDBUS_LIST_CMD = lc(
    "gdbus call --session --dest org.freedesktop.DBus " ..
    "--object-path /org/freedesktop/DBus " ..
    "--method org.freedesktop.DBus.ListNames 2>/dev/null"
)

local function parse_gdbus_status(out)
    if not out then return nil end
    return out:match("'(Playing)'") or out:match("'(Paused)'")
        or out:match("'(Stopped)'")
end

local function parse_gdbus_bool(out)
    if not out then return nil end
    if out:match("<%s*true%s*>") then return true end
    if out:match("<%s*false%s*>") then return false end
    return nil
end

local function parse_gdbus_num(inner)
    if not inner then return nil end
    local n = inner:match("(%-?%d+%.?%d*)$")
    return n and tonumber(n) or nil
end

local function parse_gdbus_position_us(out)
    if not out then return nil end
    return parse_gdbus_num(out:match("<([^>]+)>"))
end

local function parse_gdbus_length_us(out)
    if not out then return nil end
    return parse_gdbus_num(out:match("['\"]mpris:length['\"]:%s*<([^>]+)>"))
end

local function parse_gdbus_all_pos_us(out)
    if not out then return nil end
    return parse_gdbus_num(out:match("['\"]Position['\"]:%s*<([^>]+)>"))
end

local function parse_gdbus_all_can_seek(out)
    if not out then return nil end
    local inner = out:match("['\"]CanSeek['\"]:%s*<([^>]+)>")
    if not inner then return nil end
    if inner:match("true%s*$") then return true end
    if inner:match("false%s*$") then return false end
    return nil
end

-- Parse a GVariant single- or double-quoted string starting at `pos`, handling
-- backslash escapes without truncating on escaped quotes or double-unescaping.
local function parse_gvariant_string(s, pos)
    local q = s:sub(pos, pos)
    if q ~= "'" and q ~= '"' then return nil end
    local buf = {}
    local i = pos + 1
    local len = #s
    while i <= len do
        local c = s:sub(i, i)
        if c == "\\" and i < len then
            local nxt = s:sub(i + 1, i + 1)
            if nxt == "n" then buf[#buf + 1] = "\n"
            elseif nxt == "r" then buf[#buf + 1] = "\r"
            elseif nxt == "t" then buf[#buf + 1] = "\t"
            else buf[#buf + 1] = nxt end
            i = i + 2
        elseif c == q then
            return table.concat(buf), i + 1
        else
            buf[#buf + 1] = c
            i = i + 1
        end
    end
    return nil
end

local function parse_gdbus_string_field(out, key)
    if not out then return nil end
    local escaped_key = key:gsub("([%-%.%+%[%]%(%)%$%^%%%?%*])", "%%%1")
    local _, e = out:find("['\"]" .. escaped_key .. "['\"]:%s*<%s*")
    if not e then return nil end
    local val = parse_gvariant_string(out, e + 1)
    if not val or val == "" then return nil end
    return val
end

local function parse_gdbus_title(out)
    return parse_gdbus_string_field(out, "xesam:title")
end

local function parse_gdbus_art_url(out)
    return parse_gdbus_string_field(out, "mpris:artUrl")
end

local function parse_gdbus_url(out)
    return parse_gdbus_string_field(out, "xesam:url")
end

-- Fallback artwork derivation when a browser/player publishes xesam:url
-- without mpris:artUrl (e.g. Firefox when MediaSession artwork is absent).
local function derive_art_url(art_url, media_url)
    if art_url and art_url ~= "" then return art_url end
    if not media_url or media_url == "" then return nil end
    local id = nil
    if media_url:find("youtube%.com/") or media_url:find("youtube%-nocookie%.com/") then
        id = media_url:match("[?&]v=([%w_%-]+)")
            or media_url:match("/shorts/([%w_%-]+)")
            or media_url:match("/live/([%w_%-]+)")
            or media_url:match("/embed/([%w_%-]+)")
    elseif media_url:find("youtu%.be/") then
        id = media_url:match("youtu%.be/([%w_%-]+)")
    end
    if id and #id == 11 then
        return "https://i.ytimg.com/vi/" .. id .. "/hqdefault.jpg"
    end
    return nil
end

local function parse_gdbus_track_id(out)
    if not out then return nil end
    local _, e = out:find("['\"]mpris:trackid['\"]:%s*<%s*")
    if not e then return nil end
    local i = e + 1
    if out:sub(i, i + 9) == "objectpath" then
        local _, ws_end = out:find("^objectpath%s+", i)
        if ws_end then i = ws_end + 1 end
    end
    local val = parse_gvariant_string(out, i)
    if not val or val == "" then return nil end
    return val
end

local function parse_gdbus_artist(out)
    if not out then return nil end
    local _, e = out:find("['\"]xesam:artist['\"]:%s*<%s*%[")
    if not e then return nil end
    local artists = {}
    local i = e + 1
    local len = #out
    while i <= len do
        local _, ws_end = out:find("^%s*", i)
        i = (ws_end or i - 1) + 1
        local ch = out:sub(i, i)
        if ch == "]" then break end
        if ch == "," then
            i = i + 1
        else
            local item, nxt = parse_gvariant_string(out, i)
            if not item then break end
            if item ~= "" then artists[#artists + 1] = item end
            i = nxt
        end
    end
    if #artists == 0 then return nil end
    return table.concat(artists, ", ")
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

local function finish_refresh(info)
    local prev_player = state.player
    state.player = info.player
    if info.players ~= nil then
        state.players = info.players
    end
    state.status = info.status
    state.title = info.title
    state.artist = info.artist
    state.art_url = info.art_url
    state.track_id = info.track_id
    state.length_sec = info.length_sec or 0
    state.can_seek = (info.can_seek == true)

    if info.status ~= "Playing" and info.status ~= "Paused" then
        state.is_dragging = false
        state.pos_sec = 0
    elseif strip_bus(info.player) ~= strip_bus(prev_player) then
        state.is_dragging = false
        state.pos_sec = info.pos_sec or 0
    elseif not state.is_dragging then
        state.pos_sec = info.pos_sec or 0
    end

    local waiters = state.waiters
    state.waiters = {}
    local has_pending = async.pending
    local next_opts = state.pending_opts
    if has_pending then state.pending_opts = nil end

    async.finish(function()
        -- Waiters run below before the trailing refresh starts.
    end)

    for _, fn in ipairs(waiters) do fn() end

    if has_pending then
        refresh_async(next_opts)
    end
end

-- Async gdbus fallback: scan bus names (Playing > Paused), then fetch Metadata,
-- Position, and CanSeek.
local function refresh_gdbus_async(preferred, explicit_player)
    U.exec_async(panel, GDBUS_LIST_CMD, function(list_out)
        local bus_list = parse_gdbus_list(list_out)
        local candidates = order_candidates(preferred, bus_list)
        local paused_fallback = nil

        local function fetch_meta_gdbus(busname, chosen_status)
            U.exec_async(panel, gdbus_get_cmd(busname, "Metadata"), function(meta)
                local title = parse_gdbus_title(meta)
                local artist = parse_gdbus_artist(meta)
                local art_url = derive_art_url(parse_gdbus_art_url(meta),
                                               parse_gdbus_url(meta))
                local track_id = parse_gdbus_track_id(meta)
                local len_us = parse_gdbus_length_us(meta)
                local length_sec = (len_us and len_us > 0) and (len_us / 1e6) or 0
                U.exec_async(panel, gdbus_get_cmd(busname, "Position"), function(pos_out)
                    local pos_us = parse_gdbus_position_us(pos_out)
                    local pos_sec = (pos_us and pos_us >= 0) and (pos_us / 1e6) or 0
                    U.exec_async(panel, gdbus_get_cmd(busname, "CanSeek"), function(seek_out)
                        local can_seek = parse_gdbus_bool(seek_out)
                        if can_seek == nil then can_seek = (length_sec > 0) end
                        finish_refresh({
                            player = busname,
                            players = bus_list,
                            status = chosen_status,
                            title = title,
                            artist = artist,
                            art_url = art_url,
                            track_id = track_id,
                            length_sec = length_sec,
                            pos_sec = pos_sec,
                            can_seek = can_seek,
                        })
                    end)
                end)
            end)
        end

        local paused_all_info = nil

        local function parse_all_snapshot(busname, all_out)
            local st = parse_gdbus_string_field(all_out, "PlaybackStatus")
            if not st then return nil end
            local len_us = parse_gdbus_length_us(all_out)
            local length_sec = (len_us and len_us > 0) and (len_us / 1e6) or 0
            local pos_us = parse_gdbus_all_pos_us(all_out)
            local pos_sec = (pos_us and pos_us >= 0) and (pos_us / 1e6) or 0
            local can_seek = parse_gdbus_all_can_seek(all_out)
            if can_seek == nil then can_seek = (length_sec > 0) end
            return {
                player = busname,
                players = bus_list,
                status = st,
                title = parse_gdbus_title(all_out),
                artist = parse_gdbus_artist(all_out),
                art_url = derive_art_url(parse_gdbus_art_url(all_out),
                                         parse_gdbus_url(all_out)),
                track_id = parse_gdbus_track_id(all_out),
                length_sec = length_sec,
                pos_sec = pos_sec,
                can_seek = can_seek,
            }
        end

        local function scan(i)
            if i > #candidates then
                if paused_all_info then
                    finish_refresh(paused_all_info)
                elseif paused_fallback then
                    fetch_meta_gdbus(paused_fallback, "Paused")
                elseif #bus_list > 0 then
                    finish_refresh({
                        player = preferred or bus_list[1],
                        players = bus_list,
                        status = "Stopped",
                    })
                elseif explicit_player then
                    finish_refresh({
                        player = explicit_player,
                        players = {},
                        status = "Stopped",
                    })
                else
                    finish_refresh({
                        player = nil,
                        players = {},
                        status = nil,
                    })
                end
                return
            end
            local busname = candidates[i]
            -- Prefer a single Properties.GetAll call (1 fork instead of 4).
            U.exec_async(panel, gdbus_get_all_cmd(busname), function(all_out)
                local snap = parse_all_snapshot(busname, all_out)
                if snap then
                    if snap.status == "Playing" then
                        finish_refresh(snap)
                    else
                        if snap.status == "Paused" and not paused_all_info and not paused_fallback then
                            paused_all_info = snap
                        end
                        scan(i + 1)
                    end
                    return
                end
                -- Fallback for players/mocks that only answer Properties.Get.
                U.exec_async(panel, gdbus_get_cmd(busname, "PlaybackStatus"), function(st_out)
                    local st = parse_gdbus_status(st_out)
                    if st == "Playing" then
                        fetch_meta_gdbus(busname, "Playing")
                    else
                        if st == "Paused" and not paused_fallback then
                            paused_fallback = busname
                        end
                        scan(i + 1)
                    end
                end)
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
    if not async.try_begin() then
        state.pending_opts = opts
        return
    end
    local explicit_player = opts.player
    local preferred = state.player or explicit_player

    U.exec_async(panel, lc("playerctl -l 2>/dev/null"), function(list_out)
        local pc_list = parse_playerctl_list(list_out)
        if not pc_list then
            refresh_gdbus_async(preferred, explicit_player)
            return
        end

        local candidates = order_candidates(preferred, pc_list)
        local paused_fallback = nil

        local function fetch_meta(chosen, chosen_status)
            local fmt = table.concat({
                "{{title}}",
                "{{artist}}",
                "{{mpris:artUrl}}",
                "{{mpris:length}}",
                "{{position}}",
                "{{mpris:trackid}}",
                "{{xesam:url}}",
            }, SEP)
            U.exec_async(panel,
                lc("playerctl -p " .. U.shq(chosen) .. " metadata --format " ..
                   U.shq(fmt) .. " 2>/dev/null"),
                function(meta)
                    local parts = split_sep(meta or "", SEP)
                    local title = (parts[1] and parts[1] ~= "") and parts[1] or nil
                    local artist = (parts[2] and parts[2] ~= "") and parts[2] or nil
                    local raw_art = (parts[3] and parts[3] ~= "") and parts[3] or nil
                    local len_us = tonumber(parts[4] or "")
                    local pos_us = tonumber(parts[5] or "")
                    local track_id = (parts[6] and parts[6] ~= "") and parts[6] or nil
                    local media_url = (parts[7] and parts[7] ~= "") and U.trim(parts[7]) or nil
                    local art_url = derive_art_url(raw_art, media_url)
                    local length_sec = (len_us and len_us > 0) and (len_us / 1e6) or 0
                    local pos_sec = (pos_us and pos_us >= 0) and (pos_us / 1e6) or 0
                    local busname = ensure_bus(chosen)
                    U.exec_async(panel, gdbus_get_cmd(busname, "CanSeek"), function(seek_out)
                        local can_seek = parse_gdbus_bool(seek_out)
                        if can_seek == nil then can_seek = (length_sec > 0) end
                        finish_refresh({
                            player = chosen,
                            players = pc_list,
                            status = chosen_status,
                            title = title,
                            artist = artist,
                            art_url = art_url,
                            track_id = track_id,
                            length_sec = length_sec,
                            pos_sec = pos_sec,
                            can_seek = can_seek,
                        })
                    end)
                end)
        end

        local function scan(i)
            if i > #candidates then
                if paused_fallback then
                    fetch_meta(paused_fallback, "Paused")
                else
                    local fallback_player = preferred and strip_bus(preferred) or pc_list[1]
                    finish_refresh({
                        player = fallback_player,
                        players = pc_list,
                        status = "Stopped",
                    })
                end
                return
            end
            local name = candidates[i]
            U.exec_async(panel,
                lc("playerctl -p " .. U.shq(name) .. " status 2>/dev/null"),
                function(st_out)
                    local status = (st_out or ""):match("(Playing)")
                        or (st_out or ""):match("(Paused)")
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

local function refresh_pos_async()
    if state.pos_inflight or state.is_dragging or not state.player then return end
    local queried_player = state.player
    local is_gdbus = (queried_player:find("^org%.") ~= nil)
    local cmd = is_gdbus
        and gdbus_get_cmd(queried_player, "Position")
        or lc("playerctl -p " .. U.shq(queried_player) .. " position 2>/dev/null")

    state.pos_inflight = true
    U.exec_async(panel, cmd, function(out)
        state.pos_inflight = false
        if state.is_dragging or state.player ~= queried_player
            or state.status ~= "Playing" then
            return
        end
        local sec
        if is_gdbus then
            local us = parse_gdbus_position_us(out)
            sec = us and (us / 1e6) or nil
        else
            sec = tonumber(U.trim(out or ""))
        end
        if sec and sec >= 0 then
            if state.length_sec > 0 and sec > state.length_sec then
                sec = state.length_sec
            end
            state.pos_sec = sec
        end
    end)
end

local function control_cmd(player, action)
    if not player then return nil end
    if not player:find("^org%.") then
        return lc("playerctl -p " .. U.shq(player) .. " " .. action .. " 2>/dev/null")
    end
    local method = GDBUS_METHODS[action]
    if not method then return nil end
    return lc("gdbus call --session --dest " .. U.shq(player) ..
        " --object-path " .. OBJ .. " --method " .. IFACE .. "." ..
        method .. " 2>/dev/null")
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

local function seek_cmd(player, pos_sec)
    if not player then return nil end
    local target = tonumber(pos_sec) or 0
    if target < 0 then target = 0 end
    if state.length_sec > 0 and target > state.length_sec then
        target = state.length_sec
    end
    if not player:find("^org%.") then
        local num = string.format("%.3f", target):gsub(",", ".")
        return lc("playerctl -p " .. U.shq(player) .. " position " .. num .. " 2>/dev/null")
    end
    if not state.track_id then return nil end
    local pos_us = math.floor(target * 1e6 + 0.5)
    return lc("gdbus call --session --dest " .. U.shq(player) ..
        " --object-path " .. OBJ ..
        " --method " .. IFACE .. ".SetPosition " ..
        U.shq(state.track_id) .. " " .. string.format("%d", pos_us) ..
        " 2>/dev/null")
end

local function seek_async(pos_sec, opts)
    local cmd = seek_cmd(state.player, pos_sec)
    if not cmd then return end
    U.exec_async(panel, cmd, function()
        refresh_async(opts)
    end)
end

function M.text(opts)
    opts = opts or {}
    state.last_opts = opts
    local opt_player = opts.player
    local player_changed = (opt_player ~= state.last_opt_player)
    if player_changed then
        state.last_opt_player = opt_player
        state.player = opt_player
        async.mark_dirty()
    end
    if async.needs_refresh() then
        refresh_async(opts)
    end
    if state.status ~= "Playing" and state.status ~= "Paused" then
        if U.opt_bool(opts.hide_empty, false) then
            return ""
        end
        return opts.label or "Nothing playing"
    end
    local s
    if state.title then
        s = state.title
        if state.artist then s = s .. " — " .. state.artist end
    elseif state.artist then
        s = state.artist
    else
        s = display_name(state.player)
    end
    local truncated = U.truncate_utf8(s, U.opt_num(opts.max_chars, 28), true)
    if not U.opt_bool(opts.show_controls, false) then
        return truncated
    end
    return {
        text = truncated,
        controls = {
            {
                label = "‹",
                side = "left",
                callback = function() control_async("previous", opts) end,
            },
            {
                label = "›",
                side = "right",
                callback = function() control_async("next", opts) end,
            },
        },
    }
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

function M.dropdown_tick(opts)
    opts = opts or state.last_opts or {}
    state.last_opts = opts
    if state.player and state.status == "Playing" then
        if not state.is_dragging then
            refresh_pos_async()
        end
        return 1000
    end
    return 0
end

function M.on_event(_line)
    refresh_async(state.last_opts)
end

function M.init(opts)
    opts = opts or {}
    state.last_opts = opts
    state.last_opt_player = opts.player
    if opts.player then
        state.player = opts.player
    end
    if panel and panel.watch then
        panel.watch(
            lc("playerctl -F metadata --format '{{status}}|{{title}}|{{mpris:artUrl}}|{{xesam:url}}'"),
            function(line) M.on_event(line) end
        )
    end
    refresh_async(state.last_opts)
end

function M.click(button, _x, _y, opts)
    opts = opts or {}
    local btn_left   = (panel and panel.BTN_LEFT)   or 0x110
    local btn_right  = (panel and panel.BTN_RIGHT)  or 0x111
    local btn_middle = (panel and panel.BTN_MIDDLE) or 0x112
    local menu_on = (opts.menu_on == "left") and "left" or "right"

    if button == btn_middle then
        control_async("next", opts)
        return true
    end
    if menu_on == "left" then
        if button == btn_right or button == 2 then
            control_async("play-pause", opts)
            return true
        end
        return false
    end
    -- Default (menu_on == "right"): LMB toggles playback, RMB opens dropdown.
    if button == btn_left then
        control_async("play-pause", opts)
        return true
    end
    if button == btn_right or button == 2 then
        return false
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

function M.dropdown(opts)
    opts = opts or {}
    state.last_opts = opts
    if async.needs_refresh() then
        refresh_async(opts)
    end

    local has_active = (state.player ~= nil) and
        (state.status == "Playing" or state.status == "Paused")

    local np_title = state.title or
        (state.status and display_name(state.player) or "Nothing playing")
    local np_subtitle = state.artist or state.status or "No media player running"

    local now_playing_items = {
        {
            type = "image",
            path = state.art_url,
            fallback_icon = (state.status == "Paused") and "pause" or "play",
            title = np_title,
            subtitle = np_subtitle,
            size = 60,
        },
    }

    local pos = state.pos_sec or 0
    local len = state.length_sec or 0
    if has_active then
        if len > 0 then
            local clamped_pos = pos
            if clamped_pos < 0 then clamped_pos = 0 end
            if clamped_pos > len then clamped_pos = len end
            now_playing_items[#now_playing_items + 1] = {
                type = "slider",
                label = "Seek",
                value = clamped_pos,
                min = 0,
                max = len,
                value_text = fmt_time(clamped_pos) .. " / " .. fmt_time(len),
                disabled = not state.can_seek,
                on_change = function(v)
                    state.is_dragging = true
                    state.pos_sec = tonumber(v) or state.pos_sec
                end,
                on_commit = function(v)
                    local target = tonumber(v) or state.pos_sec
                    state.is_dragging = false
                    state.pos_sec = target
                    seek_async(target, opts)
                end,
            }
        elseif pos > 0 then
            now_playing_items[#now_playing_items + 1] = {
                type = "slider",
                label = "Seek",
                value = pos,
                min = 0,
                max = pos,
                value_text = fmt_time(pos) .. " / Live",
                disabled = true,
            }
        end
    end

    local no_player = (state.player == nil)
    now_playing_items[#now_playing_items + 1] = {
        type = "action_row",
        buttons = {
            {
                label = "Prev",
                disabled = no_player,
                callback = function() control_async("previous", opts) end,
            },
            {
                label = (state.status == "Playing") and "Pause" or "Play",
                active = (state.status == "Playing"),
                disabled = no_player,
                callback = function() control_async("play-pause", opts) end,
            },
            {
                label = "Next",
                disabled = no_player,
                callback = function() control_async("next", opts) end,
            },
            {
                label = "Stop",
                danger = true,
                disabled = no_player,
                callback = function() control_async("stop", opts) end,
            },
        },
    }

    local cards = {
        {
            type = "card",
            title = "Now Playing",
            items = now_playing_items,
        },
    }

    if #state.players > 1 then
        local player_items = {}
        for _, name in ipairs(state.players) do
            player_items[#player_items + 1] = {
                label = display_name(name),
                active = (name == state.player),
                callback = function()
                    state.player = name
                    refresh_async(opts)
                end,
            }
        end
        cards[#cards + 1] = {
            type = "card",
            title = "Players",
            items = player_items,
        }
    end

    return {
        width = 320,
        title = "Media — " .. display_name(state.player),
        items = cards,
    }
end

return M
