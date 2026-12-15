-- test_modules.lua — contract tests for the bundled mbar Lua modules.
--
-- Runs under lua5.3 (or plain lua). Installs a stub `panel` table, loads
-- every module from modules/ with dofile(), and asserts the host contract:
--   * M.text(opts) -> string, never errors
--   * M.tick_ms is nil or a number in 100..60000
--   * M.dropdown(opts) -> table with width > 0 and lines/items tables;
--     every items row has sep == true or a string label; callbacks run
--     without error (panel.exec is stubbed, so nothing escapes).
--
-- Exits 0 only when every check passed.

local passed, failed = 0, 0

local function pass(fmt, ...)
    passed = passed + 1
    print("PASS: " .. string.format(fmt, ...))
end

local function fail(fmt, ...)
    failed = failed + 1
    print("FAIL: " .. string.format(fmt, ...))
end

local function check(ok, fmt, ...)
    if ok then pass(fmt, ...) else fail(fmt, ...) end
end

-- pcall wrapper that reports the error instead of crashing the suite.
local function try(fn, name)
    local ok, err = pcall(fn)
    if not ok then
        fail("%s: unexpected error: %s", name, tostring(err))
        return nil
    end
    return true
end

-- --------------------------------------------------------------------
-- Stub panel host API (mirrors src/lua_widget.c register_panel()).
-- panel.exec returns canned strings matched by substring; anything
-- unknown returns "" so no module ever reaches a real shell.
-- --------------------------------------------------------------------

local exec_calls = {}

-- Canned command outputs, keyed by substring of the command.
local canned = {}

local function set_canned(pattern, output)
    canned[pattern] = output
end

