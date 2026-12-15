-- mpris.lua — MPRIS media player widget (playerctl preferred, gdbus fallback).
-- Bar text: "<title> — <artist>" (truncated to max_chars, default 28) or
-- opts.label / "Nothing playing" when nothing is playing.
-- Icon: "play"/"pause" named icons when show_icon is set (host falls back
-- to text gracefully when the icon file is missing).
-- Click: left toggles play/pause; right returns false (bar opens dropdown).
-- Scroll: up -> next track, down -> previous track.
-- Drop-down: Play/Pause, Next, Previous, per-player switch rows, Stop.
-- Requires: playerctl OR gdbus (glib2) + a session D-Bus with MPRIS players.

local M = {}

local BUS = "org.mpris.MediaPlayer2."
local OBJ = "/org/mpris/MediaPlayer2"
local IFACE = "org.mpris.MediaPlayer2.Player"

-- Module-level state: cached refresh + the player selected from the
-- drop-down (callbacks cannot persist opts, so we keep it here).
local state = {
    player = nil,   -- full bus name, e.g. "org.mpris.MediaPlayer2.vlc"
    status = nil,   -- "Playing" | "Paused" | "Stopped" | nil
    title = nil,
    artist = nil,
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

-- Trim trailing whitespace/newlines.
local function trim(s)
    if not s then return "" end
    return (s:gsub("^%s+", ""):gsub("%s+$", ""))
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

-- Last path component of a bus name ("org.mpris.MediaPlayer2.vlc" -> "vlc").
local function short_name(busname)
    if not busname then return "no player" end
    local name = busname:match("([^%.]+)$")
    return name ~= "" and name or busname
end

-- First MPRIS bus name in gdbus ListNames output, or nil.
local function discover_player()
    local out = run("gdbus call --session --dest org.freedesktop.DBus " ..
        "--object-path /org/freedesktop/DBus --method " ..
        "org.freedesktop.DBus.ListNames 2>/dev/null")
    if out == "" then return nil end
    return out:match("(" .. BUS:gsub("%.", "%%.") .. "[%w%._%-]+)")
end

-- Resolve the bus name to use: explicit opts.player (full name or suffix),
-- else the drop-down selection, else auto-discovery.
local function resolve_player(opts)
    opts = opts or {}
    local p = opts.player or state.player
    if p then
        if not p:find("^org%.") then p = BUS .. p end
        return p
    end
    return discover_player()
end

-- gdbus Properties.Get of a Player property; returns trimmed string or nil.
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

-- Refresh the module-level state table. Nothing is cached between calls
-- (like audio.lua), so tests can swap canned panel.exec output freely.
local function refresh(opts)
    opts = opts or {}

    -- playerctl path first: status, then metadata.
    local pc = run("playerctl status 2>/dev/null")
    if pc:match("Playing") or pc:match("Paused") or pc:match("Stopped") then
        state.status = pc:match("(Playing)") or pc:match("(Paused)")
            or pc:match("(Stopped)")
        local meta = run("playerctl metadata --format " ..
            shq("{{title}}|{{artist}}") .. " 2>/dev/null")
        local title, artist = meta:match("^([^|]*)|(.*)$")
        if title and title ~= "" then
            state.title = title
            if artist and artist ~= "" then state.artist = artist end
        end
        return state
    end

    -- gdbus fallback.
    local busname = resolve_player(opts)
    state.player = busname
    state.status = nil
    state.title = nil
    state.artist = nil
    if not busname then return state end

    local st = parse_status(gdbus_get(busname, "PlaybackStatus"))
    if st then state.status = st end
    local meta = gdbus_get(busname, "Metadata")
    state.title = parse_title(meta)
    state.artist = parse_artist(meta)
    return state
end

-- Send a control command. action: play-pause|play|pause|next|previous|stop.
local function control(action)
    local pc = run("playerctl status 2>/dev/null")
    if pc:match("(Playing)") or pc:match("(Paused)") then
        return run("playerctl " .. action .. " 2>/dev/null")
    end
    local busname = state.player or discover_player()
    if not busname then return "" end
    local method
    if action == "play-pause" then method = "PlayPause"
    elseif action == "play" then method = "Play"
    elseif action == "pause" then method = "Pause"
    elseif action == "next" then method = "Next"
    elseif action == "previous" then method = "Previous"
    elseif action == "stop" then method = "Stop"
    else return "" end
    return run("gdbus call --session --dest " .. shq(busname) ..
        " --object-path " .. OBJ .. " --method " .. IFACE .. "." ..
        method .. " 2>/dev/null")
end

-- UTF-8-safe truncate with an ellipsis when cut.
local function truncate_ellipsis(s, max)
    if not s or #s <= max then return s end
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

function M.icon(opts)
    opts = opts or {}
    if not opts.show_icon then return nil end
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

-- List of MPRIS bus names found on the session bus (may be empty).
local function list_players()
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
        for _, busname in ipairs(players) do
            local name = short_name(busname)
            items[#items + 1] = {
                label = "Switch to " .. name,
                callback = function()
                    state.player = busname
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
        title = "Media — " .. short_name(st.player),
        items = items,
    }
end

return M