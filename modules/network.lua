-- network.lua — NetworkManager status + connection picker via nmcli.
-- Bar text: primary active connection — "<SSID> <signal>%" for wifi,
-- the connection name for ethernet (device name as fallback), "offline"
-- when nothing is up, "no nmcli" when nmcli is missing or fails.
-- Drop-down: disconnect/connect rows for active and saved profiles,
-- nearby wifi networks (in-use one marked with "*"), a Wi-Fi radio
-- toggle and an "Open network settings" row.
-- Requires: nmcli (NetworkManager).
-- Icons: show_icon=true draws a named icon file ("wifi" / "ethernet" /
-- "offline") via M.icon (icons-path or bundled icons); override with
-- icon_wifi / icon_ethernet / icon_offline (or a single `icon`).

local M = {}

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

-- Single-quote a string for /bin/sh: wrap in '...' and replace every
-- embedded ' with '\'' (close quote, escaped quote, reopen quote).
local function q(s)
    return "'" .. (s:gsub("'", "'\\''")) .. "'"
end

-- Undo nmcli -t escaping inside one field: ':' was escaped as '\:' and
-- '\' as '\\'. Returns the unescaped string.
local function unesc(s)
    return (s:gsub("\\(.)", "%1"))
end

-- Split one nmcli -t output line on unescaped ':' only.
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

-- nmcli -t -f DEVICE,TYPE,STATE,CONNECTION device status
-- -> list of {device=..., type=..., state=..., connection=...}
-- in nmcli order. Loopback devices are skipped.
local function device_list()
    local out = run("nmcli -t -f DEVICE,TYPE,STATE,CONNECTION device status 2>/dev/null")
    local list = {}
    if not out then return list end
    for line in out:gmatch("[^\r\n]+") do
        local f = fields(line)
        local dev = unesc(f[1] or "")
        if dev ~= "" and dev ~= "lo" and f[2] ~= "loopback" then
            list[#list + 1] = {
                device = dev,
                type = f[2] or "",
                state = f[3] or "",
                connection = f[4] or "",
            }
        end
    end
    return list
end

-- nmcli -t -f IN-USE,SSID,SIGNAL,SECURITY device wifi list
-- -> list of {in_use=bool, ssid=..., signal=..., security=...}
-- in nmcli order (strongest signal first).
local function wifi_list()
    local out = run("nmcli -t -f IN-USE,SSID,SIGNAL,SECURITY device wifi list 2>/dev/null")
    local list = {}
    if not out then return list end
    for line in out:gmatch("[^\r\n]+") do
        local f = fields(line)
        local ssid = unesc(f[2] or "")
        if ssid ~= "" then
            list[#list + 1] = {
                in_use = ((f[1] or ""):find("*", 1, true) ~= nil),
                ssid = ssid,
                signal = f[3] or "",
                security = f[4] or "",
            }
        end
    end
    return list
end

-- nmcli -t -f NAME,TYPE,DEVICE connection show --active
-- -> list of {name=..., type=..., device=...}
local function active_connections()
    local out = run("nmcli -t -f NAME,TYPE,DEVICE connection show --active 2>/dev/null")
    local list = {}
    if not out then return list end
    for line in out:gmatch("[^\r\n]+") do
        local f = fields(line)
        local name = unesc(f[1] or "")
        local ctype = f[2] or ""
        -- Loopback is always "active"; offering Disconnect/Connect rows for
        -- it is noise (and disconnecting lo breaks the machine).
        if name ~= "" and name ~= "lo" and ctype ~= "loopback" then
            list[#list + 1] = {
                name = name,
                type = ctype,
                device = f[3] or "",
            }
        end
    end
    return list
end

