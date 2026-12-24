-- _pactl.lua — parameterized PulseAudio/PipeWire pactl widget factory.
-- Shared by modules/audio.lua (sink) and modules/audio_mic.lua (source).
-- Uses event-driven `pactl subscribe` + coalesced single-fork `panel.exec_async`
-- refreshes so M.text() and M.icon() never block on subprocesses.

local U = require("_util")

local P = {}

local MUTE_SEP = "---MUTE---"

-- Create a pactl widget module.
-- `get_panel` returns the calling widget's per-module `panel` table (required
-- because helper modules loaded via require() live in the global environment).
function P.make(get_panel, cfg)
    cfg = cfg or {}
    local kind              = cfg.kind or "sink"
    local target            = cfg.target or (kind == "source" and "@DEFAULT_SOURCE@" or "@DEFAULT_SINK@")
    local prefix            = cfg.prefix or (kind == "source" and "mic " or "vol ")
    local default_icon      = cfg.default_icon or (kind == "source" and "mic" or "volume")
    local default_mute_icon = cfg.default_mute_icon or (kind == "source" and "mic_mute" or "mute")
    local dropdown_title    = cfg.dropdown_title or (kind == "source" and "Microphone" or "Audio")
    local skip_monitors     = cfg.skip_monitors == true
    local step_default      = cfg.step_default or 5
    local tick_interval     = cfg.tick_ms or 30000
    local stale_ms          = cfg.stale_ms or 25000

    local kind_plural       = kind .. "s"
    local refresh_cmd       = string.format(
        "pactl get-%s-volume %s 2>/dev/null; printf '\\n%s\\n'; pactl get-%s-mute %s 2>/dev/null",
        kind, target, MUTE_SEP, kind, target
    )
    local ev_kind_pat       = "%f[%w_-]" .. kind .. "%f[^%w_-]"
    local ev_server_pat     = "%f[%w_-]server%f[^%w_-]"

    local M = {}

    local state = {
        vol             = nil,
        muted           = false,
        initialized     = false,
        inflight        = false,
        pending_refresh = false,
        last_refresh_ms = nil,
    }

    local function now_ms()
        local p = get_panel()
        return (p and p.now) and p.now() or 0
    end

    local function is_stale()
        if not state.last_refresh_ms then return true end
        local elapsed = now_ms() - state.last_refresh_ms
        return elapsed < 0 or elapsed >= stale_ms
    end

    local function parse_state(out)
        if not out or out == "" then
            return nil, false
        end
        local s, e = out:find(MUTE_SEP, 1, true)
        local vol_part, mute_part
        if s then
            vol_part = out:sub(1, s - 1)
            mute_part = out:sub(e + 1)
        else
            vol_part = out
            mute_part = out
        end
        local vol = vol_part:match("(%d+%%)")
        local muted = mute_part:match("[Yy]es") ~= nil
        return vol, muted
    end

    local function refresh_async()
        if state.inflight then
            state.pending_refresh = true
            return
        end
        state.inflight = true
        U.exec_async(get_panel(), refresh_cmd, function(out)
            local vol, muted = parse_state(out)
            state.vol = vol
            state.muted = muted
            state.initialized = true
            state.last_refresh_ms = now_ms()
            state.inflight = false
            if state.pending_refresh then
                state.pending_refresh = false
                refresh_async()
            end
        end)
    end

    local function run_action(cmd)
        U.exec_async(get_panel(), cmd, function()
            refresh_async()
        end)
    end

    local function is_relevant_event(line)
        if type(line) ~= "string" or line == "" then return true end
        local l = line:lower()
        return l:match(ev_kind_pat) ~= nil or l:match(ev_server_pat) ~= nil
    end

    local function list_devices()
        local out = U.exec(get_panel(), "pactl list short " .. kind_plural .. " 2>/dev/null")
        local list = {}
        if not out then return list end
        for line in out:gmatch("[^\r\n]+") do
            local name = line:match("^[^%s]+%s+([^%s]+)")
            if name and name ~= ""
               and (not skip_monitors or not name:match("%.monitor$")) then
                list[#list + 1] = { name = name }
            end
        end
        return list
    end

    local function default_device_name()
        local out = U.exec(get_panel(), "pactl get-default-" .. kind .. " 2>/dev/null")
        if out and out ~= "" then
            return U.trim(out)
        end
        return "default"
    end

    function M.text(opts)
        opts = opts or {}
        if not state.inflight and (not state.initialized or is_stale()) then
            refresh_async()
        end
        if state.vol == nil then
            return opts.label or "no pactl"
        end
        local s = prefix .. state.vol
        if state.muted then s = s .. " muted" end
        return s
    end

    function M.icon(opts)
        opts = opts or {}
        if not U.opt_bool(opts.show_icon, false) then return nil end
        if state.vol == nil then return opts.icon or default_icon end
        if state.muted then
            if opts.icon_mute then return opts.icon_mute end
            return opts.icon or default_mute_icon
        end
        return opts.icon or default_icon
    end

    function M.tick_ms()
        return tick_interval
    end

    function M.on_event(line)
        if is_relevant_event(line) then
            refresh_async()
        end
    end

    function M.init(_opts)
        local p = get_panel()
        if p and p.watch then
            p.watch("pactl subscribe", function(line) M.on_event(line) end)
        end
        refresh_async()
    end

    function M.click(button, _x, _y, _opts)
        local p = get_panel()
        local middle = (p and p.BTN_MIDDLE) or 0x112
        if button == middle then
            run_action("pactl set-" .. kind .. "-mute " .. target .. " toggle 2>/dev/null")
            return true
        end
        return false
    end

    function M.scroll(delta, opts)
        local step = U.opt_num(opts and opts.step, step_default)
        local sign = (delta and delta > 0) and "+" or "-"
        run_action("pactl set-" .. kind .. "-volume " .. target .. " " ..
                   sign .. tostring(step) .. "% 2>/dev/null")
    end

    function M.dropdown(opts)
        opts = opts or {}
        local step = U.opt_num(opts.step, step_default)
        local items = {}

        items[#items + 1] = {
            label = "Volume +" .. tostring(step) .. "%",
            callback = function()
                run_action("pactl set-" .. kind .. "-volume " .. target ..
                           " +" .. tostring(step) .. "% 2>/dev/null")
            end,
        }
        items[#items + 1] = {
            label = "Volume -" .. tostring(step) .. "%",
            callback = function()
                run_action("pactl set-" .. kind .. "-volume " .. target ..
                           " -" .. tostring(step) .. "% 2>/dev/null")
            end,
        }

        if not state.initialized then
            local vol, muted = parse_state(U.exec(get_panel(), refresh_cmd))
            state.vol = vol
            state.muted = muted
            state.initialized = true
            state.last_refresh_ms = now_ms()
        end

        items[#items + 1] = {
            label = state.muted and "Unmute" or "Mute",
            callback = function()
                run_action("pactl set-" .. kind .. "-mute " .. target .. " toggle 2>/dev/null")
            end,
        }

        items[#items + 1] = { sep = true }

        local def = default_device_name()
        for _, dev in ipairs(list_devices()) do
            local is_def = (dev.name == def)
            local label = (is_def and "* " or "") .. dev.name
            local name = dev.name
            items[#items + 1] = {
                label = label,
                callback = function()
                    run_action("pactl set-default-" .. kind .. " " .. U.shq(name) .. " 2>/dev/null")
                end,
            }
        end

        return {
            width = 320,
            title = dropdown_title .. " — " .. def,
            items = items,
        }
    end

    return M
end

return P
