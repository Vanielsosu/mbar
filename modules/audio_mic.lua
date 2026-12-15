-- audio_mic.lua — default microphone (source) volume/mute/picker via pactl.
-- Bar text: "mic NN%" or "mic NN% muted"; "no pactl" when pactl is missing.
-- Icon: M.icon returns a named icon file ("mic"/"mic_mute") when show_icon is
-- set; override with icon / icon_mute (names from icons-path or bundled).
-- Drop-down: volume +/-5%, mute toggle, then one row per input source
-- (default source marked with "*"); clicking a source makes it the default.
-- Monitor sources (names ending in ".monitor") are skipped.
-- Requires: pactl (PulseAudio or PipeWire-pulse compatibility).

local M = {}

local SOURCE = "@DEFAULT_SOURCE@"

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

-- First "NN%" token in pactl volume output, or nil.
local function first_percent(s)
    if not s then return nil end
    return s:match "(%d+%%)"
end

local function source_volume()
    local out = run("pactl get-source-volume " .. SOURCE .. " 2>/dev/null")
    if not out then return nil end
    return first_percent(out)
end

local function source_muted()
    local out = run("pactl get-source-mute " .. SOURCE .. " 2>/dev/null")
    if not out then return nil end
    return out:match "[Yy]es" ~= nil
end

-- pactl list short sources: "idx\tname\t..." — second field is the name.
-- Monitor sources are skipped. Returns a list of {name=...} in order.
local function list_sources()
    local out = run("pactl list short sources 2>/dev/null")
    local list = {}
    if not out then return list end
    for line in out:gmatch "[^\r\n]+" do
        local name = line:match "^[^%s]+%s+([^%s]+)"
        if name and name ~= "" and not name:match "%.monitor$" then
            list[#list + 1] = { name = name }
        end
    end
    return list
end

-- Default source name (best effort; falls back to "default").
local function default_source_name()
    local out = run("pactl get-default-source 2>/dev/null")
    if out and out ~= "" then
        return (out:gsub("[\r\n]+$", ""))
    end
    return "default"
end

function M.text(opts)
    opts = opts or {}
    local vol = source_volume()
    if vol == nil then
        return opts.label or "no pactl"
    end
    local muted = source_muted()
    local s = "mic " .. vol
    if muted then s = s .. " muted" end
    return s
end

function M.icon(opts)
    opts = opts or {}
    if not opts.show_icon then return nil end
    local vol = source_volume()
    if vol == nil then return opts.icon or "mic" end
    if source_muted() then
        if opts.icon_mute then return opts.icon_mute end
        return opts.icon or "mic_mute"
    end
    return opts.icon or "mic"
end

function M.tick_ms()
    return 1000
end

function M.dropdown(opts)
    opts = opts or {}
    local items = {}

    items[#items + 1] = {
        label = "Volume +5%",
        callback = function()
            run("pactl set-source-volume " .. SOURCE .. " +5% 2>/dev/null")
        end,
    }
    items[#items + 1] = {
        label = "Volume -5%",
        callback = function()
            run("pactl set-source-volume " .. SOURCE .. " -5% 2>/dev/null")
        end,
    }

    local muted = source_muted()
    items[#items + 1] = {
        label = muted and "Unmute" or "Mute",
        callback = function()
            run("pactl set-source-mute " .. SOURCE .. " toggle 2>/dev/null")
        end,
    }

    items[#items + 1] = { sep = true }

    local def = default_source_name()
    for _, src in ipairs(list_sources()) do
        local is_def = (src.name == def)
        local label = (is_def and "* " or "") .. src.name
        local name = src.name
        items[#items + 1] = {
            label = label,
            callback = function()
                -- Source names from pactl are shell-safe, but quote anyway.
                run("pactl set-default-source '" .. name .. "' 2>/dev/null")
            end,
        }
    end

    return {
        width = 320,
        title = "Microphone — " .. default_source_name(),
        items = items,
    }
end

return M