-- nmcli -t -f NAME,TYPE connection show (all saved profiles).
local function all_connections()
    local out = run("nmcli -t -f NAME,TYPE connection show 2>/dev/null")
    local list = {}
    if not out then return list end
    for line in out:gmatch("[^\r\n]+") do
        local f = fields(line)
        local name = unesc(f[1] or "")
        local ctype = f[2] or ""
        if name ~= "" and ctype ~= "loopback" then
            list[#list + 1] = { name = name, type = ctype }
        end
    end
    return list
end

-- "enabled" when `nmcli radio wifi` reports wifi on (nil/other -> off).
local function radio_wifi_enabled()
    local out = run("nmcli radio wifi 2>/dev/null")
    return out ~= nil and out:match("enabled") ~= nil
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

-- In-use wifi network (IN-USE == "*") from the wifi list, or nil.
local function in_use_network(devices)
    for _, d in ipairs(devices) do
        if d.type == "wifi" and d.state:sub(1, 9) == "connected" then
            for _, n in ipairs(wifi_list()) do
                if n.in_use then return n end
            end
        end
    end
    return nil
end

-- Truncate to n characters (byte-safe, never splits a UTF-8 sequence).
local function truncate(s, n)
    if #s <= n then return s end
    local cut = n
    while cut > 0 and (s:byte(cut + 1) or 0) >= 0x80 and (s:byte(cut + 1) or 0) < 0xC0 do
        cut = cut - 1
    end
    return s:sub(1, cut)
end

function M.text(opts)
    opts = opts or {}
    local devices = device_list()
    if #devices == 0 then
        -- nmcli missing or failed: nothing usable to show.
        return opts.label or "no nmcli"
    end

    local body
    local d = primary_device(devices)
    if d == nil then
        body = "offline"
    elseif d.type == "wifi" then
        local net = in_use_network(devices)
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

    local max = tonumber(opts.max_chars) or 24
    return truncate(body, max)
end

function M.icon(opts)
    opts = opts or {}
    if not opts.show_icon then return nil end
    local devices = device_list()
    if #devices == 0 then return nil end
    local d = primary_device(devices)
    if d == nil then return opts.icon_offline or opts.icon or "offline" end
    if d.type == "wifi" then return opts.icon_wifi or opts.icon or "wifi" end
    return opts.icon_ethernet or opts.icon or "ethernet"
end

function M.tick_ms()
    return 2000
end

-- Event-driven refresh: the host runs `nmcli monitor` and calls this
-- callback with one line per NetworkManager event; the host refreshes the
-- bar text right after each line.
function M.on_event(line)
    -- The text is re-read by the host refresh; nothing to cache here.
end

function M.init(opts)
    -- Watch NetworkManager events when the host provides panel.watch; the
    -- polling tick_ms stays as a fallback.
    if panel and panel.watch then
        panel.watch("nmcli monitor", function(line) M.on_event(line) end)
    end
end

function M.dropdown(opts)
    opts = opts or {}
    local devices = device_list()
    if #devices == 0 then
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
    local active = active_connections()
    local active_names = {}
    for _, c in ipairs(active) do active_names[c.name] = true end

    -- 1. one row per active connection.
    for _, c in ipairs(active) do
        local name = c.name
        items[#items + 1] = {
            label = "Disconnect " .. name,
            callback = function()
                run("nmcli connection down " .. q(name) .. " 2>/dev/null")
            end,
        }
    end

    -- 2. saved-but-inactive profiles, capped.
    local max_profiles = tonumber(opts.max_profiles) or 6
    local shown = 0
    for _, c in ipairs(all_connections()) do
        if shown >= max_profiles then break end
        if not active_names[c.name] then
            shown = shown + 1
            local name = c.name
            items[#items + 1] = {
                label = "Connect " .. name,
                callback = function()
                    run("nmcli connection up " .. q(name) .. " 2>/dev/null")
                end,
            }
        end
    end

    items[#items + 1] = { sep = true }

    -- 4. nearby wifi networks (only when a wifi device exists).
    local has_wifi = false
    for _, d in ipairs(devices) do
        if d.type == "wifi" then has_wifi = true break end
    end
    if has_wifi then
        local max_wifi = tonumber(opts.max_wifi) or 8
        local n = 0
        for _, net in ipairs(wifi_list()) do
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
                        run("nmcli connection down " .. q(ssid) .. " 2>/dev/null")
                    else
                        -- Secured networks fail without a password; that is
                        -- fine — nmcli just prints an error and exits.
                        run("nmcli device wifi connect " .. q(ssid) .. " 2>/dev/null")
                    end
                end,
            }
        end
    end

    items[#items + 1] = { sep = true }

    -- 5. action rows.
    if radio_wifi_enabled() then
        items[#items + 1] = {
            label = "Wi-Fi: off",
            callback = function()
                run("nmcli radio wifi off 2>/dev/null")
            end,
        }
    else
        items[#items + 1] = {
            label = "Wi-Fi: on",
            callback = function()
                run("nmcli radio wifi on 2>/dev/null")
            end,
        }
    end
    items[#items + 1] = {
        label = "Open network settings",
        callback = function()
            -- Robust when nm-connection-editor is not installed.
            run("command -v nm-connection-editor >/dev/null 2>&1 && " ..
                "nm-connection-editor >/dev/null 2>&1 &")
        end,
    }

    -- Short state for the title.
    local short
    local d = primary_device(devices)
    if d == nil then
        short = "offline"
    elseif d.type == "wifi" then
        local net = in_use_network(devices)
        short = net and net.ssid or "wifi"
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