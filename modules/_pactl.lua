-- _pactl.lua — parameterized PulseAudio/PipeWire pactl widget factory.
-- Shared by modules/audio.lua (sink) and modules/audio_mic.lua (source).
-- Uses event-driven `LC_ALL=C pactl subscribe` + coalesced single-fork
-- `panel.exec_async` refreshes so M.text(), M.icon(), and M.dropdown()
-- never block on subprocesses.

local U = require("_util")

local P = {}

local MUTE_SEP    = "---MUTE---"
local DEF_SEP     = "---DEF---"
local DEVS_SEP    = "---DEVS---"
local STREAMS_SEP = "---STREAMS---"

local function pat_escape(s)
    return (tostring(s):gsub("([%^%$%(%)%%%.%[%]%*%+%-%?])", "%%%1"))
end

local function unescape_prop(s)
    if not s then return nil end
    return (s:gsub('\\(["\\])', "%1"))
end

local function clamp_pct(v)
    local n = tonumber(v) or 0
    n = math.floor(n + 0.5)
    if n < 0 then return 0 end
    if n > 150 then return 150 end
    return n
end

-- Average all channel percentages (`NN%`) on a pactl Volume: line.
-- Returns rounded integer vol_num and "NN%" string, or nil, nil if absent.
local function parse_avg_volume(s)
    if not s or s == "" then return nil, nil end
    local sum, count = 0, 0
    for pct in s:gmatch("(%d+)%%") do
        sum = sum + tonumber(pct)
        count = count + 1
    end
    if count == 0 then return nil, nil end
    local avg = math.floor(sum / count + 0.5)
    return avg, avg .. "%"
end

