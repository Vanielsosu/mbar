-- network.lua — NetworkManager status + connection picker via nmcli.
-- Bar text: primary active connection — "<SSID> <signal>%" for wifi,
-- the connection name for ethernet (device name as fallback), "offline"
-- when nothing is up, "no nmcli" when nmcli is missing or fails.
-- Events: `nmcli monitor` drives coalesced async refreshes (`panel.exec_async`),
-- so M.text() and M.icon() read cached state with zero blocking forks.
-- Requires: nmcli (NetworkManager).

local U = require("_util")

local M = {}

local STALE_MS = 25000

local state = {
    initialized     = false,
    inflight        = false,
    pending_refresh = false,
    last_refresh_ms = nil,
    has_nmcli       = false,
    primary         = nil,
    wifi_net        = nil,
}

local function now_ms()
    return (panel and panel.now) and panel.now() or 0
end

local function is_stale()
    if not state.last_refresh_ms then return true end
    local elapsed = now_ms() - state.last_refresh_ms
    return elapsed < 0 or elapsed >= STALE_MS
end

-- Split one nmcli -t output line on unescaped ':' only, preserving
-- literal backslashes (\\ -> \) and escaped colons (\: -> :).
local function fields(line)
    local out, cur = {}, {}
    local i = 1
    while i <= #line do
        local c = line:sub(i, i)
        if c == "\\" and i < #line then
            cur[#cur + 1] = line:sub(i + 1, i + 1)
            i = i + 2
        elseif c == ":" then
            out[#out + 1] = table.concat(cur)
            cur = {}
            i = i + 1
        else
            cur[#cur + 1] = c
            i = i + 1
        end
    end
    out[#out + 1] = table.concat(cur)
    return out
end

local function parse_devices(out)
    local list = {}
    if not out then return list end
    for line in out:gmatch("[^\r\n]+") do
        local f = fields(line)
        local dev = f[1] or ""
        if dev ~= "" and dev ~= "lo" and f[2] ~= "loopback" then
            list[#list + 1] = {
                device     = dev,
                type       = f[2] or "",
                state      = f[3] or "",
                connection = f[4] or "",
            }
        end
    end
    return list
end

local function parse_wifi(out)
    local list = {}
    if not out then return list end
    for line in out:gmatch("[^\r\n]+") do
        local f = fields(line)
        local ssid = f[2] or ""
        if ssid ~= "" then
            list[#list + 1] = {
                in_use   = ((f[1] or ""):find("*", 1, true) ~= nil),
                ssid     = ssid,
                signal   = f[3] or "",
                security = f[4] or "",
            }
        end
    end
    return list
end

local function parse_active_connections(out)
    local list = {}
    if not out then return list end
    for line in out:gmatch("[^\r\n]+") do
        local f = fields(line)
        local name = f[1] or ""
        local ctype = f[2] or ""
        if name ~= "" and name ~= "lo" and ctype ~= "loopback" then
            list[#list + 1] = { name = name, type = ctype, device = f[3] or "" }
        end
    end
    return list
end

local function parse_all_connections(out)
    local list = {}
    if not out then return list end
    for line in out:gmatch("[^\r\n]+") do
        local f = fields(line)
        local name = f[1] or ""
        local ctype = f[2] or ""
        if name ~= "" and ctype ~= "loopback" then
            list[#list + 1] = { name = name, type = ctype }
        end
    end
    return list
end

-- First device whose state starts with "connected" (covers
-- "connected (externally)"), ethernet preferred over wifi.
local function primary_device(devices)
    local up, up_wifi
    for _, d in ipairs(devices) do
        if d.state:sub(1, 9) == "connected" then
            if d.type == "ethernet" and not up then
                up = d
            elseif d.type == "wifi" and not up_wifi then
                up_wifi = d
            end
        end
    end
    return up or up_wifi
end

local function first_in_use(wifi_entries)
    for _, n in ipairs(wifi_entries) do
        if n.in_use then return n end
    end
    return nil
end

local refresh_async

local function finish_refresh(devices, primary, wifi_net)
    state.has_nmcli = (#devices > 0)
    state.primary = primary
    state.wifi_net = wifi_net
    state.initialized = true
    state.last_refresh_ms = now_ms()
    state.inflight = false
    if state.pending_refresh then
        state.pending_refresh = false
        refresh_async()
    end
end

refresh_async = function()
    if state.inflight then
        state.pending_refresh = true
        return
    end
    state.inflight = true
    U.exec_async(panel,
        "nmcli -t -f DEVICE,TYPE,STATE,CONNECTION device status 2>/dev/null",
        function(out)
            local devices = parse_devices(out)
            local d = primary_device(devices)
            if d and d.type == "wifi" then
                U.exec_async(panel,
                    "nmcli -t -f IN-USE,SSID,SIGNAL,SECURITY device wifi list 2>/dev/null",
                    function(wout)
                        finish_refresh(devices, d, first_in_use(parse_wifi(wout)))
                    end)
            else
                finish_refresh(devices, d, nil)
            end
        end)
end

local function run_action(cmd)
    U.exec_async(panel, cmd, function()
        refresh_async()
    end)
end

function M.text(opts)
    opts = opts or {}
    if not state.inflight and (not state.initialized or is_stale()) then
        refresh_async()
    end
    if not state.has_nmcli then
        return opts.label or "no nmcli"
    end

    local body
    local d = state.primary
    if d == nil then
        body = "offline"
    elseif d.type == "wifi" then
        local net = state.wifi_net
        if net then
            body = net.ssid
            local sig = tonumber(net.signal)
            if sig and sig > 0 then body = body .. " " .. sig .. "%" end
        else
            body = d.connection ~= "" and d.connection or d.device
        end
    else
        body = d.connection ~= "" and d.connection or d.device
    end

    return U.truncate_utf8(body, U.opt_num(opts.max_chars, 24), false)
end

function M.icon(opts)
    opts = opts or {}
    if not U.opt_bool(opts.show_icon, false) then return nil end
    if not state.has_nmcli then return nil end
    local d = state.primary
    if d == nil then return opts.icon_offline or opts.icon or "offline" end
    if d.type == "wifi" then return opts.icon_wifi or opts.icon or "wifi" end
    return opts.icon_ethernet or opts.icon or "ethernet"
end

function M.tick_ms()
    return 30000
end

function M.on_event(_line)
    refresh_async()
end

function M.init(_opts)
    if panel and panel.watch then
        panel.watch("nmcli monitor", function(line) M.on_event(line) end)
    end
    refresh_async()
end

function M.dropdown(opts)
    opts = opts or {}
    local devices = parse_devices(U.exec(panel,
        "nmcli -t -f DEVICE,TYPE,STATE,CONNECTION device status 2>/dev/null"))
    if #devices == 0 then
        state.has_nmcli = false
        state.primary = nil
        state.wifi_net = nil
        state.initialized = true
        state.last_refresh_ms = now_ms()
        return {
            width = 340,
            title = "Network",
            items = {
                { label = "nmcli not available" },
                { label = "Install NetworkManager" },
            },
        }
    end

    local items = {}
    local active = parse_active_connections(U.exec(panel,
        "nmcli -t -f NAME,TYPE,DEVICE connection show --active 2>/dev/null"))
    local active_names = {}
    for _, c in ipairs(active) do active_names[c.name] = true end

    for _, c in ipairs(active) do
        local name = c.name
        items[#items + 1] = {
            label = "Disconnect " .. name,
            callback = function()
                run_action("nmcli connection down " .. U.shq(name) .. " 2>/dev/null")
            end,
        }
    end

    local max_profiles = U.opt_num(opts.max_profiles, 6)
    local shown = 0
    for _, c in ipairs(parse_all_connections(U.exec(panel,
            "nmcli -t -f NAME,TYPE connection show 2>/dev/null"))) do
        if shown >= max_profiles then break end
        if not active_names[c.name] then
            shown = shown + 1
            local name = c.name
            items[#items + 1] = {
                label = "Connect " .. name,
                callback = function()
                    run_action("nmcli connection up " .. U.shq(name) .. " 2>/dev/null")
                end,
            }
        end
    end

    items[#items + 1] = { sep = true }

    local has_wifi = false
    for _, d in ipairs(devices) do
        if d.type == "wifi" then has_wifi = true; break end
    end
    local wifi_entries = {}
    if has_wifi then
        wifi_entries = parse_wifi(U.exec(panel,
            "nmcli -t -f IN-USE,SSID,SIGNAL,SECURITY device wifi list 2>/dev/null"))
        local max_wifi = U.opt_num(opts.max_wifi, 8)
        local n = 0
        for _, net in ipairs(wifi_entries) do
            if n >= max_wifi then break end
            n = n + 1
            local label = (net.in_use and "* " or "") .. net.ssid
            if net.signal ~= "" and net.signal ~= "0" then
                label = label .. "  " .. net.signal .. "%"
            end
            if net.security ~= "" then label = label .. "  " .. net.security end
            local ssid = net.ssid
            local was_active = net.in_use
            items[#items + 1] = {
                label = label,
                callback = function()
                    if was_active then
                        run_action("nmcli connection down " .. U.shq(ssid) .. " 2>/dev/null")
                    else
                        run_action("nmcli device wifi connect " .. U.shq(ssid) .. " 2>/dev/null")
                    end
                end,
            }
        end
    end

    items[#items + 1] = { sep = true }

    local radio = U.exec(panel, "nmcli radio wifi 2>/dev/null")
    local wifi_on = (radio ~= nil and radio:match("enabled") ~= nil)
    items[#items + 1] = {
        label = wifi_on and "Wi-Fi: off" or "Wi-Fi: on",
        callback = function()
            run_action("nmcli radio wifi " .. (wifi_on and "off" or "on") .. " 2>/dev/null")
        end,
    }
    items[#items + 1] = {
        label = "Open network settings",
        callback = function()
            U.exec_async(panel,
                "command -v nm-connection-editor >/dev/null 2>&1 && " ..
                "nm-connection-editor >/dev/null 2>&1 &",
                function() end)
        end,
    }

    local d = primary_device(devices)
    local in_use = (d and d.type == "wifi") and first_in_use(wifi_entries) or nil
    state.has_nmcli = true
    state.primary = d
    state.wifi_net = in_use
    state.initialized = true
    state.last_refresh_ms = now_ms()

    local short
    if d == nil then
        short = "offline"
    elseif d.type == "wifi" then
        short = in_use and in_use.ssid or "wifi"
    else
        short = d.connection ~= "" and d.connection or d.device
    end

    return {
        width = 340,
        title = "Network — " .. short,
        items = items,
    }
end

return M
