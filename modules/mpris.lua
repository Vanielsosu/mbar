-- mpris.lua — MPRIS media player widget (playerctl preferred, gdbus fallback).
-- Active-player selection: with several MPRIS players on the bus, a bare
-- `playerctl status` reports the *default* (first) player, which may be
-- Stopped while another one is Playing. refresh() therefore lists players
-- (`playerctl -l`) and queries each one, preferring the player selected in
-- the drop-down (state.player / opts.player) but falling back to the first
-- Playing (then Paused) player when the preferred one is Stopped. Without
-- playerctl the gdbus path iterates all MPRIS bus names the same way.
-- Bar text: "<title> — <artist>" (truncated to max_chars, default 28) or
-- opts.label / "Nothing playing" when nothing is playing.
-- Icon: "play"/"pause" named icons when show_icon is set (host falls back
-- to text gracefully when the icon file is missing).
-- Click: left toggles play/pause; right returns false (bar opens dropdown).
-- Scroll: up -> next track, down -> previous track.
-- Drop-down: Play/Pause, Next, Previous, per-player switch rows, Stop.
-- Events: when the host provides panel.watch, `playerctl -F status` drives
-- refreshes; tick_ms polling stays as a fallback.
-- Requires: playerctl OR gdbus (glib2) + a session D-Bus with MPRIS players.

local M = {}

local BUS = "org.mpris.MediaPlayer2."
local OBJ = "/org/mpris/MediaPlayer2"
local IFACE = "org.mpris.MediaPlayer2.Player"

-- Module-level state: cached refresh + the player selected from the
-- drop-down (callbacks cannot persist opts, so we keep it here).
-- state.player holds a playerctl name (e.g. "firefox.instance_1_2599") on
-- the playerctl path, or a full bus name on the gdbus path; both forms are
-- accepted everywhere and normalised on use.
local state = {
    player = nil,   -- playerctl name or full bus name
    status = nil,   -- "Playing" | "Paused" | "Stopped" | nil
    title = nil,
    artist = nil,
    dirty = false,  -- set by on_event(); the host refreshes after callbacks
}

-- Run a shell command and return trimmed stdout, or "" on failure.
-- panel.exec is provided by the host (src/lua_widget.c); fall back to
-- io.popen so the module also works in a bare lua5.3 interpreter.
local function run(cmd)
    if panel and panel.exec then
        local out = panel.exec(cmd)
        if out == nil then return "" end
        return out
    end
    local p = io.popen(cmd, "r")
    if not p then return "" end
    local out = p:read("*a") or ""
    p:close()
    return (out:gsub("[\r\n]+$", ""))
end

-- Single-quote a shell argument; embedded ' becomes '\''.
local function shq(s)
    return "'" .. (tostring(s):gsub("'", "'\\''")) .. "'"
end

-- Strip the bus prefix: "org.mpris.MediaPlayer2.vlc" -> "vlc"; anything
-- else (a playerctl name) is returned unchanged.
local function strip_bus(p)
    if not p then return nil end
    local name = p:gsub("^" .. BUS:gsub("%.", "%%."), "")
    return name
end

-- Display name for titles/rows: playerctl name as-is, bus name without
-- the org.mpris.MediaPlayer2. prefix.
local function display_name(p)
    if not p then return "no player" end
    local n = strip_bus(p)
    return (n ~= "" and n) or p
end

-- Truncate to max_chars UTF-8-safely: never cut a multibyte sequence.
local function truncate(s, max)
    if not s or max == nil then return s end
    if #s <= max then return s end
    -- Walk back from the cut point to a UTF-8 lead byte.
    local cut = max + 1
    while cut > 1 do
        local b = s:byte(cut)
        if b == nil or b < 0x80 or b >= 0xC0 then break end
        cut = cut - 1
    end
    -- cut now points at a lead byte (or 1); keep bytes up to cut-1 only if
    -- the sequence starting at cut does not fit.
    local head = s:sub(1, cut - 1)
    if #head > max then head = s:sub(1, max) end
    return head
end

-- gdbus Properties.Get of a
-- Player property; returns trimmed string or nil.
local function gdbus_get(busname, prop)
    local out = run("gdbus call --session --dest " .. shq(busname) ..
        " --object-path " .. OBJ .. " --method " ..
        "org.freedesktop.DBus.Properties.Get org.mpris.MediaPlayer2.Player " ..
        prop .. " 2>/dev/null")
    if out == "" then return nil end
    return out
end

-- Parse PlaybackStatus from gdbus output: ('Playing',) etc.
local function parse_status(out)
    if not out then return nil end
    return out:match("'(Playing)'") or out:match("'(Paused)'")
        or out:match("'(Stopped)'")
end