local function slice_sections(out)
    local seps = { MUTE_SEP, DEF_SEP, DEVS_SEP, STREAMS_SEP }
    local keys = { "mute", "def", "devs", "streams" }
    local positions = {}
    for i, sep in ipairs(seps) do
        local s, e = out:find(sep, 1, true)
        if s then
            positions[#positions + 1] = { key = keys[i], s = s, e = e }
        end
    end
    table.sort(positions, function(a, b) return a.s < b.s end)
    local sections = {}
    if #positions == 0 then
        sections.vol = out
        sections.mute = out
        return sections
    end
    sections.vol = out:sub(1, positions[1].s - 1)
    for i, p in ipairs(positions) do
        local next_s = positions[i + 1] and (positions[i + 1].s - 1) or #out
        sections[p.key] = out:sub(p.e + 1, next_s)
    end
    return sections
end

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

    local kind_plural        = kind .. "s"
    local stream_kind        = (kind == "source") and "source-output" or "sink-input"
    local stream_kind_plural = stream_kind .. "s"
    local stream_hdr_pat     = (kind == "source") and "^Source Output #(%d+)" or "^Sink Input #(%d+)"
    local stream_owner_pat   = (kind == "source") and "^%s+Source:%s*(%d+)%s*$" or "^%s+Sink:%s*(%d+)%s*$"
    local dev_hdr_pat        = (kind == "source") and "^Source #(%d+)" or "^Sink #(%d+)"

    local dev_grep =
        "grep -E '^(Sink|Source) #[0-9]+|^[[:space:]]+(Name|Description): " ..
        "|^[[:space:]]+node\\.description[[:space:]]*=[[:space:]]*'"
    local stream_grep =
        "grep -E '^(Sink Input|Source Output) #[0-9]+|^[[:space:]]+(Sink|Source|Mute|Volume): " ..
        "|^[[:space:]]+(application\\.name|media\\.name|application\\.process\\.binary|node\\.description)[[:space:]]*=[[:space:]]*'"

    local refresh_cmd = table.concat({
        U.lc_c("pactl get-" .. kind .. "-volume " .. target .. " 2>/dev/null"),
        "printf '\\n" .. MUTE_SEP .. "\\n'",
        U.lc_c("pactl get-" .. kind .. "-mute " .. target .. " 2>/dev/null"),
        "printf '\\n" .. DEF_SEP .. "\\n'",
        U.lc_c("pactl get-default-" .. kind .. " 2>/dev/null"),
        "printf '\\n" .. DEVS_SEP .. "\\n'",
        U.lc_c("pactl list " .. kind_plural .. " 2>/dev/null") .. " | " .. U.lc_c(dev_grep),
        "printf '\\n" .. STREAMS_SEP .. "\\n'",
        U.lc_c("pactl list " .. stream_kind_plural .. " 2>/dev/null") .. " | " .. U.lc_c(stream_grep),
    }, "; ")

    local ev_kind_pat        = "%f[%w_-]" .. pat_escape(kind) .. "%f[^%w_-]"
    local ev_stream_kind_pat = "%f[%w_-]" .. pat_escape(stream_kind) .. "%f[^%w_-]"
    local ev_server_pat      = "%f[%w_-]server%f[^%w_-]"

    local M = {}

    local state = {
        vol             = nil,
        vol_num         = nil,
        muted           = false,
        default_dev     = nil,
        devices         = {},
        streams         = {},
        expanded_stream = nil,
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

    local function parse_devices(out)
        local list = {}
        if not out or out == "" then return list end
        local cur = nil
        local function flush()
            if not cur or not cur.name or cur.name == "" then return end
            if skip_monitors and cur.name:match("%.monitor$") then return end
            local desc = cur.desc
            if not desc or desc == "" then desc = cur.node_desc end
            if not desc or desc == "" then desc = cur.name end
            list[#list + 1] = {
                index = cur.index,
                name  = cur.name,
                desc  = desc,
            }
        end
        for line in out:gmatch("[^\r\n]+") do
            local idx = line:match(dev_hdr_pat)
            if idx then
                flush()
                cur = { index = tonumber(idx) }
            elseif cur then
                local name = line:match("^%s+Name:%s*(.-)%s*$")
                if name and name ~= "" then
                    cur.name = name
                else
                    local desc = line:match("^%s+Description:%s*(.-)%s*$")
                    if desc and desc ~= "" then
                        cur.desc = desc
                    else
                        local nd = line:match('^%s+node%.description%s*=%s*"(.*)"%s*$')
                        if nd and nd ~= "" then
                            cur.node_desc = unescape_prop(nd)
                        end
                    end
                end
            end
        end
        flush()
        return list
    end

    local function parse_streams(out, devices)
        local list = {}
        if not out or out == "" then return list end
        local dev_by_idx = {}
        if devices then
            for _, d in ipairs(devices) do
                if d.index ~= nil then
                    dev_by_idx[d.index] = d.name
                end
            end
        end
        local cur = nil
        local function flush()
            if not cur or cur.id == nil then return end
            local display = cur.app_name
            if not display or display == "" then display = cur.media_name end
            if not display or display == "" then display = cur.proc_bin end
            if not display or display == "" then display = cur.node_desc end
            if not display or display == "" then display = "Stream #" .. tostring(cur.id) end
            list[#list + 1] = {
                id           = cur.id,
                dev_index    = cur.dev_index,
                dev_name     = (cur.dev_index ~= nil) and dev_by_idx[cur.dev_index] or nil,
                muted        = cur.muted == true,
                vol_num      = cur.vol_num or 0,
                display_name = display,
            }
        end
        for line in out:gmatch("[^\r\n]+") do
            local sid = line:match(stream_hdr_pat)
            if sid then
                flush()
                cur = { id = tonumber(sid), muted = false, vol_num = 0 }
            elseif cur then
                local owner = line:match(stream_owner_pat)
                if owner then
                    cur.dev_index = tonumber(owner)
                else
                    local mute_val = line:match("^%s+Mute:%s*(.+)$")
                    if mute_val then
                        cur.muted = mute_val:match("[Yy]es") ~= nil
                    else
                        local vol_val = line:match("^%s+Volume:%s*(.+)$")
                        if vol_val then
                            local avg = parse_avg_volume(vol_val)
                            if avg ~= nil then cur.vol_num = avg end
                        else
                            local app = line:match('^%s+application%.name%s*=%s*"(.*)"%s*$')
                            if app and app ~= "" then
                                cur.app_name = unescape_prop(app)
                            else
                                local med = line:match('^%s+media%.name%s*=%s*"(.*)"%s*$')
                                if med and med ~= "" then
                                    cur.media_name = unescape_prop(med)
                                else
                                    local bin = line:match('^%s+application%.process%.binary%s*=%s*"(.*)"%s*$')
                                    if bin and bin ~= "" then
                                        cur.proc_bin = unescape_prop(bin)
                                    else
                                        local nd = line:match('^%s+node%.description%s*=%s*"(.*)"%s*$')
                                        if nd and nd ~= "" then
                                            cur.node_desc = unescape_prop(nd)
                                        end
                                    end
                                end
                            end
                        end
                    end
                end
            end
        end
        flush()
        return list
    end

    local function parse_state(out)
        if not out or out == "" then
            return nil, nil, false, nil, {}, {}
        end
        local sections = slice_sections(out)
        local vol_num, vol = parse_avg_volume(sections.vol)
        local muted = (sections.mute and sections.mute:match("[Yy]es") ~= nil) or false
        local def = nil
        if sections.def then
            local t = U.trim(sections.def)
            if t ~= "" then def = t end
        end
        local devices = parse_devices(sections.devs)
        local streams = parse_streams(sections.streams, devices)
        return vol_num, vol, muted, def, devices, streams
    end

    local function active_device_desc()
        local def = state.default_dev
        if def and def ~= "" then
            for _, dev in ipairs(state.devices) do
                if dev.name == def and dev.desc and dev.desc ~= "" then
                    return dev.desc
                end
            end
            return def
        end
        return "default"
    end

    local function refresh_async()
        if state.inflight then
            state.pending_refresh = true
            return
        end
        state.inflight = true
        U.exec_async(get_panel(), refresh_cmd, function(out)
            local vol_num, vol, muted, def, devices, streams = parse_state(out)
            state.vol_num = vol_num
            state.vol = vol
            state.muted = muted
            state.default_dev = def
            state.devices = devices
            state.streams = streams
            if state.expanded_stream ~= nil then
                local still_present = false
                for _, st in ipairs(streams) do
                    if st.id == state.expanded_stream then
                        still_present = true
                        break
                    end
                end
                if not still_present then
                    state.expanded_stream = nil
                end
            end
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
        return l:match(ev_kind_pat) ~= nil
            or l:match(ev_stream_kind_pat) ~= nil
            or l:match(ev_server_pat) ~= nil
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
            p.watch(U.lc_c("pactl subscribe"), function(line) M.on_event(line) end)
        end
        refresh_async()
    end

    function M.click(button, _x, _y, _opts)
        local p = get_panel()
        local middle = (p and p.BTN_MIDDLE) or 0x112
        if button == middle then
            run_action(U.lc_c("pactl set-" .. kind .. "-mute " .. target .. " toggle 2>/dev/null"))
            return true
        end
        return false
    end

    function M.scroll(delta, opts)
        local step = U.opt_num(opts and opts.step, step_default)
        local sign = (delta and delta > 0) and "+" or "-"
        run_action(U.lc_c("pactl set-" .. kind .. "-volume " .. target .. " " ..
                          sign .. tostring(step) .. "% 2>/dev/null"))
    end

    function M.dropdown(_opts)
        if not state.inflight and (not state.initialized or is_stale()) then
            refresh_async()
        end

        local active_desc = active_device_desc()
        local master_vol = state.vol_num or 0

        local master_card = {
            type = "card",
            title = "Master",
            items = {
                {
                    type = "slider",
                    label = active_desc,
                    value = master_vol,
                    min = 0,
                    max = 150,
                    mark = 100,
                    warn_above = true,
                    value_text = master_vol .. "%",
                    icon = state.muted and default_mute_icon or default_icon,
                    muted = state.muted,
                    on_mute = function()
                        state.muted = not state.muted
                        run_action(U.lc_c("pactl set-" .. kind .. "-mute " .. target .. " toggle 2>/dev/null"))
                    end,
                    on_change = function(v)
                        local pct = clamp_pct(v)
                        state.vol_num = pct
                        state.vol = pct .. "%"
                        U.exec_async(get_panel(),
                            U.lc_c("pactl set-" .. kind .. "-volume " .. target .. " " .. pct .. "% 2>/dev/null"))
                    end,
                    on_commit = function(v)
                        local pct = clamp_pct(v)
                        state.vol_num = pct
                        state.vol = pct .. "%"
                        run_action(U.lc_c("pactl set-" .. kind .. "-volume " .. target .. " " .. pct .. "% 2>/dev/null"))
                    end,
                },
            },
        }

        local device_items = {}
        if #state.devices == 0 then
            device_items[#device_items + 1] = {
                label = kind == "source" and "No input devices" or "No output devices",
                muted = true,
            }
        else
            for _, dev in ipairs(state.devices) do
                local name = dev.name
                device_items[#device_items + 1] = {
                    label = dev.desc,
                    active = (name == state.default_dev),
                    callback = function()
                        state.default_dev = name
                        run_action(U.lc_c("pactl set-default-" .. kind .. " " .. U.shq(name) .. " 2>/dev/null"))
                    end,
                }
            end
        end

        local devices_card = {
            type = "card",
            title = kind == "source" and "Input Devices" or "Output Devices",
            items = device_items,
        }

        local stream_items = {}
        if #state.streams == 0 then
            stream_items[#stream_items + 1] = {
                label = kind == "source" and "No apps recording" or "No apps playing",
                muted = true,
            }
        else
            local multi_dev = #state.devices > 1
            for _, stream in ipairs(state.streams) do
                local sid = stream.id
                local is_expanded = multi_dev and (state.expanded_stream == sid)
                local row = {
                    type = "slider",
                    label = stream.display_name,
                    value = stream.vol_num,
                    min = 0,
                    max = 150,
                    mark = 100,
                    warn_above = true,
                    value_text = stream.vol_num .. "%",
                    muted = stream.muted,
                    icon = stream.muted and default_mute_icon or default_icon,
                    on_mute = function()
                        stream.muted = not stream.muted
                        run_action(U.lc_c("pactl set-" .. stream_kind .. "-mute " .. sid .. " toggle 2>/dev/null"))
                    end,
                    on_change = function(v)
                        local pct = clamp_pct(v)
                        stream.vol_num = pct
                        U.exec_async(get_panel(),
                            U.lc_c("pactl set-" .. stream_kind .. "-volume " .. sid .. " " .. pct .. "% 2>/dev/null"))
                    end,
                    on_commit = function(v)
                        local pct = clamp_pct(v)
                        stream.vol_num = pct
                        run_action(U.lc_c("pactl set-" .. stream_kind .. "-volume " .. sid .. " " .. pct .. "% 2>/dev/null"))
                    end,
                }
                if multi_dev then
                    row.action_label = is_expanded and "▾" or "⇄"
                    row.action_active = is_expanded
                    row.action_callback = function()
                        if state.expanded_stream == sid then
                            state.expanded_stream = nil
                        else
                            state.expanded_stream = sid
                        end
                    end
                end
                stream_items[#stream_items + 1] = row

                if is_expanded then
                    for _, dev in ipairs(state.devices) do
                        local dname = dev.name
                        local dindex = dev.index
                        stream_items[#stream_items + 1] = {
                            label = "→ " .. dev.desc,
                            active = ((dindex ~= nil and dindex == stream.dev_index)
                                      or (stream.dev_name ~= nil and dname == stream.dev_name)),
                            callback = function()
                                stream.dev_index = dindex
                                stream.dev_name = dname
                                state.expanded_stream = nil
                                run_action(U.lc_c("pactl move-" .. stream_kind .. " " .. sid .. " " .. U.shq(dname) .. " 2>/dev/null"))
                            end,
                        }
                    end
                end
            end
        end

        local streams_card = {
            type = "card",
            title = kind == "source" and "Recording" or "Applications",
            items = stream_items,
        }

        return {
            width = 340,
            title = dropdown_title .. " — " .. active_desc,
            items = { master_card, devices_card, streams_card },
        }
    end

    return M
end

return P
