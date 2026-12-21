-- audio.lua — default output sink volume/mute/sink picker via pactl.
-- Bar text: "vol NN%" or "vol NN% muted"; "no pactl" when pactl is missing.
-- Icon: M.icon returns a named icon file ("volume"/"mute") when show_icon is
-- set; override with icon / icon_mute (names from icons-path or bundled).
-- Drop-down: volume +/-5%, mute toggle, then one row per output sink
-- (default sink marked with "*"); clicking a sink makes it the default.
-- Requires: pactl (PulseAudio or PipeWire-pulse compatibility).

local M = {}

local SINK = "@DEFAULT_SINK@"

-- Set when the host refreshes the widget after a `pactl subscribe` event
-- line (panel.watch callback); M.text() then re-reads the sink state.
local dirty = false

-- Run a shell command and return trimmed stdout, or nil on failure.
-- panel.exec is provided by the host (src/lua_widget.c); fall back to
-- io.popen so the module also works in a bare lua5.3 interpreter.
local function run(cmd)
    if panel and panel.exec then
        local out = panel.exec(cmd)
        if out == nil then return nil end
        return out
    end
    local p = io.popen(cmd, "r")
    if not p then return nil end
    local out = p:read("*a")
    p:close()
    if out == nil then return nil end
    return (out:gsub("[\r\n]+$", ""))
end

local function shq(s)
    return "'" .. tostring(s):gsub("'", "'\\''") .. "'"
end

-- First "NN%" token in pactl volume output, or nil.
local function first_percent(s)
    if not s then return nil end
    return s:match "(%d+%%)"
end

-- pactl get-sink-volume output looks like:
--   "Volume: front-left: 39321 /  60% / -8.93 dB, ..."
-- Extract the first percentage; nil when pactl failed or output changed.
local function sink_volume()
    local out = run("pactl get-sink-volume " .. SINK .. " 2>/dev/null")
    if not out then return nil end
    return first_percent(out)
end

local function sink_muted()
    local out = run("pactl get-sink-mute " .. SINK .. " 2>/dev/null")
    if not out then return nil end
    return out:match "[Yy]es" ~= nil
end

-- pactl list short sinks: "idx\tname\t..." — second field is the name.
-- Returns a list of {name=...} in order.
local function list_sinks()
    local out = run("pactl list short sinks 2>/dev/null")
    local list = {}
    if not out then return list end
    for line in out:gmatch "[^\r\n]+" do
        local name = line:match "^[^%s]+%s+([^%s]+)"
        if name and name ~= "" then
            list[#list + 1] = { name = name }
        end
    end
    return list
end

-- Default sink name (best effort; falls back to "default").
local function default_sink_name()
    local out = run("pactl get-default-sink 2>/dev/null")
    if out and out ~= "" then
        return (out:gsub("[\r\n]+$", ""))
    end
    return "default"
end

function M.text(opts)
    opts = opts or {}
    dirty = false -- a refresh just happened (event or polling tick)
    local vol = sink_volume()
    if vol == nil then
        return opts.label or "no pactl"
    end
    local muted = sink_muted()
    local s = "vol " .. vol
    if muted then s = s .. " muted" end
    return s
end

function M.icon(opts)
    opts = opts or {}
    if not opts.show_icon then return nil end
    local vol = sink_volume()
    if vol == nil then return opts.icon or "volume" end
    if sink_muted() then
        if opts.icon_mute then return opts.icon_mute end
        return opts.icon or "mute"
    end
    return opts.icon or "volume"
end

function M.tick_ms()
    return 1000
end

-- Event-driven refresh: the host runs `pactl subscribe` and calls this
-- callback with one event line per change; M.text() re-reads the sink state
-- on the next host refresh (triggered right after the callback).
function M.on_event(line)
    dirty = true
end

function M.init(opts)
    -- Watch the PulseAudio/PipeWire event stream when the host provides
    -- panel.watch; the polling tick_ms stays as a fallback.
    if panel and panel.watch then
        panel.watch("pactl subscribe", function(line) M.on_event(line) end)
    end
end

function M.scroll(delta, opts)
    -- Scroll up (delta > 0) raises the volume, scroll down lowers it.
    local step = (delta and delta > 0) and "+5%" or "-5%"
    run("pactl set-sink-volume " .. SINK .. " " .. step .. " 2>/dev/null")
    dirty = true
end

function M.dropdown(opts)
    opts = opts or {}
    local items = {}

    items[#items + 1] = {
        label = "Volume +5%",
        callback = function()
            run("pactl set-sink-volume " .. SINK .. " +5% 2>/dev/null")
        end,
    }
    items[#items + 1] = {
        label = "Volume -5%",
        callback = function()
            run("pactl set-sink-volume " .. SINK .. " -5% 2>/dev/null")
        end,
    }

    local muted = sink_muted()
    items[#items + 1] = {
        label = muted and "Unmute" or "Mute",
        callback = function()
            run("pactl set-sink-mute " .. SINK .. " toggle 2>/dev/null")
        end,
    }

    items[#items + 1] = { sep = true }

    local def = default_sink_name()
    for _, sink in ipairs(list_sinks()) do
        local is_def = (sink.name == def)
        local label = (is_def and "* " or "") .. sink.name
        local name = sink.name
        items[#items + 1] = {
            label = label,
            callback = function()
                -- Sink names from pactl are shell-safe, but quote anyway.
                run("pactl set-default-sink " .. shq(name) .. " 2>/dev/null")
            end,
        }
    end

    return {
        width = 320,
        title = "Audio — " .. default_sink_name(),
        items = items,
    }
end

return M