-- Strip minimal GVariant escaping from a quoted string value.
local function unescape(s)
    s = s:gsub("\\'", "'"):gsub('\\"', '"'):gsub("\\\\", "\\")
    return s
end

-- Parse a title out of gdbus Metadata output: 'xesam:title': <'...'>.
local function parse_title(out)
    if not out then return nil end
    local t = out:match("'xesam:title':%s*<'([^']*)'>")
    if not t then return nil end
    t = unescape(t)
    return t ~= "" and t or nil
end

-- Parse the first artist out of gdbus Metadata output:
-- 'xesam:artist': <['Artist Name', ...]>.
local function parse_artist(out)
    if not out then return nil end
    local a = out:match("'xesam:artist':%s*<%['([^']*)'")
    if not a then return nil end
    a = unescape(a)
    return a ~= "" and a or nil
end

-- playerctl player names (one per line), or nil when playerctl is
-- unavailable/has no players.
local function playerctl_list()
    local out = run("playerctl -l 2>/dev/null")
    if out == "" then return nil end
    local list = {}
    for line in out:gmatch("[^\r\n]+") do
        local name = line:gsub("^%s+", ""):gsub("%s+$", "")
        if name ~= "" then list[#list + 1] = name end
    end
    if #list == 0 then return nil end
    return list
end

-- All MPRIS bus names from gdbus ListNames (may be empty).
local function gdbus_list()
    local out = run("gdbus call --session --dest org.freedesktop.DBus " ..
        "--object-path /org/freedesktop/DBus --method " ..
        "org.freedesktop.DBus.ListNames 2>/dev/null")
    local list = {}
    if out == "" then return list end
    for name in out:gmatch("(" .. BUS:gsub("%.", "%%.") .. "[%w%._%-]+)") do
        list[#list + 1] = name
    end
    return list
end

-- Candidate order: preferred player first (when known), then the rest in
-- discovery order. Names are compared after stripping the bus prefix.
local function order_candidates(preferred, list)
    local out = {}
    local seen = {}
    if preferred then
        local p = strip_bus(preferred)
        for _, name in ipairs(list) do
            if not seen[name] and name == p then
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

-- Refresh the module-level state table. Nothing is cached between calls
-- (like audio.lua), so tests can swap canned panel.exec output freely.
local function refresh(opts)
    opts = opts or {}
    local preferred = opts.player or state.player

    -- playerctl path: list players, query each one. The preferred player
    -- wins when it is Playing or Paused; otherwise the first Playing (then
    -- first Paused) player takes over.
    local pc_list = playerctl_list()
    if pc_list then
        local candidates = order_candidates(preferred, pc_list)
        local chosen, chosen_status, paused_fallback = nil, nil, nil
        for _, name in ipairs(candidates) do
            local st = run("playerctl -p " .. shq(name) ..
                " status 2>/dev/null")
            local status = st:match("(Playing)") or st:match("(Paused)")
            if status == "Playing" and not chosen then
                -- Keep the preferred player when it is active; otherwise
                -- the first Playing player wins.
                if preferred and strip_bus(preferred) == name then
                    chosen, chosen_status = name, "Playing"
                    break
                elseif not chosen then
                    chosen, chosen_status = name, "Playing"
                end
            elseif status == "Paused" and not paused_fallback then
                paused_fallback = name
            end
        end
        if not chosen and paused_fallback then
            chosen, chosen_status = paused_fallback, "Paused"
        end

        state.status = nil
        state.title = nil
        state.artist = nil
        if chosen then
            state.player = chosen
            state.status = chosen_status
            local meta = run("playerctl -p " .. shq(chosen) ..
                " metadata --format " .. shq("{{title}}|{{artist}}") ..
                " 2>/dev/null")
            local title, artist = meta:match("^([^|]*)|(.*)$")
            if title and title ~= "" then
                state.title = title
                if artist and artist ~= "" then state.artist = artist end
            end
        else
            -- All players Stopped (or nothing usable): keep the preferred
            -- (or first) player for control(), with no title.
            state.player = preferred and strip_bus(preferred) or pc_list[1]
            state.status = "Stopped"
        end
        return state
    end

    -- gdbus fallback: iterate ALL MPRIS bus names, first Playing then
    -- first Paused; Stopped players are ignored.
    local bus_list = gdbus_list()
    local candidates = order_candidates(preferred, bus_list)
    local chosen, chosen_status, paused_fallback = nil, nil, nil
    for _, busname in ipairs(candidates) do
        local st = parse_status(gdbus_get(busname, "PlaybackStatus"))
        if st == "Playing" then
            chosen, chosen_status = busname, "Playing"
            break
        elseif st == "Paused" and not paused_fallback then
            paused_fallback, chosen_status = busname, "Paused"
        end
    end
    if not chosen and paused_fallback then
        chosen, chosen_status = paused_fallback, "Paused"
    end

    state.status = nil
    state.title = nil
    state.artist = nil
    if chosen then
        state.player = chosen
        state.status = chosen_status
        local meta = gdbus_get(chosen, "Metadata")
        state.title = parse_title(meta)
        state.artist = parse_artist(meta)
    elseif preferred then
        state.player = preferred
        state.status = "Stopped"
    end
    return state
end

-- Send a control command to the chosen active player.
-- action: play-pause|play|pause|next|previous|stop.
local function control(action)
    local player = state.player
    if not player then return "" end
    -- playerctl path: state.player holds a playerctl name (no bus prefix).
    if not player:find("^org%.") then
        return run("playerctl -p " .. shq(player) .. " " .. action ..
            " 2>/dev/null")
    end
    -- gdbus path: full bus name.
    local method
    if action == "play-pause" then method = "PlayPause"
    elseif action == "play" then method = "Play"
    elseif action == "pause" then method = "Pause"
    elseif action == "next" then method = "Next"
    elseif action == "previous" then method = "Previous"
    elseif action == "stop" then method = "Stop"
    else return "" end
    return run("gdbus call --session --dest " .. shq(player) ..
        " --object-path " .. OBJ .. " --method " .. IFACE .. "." ..
        method .. " 2>/dev/null")
end

-- UTF-8-safe truncate with an ellipsis when cut.
local function truncate_ellipsis(s, max)
    max = tonumber(max)
    if not s or not max or max <= 0 or #s <= max then return s end
    return truncate(s, max - 1) .. "…"
end

function M.text(opts)
    opts = opts or {}
    local st = refresh(opts)
    if st.status == nil or st.status == "Stopped" or not st.title then
        return opts.label or "Nothing playing"
    end
    local s = st.title
    if st.artist then s = s .. " — " .. st.artist end
    return truncate_ellipsis(s, opts.max_chars or 28)
end

local function opt_bool(v, default)
    if v == nil then return default end
    if type(v) == "boolean" then return v end
    local s = tostring(v):lower()
    if s == "true" or s == "1" or s == "yes" or s == "on" then return true end
    if s == "false" or s == "0" or s == "no" or s == "off" then return false end
    return default
end

function M.icon(opts)
    opts = opts or {}
    if not opt_bool(opts.show_icon, false) then return nil end
    local st = refresh(opts)
    if st.status == "Playing" then
        return opts.icon_play or opts.icon or "play"
    elseif st.status == "Paused" then
        return opts.icon_pause or opts.icon or "pause"
    end
    return nil
end

function M.tick_ms()
    return 1500
end

-- Event-driven refresh: the host runs `playerctl -F status` and calls this
-- callback with one status line per change; the host refreshes the widget
-- right after the callback, and M.text() re-reads the player state then.
function M.on_event(line)
    state.dirty = true
end

function M.init(opts)
    -- Watch the playerctl event stream when the host provides panel.watch;
    -- the polling tick_ms stays as a fallback.
    if panel and panel.watch then
        panel.watch("playerctl -F status", function(line) M.on_event(line) end)
    end
end

function M.click(button, x, y, opts)
    opts = opts or {}
    refresh(opts)
    if button == 0x110 or button == 1 then
        control("play-pause")
        return true
    end
    return false
end

function M.scroll(delta, opts)
    opts = opts or {}
    refresh(opts)
    if delta > 0 then
        control("next")
    elseif delta < 0 then
        control("previous")
    end
    return true
end

-- List of MPRIS players for the drop-down: playerctl names when playerctl
-- is available, else full bus names from gdbus ListNames.
local function list_players()
    local pc = playerctl_list()
    if pc then return pc end
    return gdbus_list()
end

function M.dropdown(opts)
    opts = opts or {}
    local st = refresh(opts)
    local items = {}

    items[#items + 1] = {
        label = "Play/Pause",
        callback = function() control("play-pause") end,
    }
    items[#items + 1] = {
        label = "Next",
        callback = function() control("next") end,
    }
    items[#items + 1] = {
        label = "Previous",
        callback = function() control("previous") end,
    }
    items[#items + 1] = { sep = true }

    local players = list_players()
    if #players == 0 then
        items[#items + 1] = { label = "No media player running" }
    else
        for _, name in ipairs(players) do
            items[#items + 1] = {
                label = "Switch to " .. display_name(name),
                callback = function()
                    state.player = name
                    refresh({})
                end,
            }
        end
    end

    items[#items + 1] = { sep = true }
    items[#items + 1] = {
        label = "Stop",
        callback = function() control("stop") end,
    }

    return {
        width = 280,
        title = "Media — " .. display_name(st.player),
        items = items,
    }
end

return M