panel = {
    exec = function(cmd)
        exec_calls[#exec_calls + 1] = cmd
        for pat, out in pairs(canned) do
            if cmd:find(pat, 1, true) then
                return out
            end
        end
        return ""
    end,
    log = function(msg) end,
    now = function() return os.clock() * 1000 end,
    dispatch = function(cmd) return true end,
    query = function(cmd) return "" end,
    BTN_LEFT = 0x110,
    BTN_RIGHT = 0x111,
    BTN_MIDDLE = 0x112,
}

-- --------------------------------------------------------------------
-- Module discovery + generic contract checks.
-- --------------------------------------------------------------------

local modules = {
    "hello", "clock_extra", "cpu_temp", "pomodoro",
    "quickmenu", "audio", "audio_mic", "network",
    "mpris", "launcher", "power",
}

-- Find the repo root: the test lives in tests/lua/, modules in modules/.
local script = arg and arg[0] or "tests/lua/test_modules.lua"
local root = script:match("^(.*)tests/lua/[^/]*$") or "./"
if root == "" then root = "./" end

local loaded = {}

for _, name in ipairs(modules) do
    local path = root .. "modules/" .. name .. ".lua"
    local f, err = loadfile(path)
    if not f then
        fail("load %s: %s", name, tostring(err))
    else
        -- Each module returns M (or sets nothing); dofile semantics:
        -- run in a sandbox-free chunk and grab the returned table.
        local ok, M = pcall(f)
        if not ok or type(M) ~= "table" then
            fail("dofile %s: module did not return a table (%s)",
                 name, tostring(M))
        else
            loaded[name] = M
        end
    end
end

-- Generic per-module contract.
for _, name in ipairs(modules) do
    local M = loaded[name]
    if M then
        -- text
        if type(M.text) == "function" then
            local ok, s = pcall(M.text, {})
            check(ok and type(s) == "string",
                  "%s: M.text({}) returns a string", name)
        else
            pass("%s: no M.text (dropdown-only module), skipped", name)
        end

        -- tick_ms: the host may expose it as a number or as a function
        -- returning ms (both are valid per the module contract).
        local tick = M.tick_ms
        if tick == nil then
            pass("%s: tick_ms is nil (ok)", name)
        elseif type(tick) == "function" then
            local ok, v = pcall(tick)
            check(ok and type(v) == "number" and v >= 100 and v <= 60000,
                  "%s: tick_ms() returns a number in 100..60000 (got: %s)",
                  name, ok and tostring(v) or "<error>")
        elseif type(tick) == "number" and tick >= 100 and tick <= 60000 then
            pass("%s: tick_ms = %d in range", name, tick)
        else
            fail("%s: tick_ms invalid: %s", name, tostring(tick))
        end

        -- icon (optional named icon file contract)
        if type(M.icon) == "function" then
            local ok, ic = pcall(M.icon, { show_icon = true })
            check(ok and (ic == nil or type(ic) == "string"),
                  "%s: M.icon({show_icon=true}) returns string or nil (got: %s)",
                  name, ok and tostring(ic) or "<error>")
            if ok and type(ic) == "string" and ic ~= "" then
                check(ic:find("/", 1, true) == nil,
                      "%s: M.icon returns a bare name (got: %s)", name, ic)
                local f = io.open(root .. "icons/" .. ic .. ".png", "rb")
                check(f ~= nil,
                      "%s: icon file icons/%s.png exists", name, ic)
                if f then f:close() end
            end
        end

        -- dropdown
        if type(M.dropdown) == "function" then
            local ok, dd = pcall(M.dropdown, {})
            if not ok then
                fail("%s: M.dropdown({}) errored: %s", name, tostring(dd))
            elseif type(dd) ~= "table" then
                fail("%s: M.dropdown({}) returned %s, expected table",
                     name, type(dd))
            else
                check(type(dd.width) == "number" and dd.width > 0,
                      "%s: dropdown width > 0 (%s)", name, tostring(dd.width))
                local has_lines = type(dd.lines) == "table"
                local has_items = type(dd.items) == "table"
                check(has_lines or has_items,
                      "%s: dropdown has lines or items", name)
                if has_items then
                    local rows_ok = true
                    local bad
                    for i, row in ipairs(dd.items) do
                        if type(row) ~= "table" then
                            rows_ok, bad = false, "row " .. i .. " not a table"
                            break
                        end
                        if row.sep == true then
                            -- separator row: fine
                        elseif type(row.label) == "string" then
                            -- labelled row: fine
                        else
                            rows_ok, bad = false,
                                ("row %d: sep==true or string label required "
                                 .. "(sep=%s label=%s)"):format(
                                    i, tostring(row.sep), tostring(row.label))
                            break
                        end
                    end
                    check(rows_ok, "%s: dropdown items rows well-formed%s",
                          name, bad and (": " .. bad) or "")
                    -- Exercise every callback once; the stubbed panel.exec
                    -- keeps everything inside the test.
                    local cb_ok = true
                    local cb_err
                    for i, row in ipairs(dd.items) do
                        if type(row) == "table" and type(row.callback) == "function" then
                            local ok2, err2 = pcall(row.callback)
                            if not ok2 then
                                cb_ok, cb_err = false,
                                    ("row %d: %s"):format(i, tostring(err2))
                                break
                            end
                        end
                    end
                    check(cb_ok, "%s: all dropdown callbacks run without error%s",
                          name, cb_err and (": " .. cb_err) or "")
                end
            end
        else
            pass("%s: no M.dropdown (bar-only module), skipped", name)
        end
    end
end

-- --------------------------------------------------------------------
-- audio / audio_mic: canned pactl output.
-- --------------------------------------------------------------------

set_canned("get-sink-volume",
    "Volume: front-left: 39321 /  50% / -8.93 dB, front-right: 39321 /  50% / -8.93 dB\n")
set_canned("get-sink-mute", "Mute: no\n")
set_canned("list short sinks",
    "0\talsa_output.pci-0000_00_1f.3.analog-stereo\tmodule-always-sink\n" ..
    "1\talsa_output.pci-0000_01_00.1.hdmi-stereo\tmodule-always-sink\n")
set_canned("get-default-sink",
    "alsa_output.pci-0000_00_1f.3.analog-stereo\n")

set_canned("get-source-volume",
    "Volume: front-left: 32768 /  42% / -12.00 dB, front-right: 32768 /  42% / -12.00 dB\n")
set_canned("get-source-mute", "Mute: no\n")
set_canned("list short sources",
    "0\talsa_input.pci-0000_00_1f.3.analog-stereo\tmodule-echo-cancel\n" ..
    "1\talsa_input.pci-0000_00_1f.3.analog-stereo.monitor\tmodule-echo-cancel\n")
set_canned("get-default-source",
    "alsa_input.pci-0000_00_1f.3.analog-stereo\n")

-- Reload the audio modules so they pick up the stub (modules read
-- panel.exec lazily at call time, so the stub above is already enough;
-- this just re-runs the text/dropdown checks with canned data).
do
    local audio = loaded["audio"]
    if audio and type(audio.text) == "function" then
        local ok, s = pcall(audio.text, {})
        check(ok and type(s) == "string" and s:find("50%%", 1, false) ~= nil,
              "audio: M.text contains canned volume 50%% (got: %s)",
              ok and tostring(s) or "<error>")
        if ok and type(audio.dropdown) == "function" then
            local ok2, dd = pcall(audio.dropdown, {})
            check(ok2 and type(dd) == "table" and type(dd.items) == "table"
                  and #dd.items >= 4,
                  "audio: dropdown has volume/mute/sep/sink rows")
        end
    end

    local mic = loaded["audio_mic"]
    if mic and type(mic.text) == "function" then
        local ok, s = pcall(mic.text, {})
        check(ok and type(s) == "string" and s:find("42%%", 1, false) ~= nil,
              "audio_mic: M.text contains canned volume 42%% (got: %s)",
              ok and tostring(s) or "?")
    end

    -- M.icon: named icon files, gated by show_icon, overridable.
    if audio and type(audio.icon) == "function" then
        local a1 = audio.icon({ show_icon = true })
        check(a1 == "volume", "audio: M.icon({show_icon=true}) == 'volume' (got: %s)",
              tostring(a1))
        check(audio.icon({}) == nil, "audio: M.icon({}) == nil (hidden by default)")
        check(audio.icon({ show_icon = true, icon = "myvol" }) == "myvol",
              "audio: M.icon respects icon override")
        set_canned("get-sink-mute", "Mute: yes\n")
        check(audio.icon({ show_icon = true }) == "mute",
              "audio: M.icon returns 'mute' when muted (got: %s)",
              tostring(audio.icon({ show_icon = true })))
        check(audio.icon({ show_icon = true, icon = "myvol" }) == "myvol",
              "audio: single icon override covers the muted state")
        check(audio.icon({ show_icon = true, icon_mute = "my_mute" }) == "my_mute",
              "audio: icon_mute overrides the muted state")
        set_canned("get-sink-mute", "Mute: no\n")
    end
    if mic and type(mic.icon) == "function" then
        check(mic.icon({ show_icon = true }) == "mic",
              "audio_mic: M.icon({show_icon=true}) == 'mic' (got: %s)",
              tostring(mic.icon({ show_icon = true })))
        check(mic.icon({}) == nil, "audio_mic: M.icon({}) == nil")
        set_canned("get-source-mute", "Mute: yes\n")
        check(mic.icon({ show_icon = true }) == "mic_mute",
              "audio_mic: M.icon returns 'mic_mute' when muted")
        set_canned("get-source-mute", "Mute: no\n")
    end
end

-- --------------------------------------------------------------------
-- network: canned nmcli output, wired then wifi.
-- --------------------------------------------------------------------

-- Wired machine.
set_canned("device status",
    "enp4s0:ethernet:connected:Wired connection 1\n" ..
    "lo:loopback:connected (externally):lo\n")
set_canned("device wifi list", "")
set_canned("connection show --active",
    "Wired connection 1:802-3-ethernet:enp4s0\n" ..
    "lo:loopback:lo\n")
set_canned("connection show",
    "HomeWiFi:802-11-wireless\n" ..
    "Office VPN:802-11-wireless\n")
set_canned("radio wifi", "disabled\n")

local net = loaded["network"]
if net then
    -- The module caches nothing between calls (run() is invoked per
    -- text()/dropdown()), so swapping `canned` above is enough.
    local ok, s = pcall(net.text, {})
    check(ok and s == "Wired connection 1",
          "network (wired): M.text == 'Wired connection 1' (got: %s)",
          ok and tostring(s) or "<error>")
    check(net.icon({ show_icon = true }) == "ethernet",
          "network (wired): M.icon == 'ethernet' (got: %s)",
          tostring(net.icon({ show_icon = true })))
    check(net.icon({}) == nil, "network: M.icon({}) == nil (hidden by default)")
    check(net.icon({ show_icon = true, icon_ethernet = "eth" }) == "eth",
          "network: icon_ethernet override honoured")

    -- Loopback must never show up as a Disconnect/Connect row.
    local dd_ok, dd_w = pcall(net.dropdown, {})
    local has_lo = false
    if dd_ok and type(dd_w) == "table" and type(dd_w.items) == "table" then
        for _, row in ipairs(dd_w.items) do
            if type(row) == "table" and type(row.label) == "string"
               and row.label:find("loopback", 1, true) == nil
               and row.label:find("lo$") then
                has_lo = true
            end
        end
    end
    check(dd_ok and not has_lo,
          "network (wired): dropdown has no loopback row")

    -- Wifi machine.
    set_canned("device status",
        "wlan0:wifi:connected:HomeWiFi\n" ..
        "lo:loopback:connected (externally):lo\n")
    set_canned("device wifi list",
        "*:HomeWiFi:82:WPA2\n" ..
        " :Neighbour:47:WPA2\n")
    set_canned("connection show --active",
        "HomeWiFi:802-11-wireless:wlan0\n")
    set_canned("radio wifi", "enabled\n")

    local ok2, s2 = pcall(net.text, {})
    check(ok2 and type(s2) == "string" and s2:find("HomeWiFi", 1, true) ~= nil,
          "network (wifi): M.text contains 'HomeWiFi' (got: %s)",
          ok2 and tostring(s2) or "<error>")
    check(net.icon({ show_icon = true }) == "wifi",
          "network (wifi): M.icon == 'wifi' (got: %s)",
          tostring(net.icon({ show_icon = true })))

    local ok3, dd = pcall(net.dropdown, {})
    local has_neighbour = false
    if ok3 and type(dd) == "table" and type(dd.items) == "table" then
        for _, row in ipairs(dd.items) do
            if type(row) == "table" and type(row.label) == "string"
               and row.label:find("Neighbour", 1, true) then
                has_neighbour = true
                break
            end
        end
    end
    check(ok3 and has_neighbour,
          "network (wifi): dropdown contains a 'Neighbour' row")

    -- Callbacks must run without error against the stub.
    if ok3 and type(dd) == "table" and type(dd.items) == "table" then
        local cb_ok, cb_err = true, nil
        for i, row in ipairs(dd.items) do
            if type(row) == "table" and type(row.callback) == "function" then
                local ok4, err4 = pcall(row.callback)
                if not ok4 then
                    cb_ok, cb_err = false, ("row %d: %s"):format(i, tostring(err4))
                    break
                end
            end
        end
        check(cb_ok, "network (wifi): dropdown callbacks run%s",
              cb_err and (": " .. cb_err) or "")
    end

    -- Disconnected device -> offline icon.
    set_canned("device status", "wlan0:wifi:disconnected:\n")
    check(net.icon({ show_icon = true }) == "offline",
          "network (offline): M.icon == 'offline' (got: %s)",
          tostring(net.icon({ show_icon = true })))
    check(net.text({}) == "offline",
          "network (offline): M.text == 'offline' (got: %s)",
          tostring(net.text({})))
end

-- --------------------------------------------------------------------
-- mpris: canned playerctl / gdbus output.
-- --------------------------------------------------------------------

-- The stub matches by substring, so patterns must not collide with the
-- playerctl commands the module issues.
do
    local mpris = loaded["mpris"]
    if mpris then
        -- Nothing playing, no players on the bus.
        set_canned("playerctl status", "")
        set_canned("ListNames", "")
        check(mpris.text({}) == "Nothing playing",
              "mpris (empty): M.text == 'Nothing playing' (got: %s)",
              tostring(mpris.text({})))

        -- playerctl path: Playing + metadata.
        set_canned("playerctl status", "Playing\n")
        set_canned("playerctl metadata", "Song Title|Some Artist\n")
        local ok, s = pcall(mpris.text, {})
        check(ok and s:find("Song Title", 1, true) ~= nil
              and s:find("Some Artist", 1, true) ~= nil,
              "mpris (playerctl): M.text contains title and artist (got: %s)",
              ok and tostring(s) or "<error>")
        check(ok and #s <= 28,
              "mpris (playerctl): M.text truncated to max_chars 28 (len: %d)",
              ok and #s or -1)

        -- Left click toggles play/pause.
        local before = #exec_calls
        mpris.click(0x110, 0, 0, {})
        local saw_toggle = false
        for i = before + 1, #exec_calls do
            if exec_calls[i]:find("playerctl play%-pause", 1, false) then
                saw_toggle = true
                break
            end
        end
        check(saw_toggle,
              "mpris (click): left click issues 'playerctl play-pause'")

        -- Scroll up -> next.
        before = #exec_calls
        mpris.scroll(1, {})
        local saw_next = false
        for i = before + 1, #exec_calls do
            if exec_calls[i]:find("playerctl next", 1, true) then
                saw_next = true
                break
            end
        end
        check(saw_next, "mpris (scroll): delta>0 issues 'playerctl next'")

        -- gdbus fallback: no playerctl, one MPRIS player, Paused.
        set_canned("playerctl status", "")
        set_canned("ListNames",
            "(['org.freedesktop.DBus', 'org.mpris.MediaPlayer2.vlc'])\n")
        set_canned("PlaybackStatus", "('Paused',)\n")
        set_canned("Metadata",
            "{'xesam:title': <'Gdbus Song'>, 'xesam:artist': <['Gdbus Artist', 'Other']>}\n")
        ok, s = pcall(mpris.text, {})
        check(ok and s:find("Gdbus Song", 1, true) ~= nil,
              "mpris (gdbus): M.text contains gdbus title (got: %s)",
              ok and tostring(s) or "<error>")
        check(mpris.icon({ show_icon = true }) == "pause",
              "mpris (gdbus): M.icon == 'pause' when Paused (got: %s)",
              tostring(mpris.icon({ show_icon = true })))

        -- Dropdown: well-formed rows, callbacks run without error.
        local ok2, dd = pcall(mpris.dropdown, {})
        check(ok2 and type(dd) == "table" and type(dd.items) == "table"
              and #dd.items >= 5,
              "mpris: dropdown has control/player/stop rows")
        if ok2 and type(dd) == "table" and type(dd.items) == "table" then
            local has_player = false
            for _, row in ipairs(dd.items) do
                if type(row) == "table" and type(row.label) == "string"
                   and row.label:find("Switch to vlc", 1, true) then
                    has_player = true
                end
            end
            check(has_player, "mpris: dropdown lists detected player 'vlc'")
        end

        -- No players at all -> placeholder row.
        set_canned("ListNames", "")
        ok2, dd = pcall(mpris.dropdown, {})
        local has_placeholder = false
        if ok2 and type(dd) == "table" and type(dd.items) == "table" then
            for _, row in ipairs(dd.items) do
                if type(row) == "table" and row.label == "No media player running" then
                    has_placeholder = true
                end
            end
        end
        check(ok2 and has_placeholder,
              "mpris (no players): dropdown shows 'No media player running'")

        -- Restore empty state for later generic checks.
        set_canned("playerctl status", "")
        set_canned("ListNames", "")
        set_canned("PlaybackStatus", "")
        set_canned("Metadata", "")
    end
end

-- --------------------------------------------------------------------
-- launcher: rofi command + favorites.
-- --------------------------------------------------------------------

do
    local launcher = loaded["launcher"]
    if launcher then
        check(launcher.text({}) == "apps",
              "launcher: M.text({}) == 'apps' (got: %s)",
              tostring(launcher.text({})))
        check(launcher.text({ label = "Start" }) == "Start",
              "launcher: M.text honours opts.label")
        check(launcher.icon({}) == nil,
              "launcher: M.icon({}) == nil (hidden by default)")
        check(launcher.icon({ show_icon = true }) == "launcher",
              "launcher: M.icon({show_icon=true}) == 'launcher' (got: %s)",
              tostring(launcher.icon({ show_icon = true })))

        -- Left click runs the default command detached.
        local before = #exec_calls
        local ret = launcher.click(0x110, 0, 0, {})
        local saw_rofi = false
        for i = before + 1, #exec_calls do
            if exec_calls[i]:find("rofi %-show drun", 1, false) then
                saw_rofi = true
                break
            end
        end
        check(ret == true and saw_rofi,
              "launcher (click): left click runs 'rofi -show drun' detached")
        check(launcher.click(0x111, 0, 0, {}) == false,
              "launcher (click): right click returns false")

        -- Favorites dropdown: rows for each favorite, raw vs gtk-launch.
        local ok, dd = pcall(launcher.dropdown,
                             { favorites = "firefox,kitty,code /usr/bin/code" })
        check(ok and type(dd) == "table" and type(dd.items) == "table"
              and #dd.items >= 5,
              "launcher: dropdown has all-apps/sep/favorite rows")
        if ok and type(dd) == "table" and type(dd.items) == "table" then
            local labels = {}
            for _, row in ipairs(dd.items) do
                if type(row) == "table" and type(row.label) == "string" then
                    labels[row.label] = true
                end
            end
            check(labels["firefox"] and labels["kitty"]
                  and labels["code /usr/bin/code"],
                  "launcher: dropdown lists each favorite")

            -- Fire the favorite callbacks; stubbed exec keeps them safe.
            before = #exec_calls
            local cb_ok = true
            for _, row in ipairs(dd.items) do
                if type(row) == "table" and type(row.callback) == "function" then
                    local ok2, err2 = pcall(row.callback)
                    if not ok2 then cb_ok = false break end
                end
            end
            local saw_gtk = false
            for i = before + 1, #exec_calls do
                if exec_calls[i]:find("gtk%-launch firefox", 1, false) then
                    saw_gtk = true
                end
            end
            check(cb_ok, "launcher: favorite callbacks run without error")
            check(saw_gtk,
                  "launcher: bare favorite 'firefox' runs via gtk-launch")
        end

        -- Empty favorites -> placeholder row.
        ok, dd = pcall(launcher.dropdown, {})
        local has_placeholder = false
        if ok and type(dd) == "table" and type(dd.items) == "table" then
            for _, row in ipairs(dd.items) do
                if type(row) == "table"
                   and row.label == "No favorites configured" then
                    has_placeholder = true
                end
            end
        end
        check(ok and has_placeholder,
              "launcher (no favorites): dropdown shows placeholder row")
    end
end

-- --------------------------------------------------------------------
-- power: battery text + session menu.
-- --------------------------------------------------------------------

do
    local power = loaded["power"]
    if power then
        check(power.text({}) == "power",
              "power: M.text({}) == 'power' (got: %s)",
              tostring(power.text({})))
        check(power.icon({}) == nil,
              "power: M.icon({}) == nil (hidden by default)")
        check(power.icon({ show_icon = true }) == "power",
              "power: M.icon({show_icon=true}) == 'power' (got: %s)",
              tostring(power.icon({ show_icon = true })))
        check(power.click(0x110, 0, 0, {}) == false,
              "power (click): left click returns false (bar opens dropdown)")

        -- Battery: stubbed /sys read.
        set_canned("power_supply/BAT", "82\n")
        check(power.text({ show_battery = true }) == "82%",
              "power (battery): M.text == '82%%' (got: %s)",
              tostring(power.text({ show_battery = true })))
        set_canned("power_supply/BAT", "")

        -- Dropdown rows.
        local ok, dd = pcall(power.dropdown, {})
        check(ok and type(dd) == "table" and type(dd.items) == "table",
              "power: dropdown returns a table")
        if ok and type(dd) == "table" and type(dd.items) == "table" then
            local want = {
                Lock = true, ["Log out"] = true, Suspend = true,
                Reboot = true, Shutdown = true,
            }
            local seen = {}
            for _, row in ipairs(dd.items) do
                if type(row) == "table" and type(row.label) == "string" then
                    seen[row.label] = true
                end
            end
            local missing = {}
            for label in pairs(want) do
                if not seen[label] then missing[#missing + 1] = label end
            end
            check(#missing == 0,
                  "power: dropdown has Lock/Log out/Suspend/Reboot/Shutdown%s",
                  #missing > 0 and (" (missing: "
                      .. table.concat(missing, ", ") .. ")") or "")

            -- Callbacks must run through the stubbed exec, never a real shell.
            local before = #exec_calls
            local cb_ok = true
            for _, row in ipairs(dd.items) do
                if type(row) == "table" and type(row.callback) == "function" then
                    local ok2, err2 = pcall(row.callback)
                    if not ok2 then cb_ok = false break end
                end
            end
            check(cb_ok, "power: session callbacks run without error")
            check(#exec_calls > before,
                  "power: session callbacks issue exec calls")
        end
    end
end

-- --------------------------------------------------------------------

print(string.format("RESULT: %d passed, %d failed", passed, failed))
os.exit(failed == 0 and 0 or 1)
