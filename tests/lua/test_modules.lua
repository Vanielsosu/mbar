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

-- panel.watch() registrations (cmd + callback), filled by M.init() calls.
local watches = {}

local function reset_watches()
    for i = #watches, 1, -1 do watches[i] = nil end
end

panel = {
    exec = function(cmd)
        exec_calls[#exec_calls + 1] = cmd
        -- Longest matching pattern wins, so per-player patterns like
        -- "playerctl -p 'firefox.instance_1_2599' status" are not shadowed
        -- by a generic "playerctl status" entry.
        local best_pat, best_out
        for pat, out in pairs(canned) do
            if #pat > (best_pat and #best_pat or -1)
               and cmd:find(pat, 1, true) then
                best_pat, best_out = pat, out
            end
        end
        if best_pat then return best_out end
        return ""
    end,
    log = function(msg) end,
    now = function() return os.clock() * 1000 end,
    dispatch = function(cmd) return true end,
    query = function(cmd) return "" end,
    watch = function(cmd, cb)
        watches[#watches + 1] = { cmd = cmd, cb = cb }
        return true
    end,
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
    "mpris", "launcher", "power", "layout",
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
-- Generic M.init() contract: every module with M.init must run without
-- error and (when it registers watches) record them in the stub.
-- --------------------------------------------------------------------

for _, name in ipairs(modules) do
    local M = loaded[name]
    if M and type(M.init) == "function" then
        reset_watches()
        local ok, err = pcall(M.init, {})
        check(ok, "%s: M.init({}) runs without error%s",
              name, ok and "" or (": " .. tostring(err)))
        if ok then
            local n = #watches
            if n > 0 then
                pass("%s: M.init registered %d watch(es)", name, n)
            else
                pass("%s: M.init({}) registered no watches (ok)", name)
            end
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

    -- Watch registration + scroll volume steps.
    if audio and type(audio.init) == "function" then
        reset_watches()
        audio.init({})
        local found = false
        for _, w in ipairs(watches) do
            if w.cmd:find("pactl subscribe", 1, true) then found = true end
        end
        check(found, "audio: M.init registers a 'pactl subscribe' watch")

        local before = #exec_calls
        audio.scroll(1, {})
        local saw_up = false
        for i = before + 1, #exec_calls do
            if exec_calls[i]:find("pactl set-sink-volume", 1, true)
               and exec_calls[i]:find("+5%", 1, true) then
                saw_up = true
            end
        end
        check(saw_up, "audio: scroll(1) (up) issues 'pactl set-sink-volume +5%%'")

        before = #exec_calls
        audio.scroll(-1, {})
        local saw_down = false
        for i = before + 1, #exec_calls do
            if exec_calls[i]:find("pactl set-sink-volume", 1, true)
               and exec_calls[i]:find("-5%", 1, true) then
                saw_down = true
            end
        end
        check(saw_down, "audio: scroll(-1) (down) issues 'pactl set-sink-volume -5%%'")
    end

    if mic and type(mic.init) == "function" then
        reset_watches()
        mic.init({})
        local found = false
        for _, w in ipairs(watches) do
            if w.cmd:find("pactl subscribe", 1, true) then found = true end
        end
        check(found, "audio_mic: M.init registers a 'pactl subscribe' watch")

        local before = #exec_calls
        mic.scroll(1, {})
        local saw_up = false
        for i = before + 1, #exec_calls do
            if exec_calls[i]:find("pactl set-source-volume", 1, true)
               and exec_calls[i]:find("+5%", 1, true) then
                saw_up = true
            end
        end
        check(saw_up,
              "audio_mic: scroll(1) (up) issues 'pactl set-source-volume +5%%'")

        before = #exec_calls
        mic.scroll(-1, {})
        local saw_down = false
        for i = before + 1, #exec_calls do
            if exec_calls[i]:find("pactl set-source-volume", 1, true)
               and exec_calls[i]:find("-5%", 1, true) then
                saw_down = true
            end
        end
        check(saw_down,
              "audio_mic: scroll(-1) (down) issues 'pactl set-source-volume -5%%'")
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

    if type(net.init) == "function" then
        reset_watches()
        net.init({})
        local found = false
        for _, w in ipairs(watches) do
            if w.cmd:find("nmcli monitor", 1, true) then found = true end
        end
        check(found, "network: M.init registers an 'nmcli monitor' watch")
    end
end

-- --------------------------------------------------------------------
-- mpris: canned playerctl / gdbus output.
-- --------------------------------------------------------------------

-- The stub matches by substring (longest pattern wins), so patterns must
-- not collide with the playerctl commands the module issues.

-- Canned output for a two-player bus: chromium Stopped, firefox Playing.
local function set_two_players()
    set_canned("playerctl -l",
        "chromium.instance4630\nfirefox.instance_1_2599\n")
    set_canned("playerctl -p 'chromium.instance4630' status", "Stopped\n")
    set_canned("playerctl -p 'firefox.instance_1_2599' status", "Playing\n")
    set_canned("playerctl -p 'firefox.instance_1_2599' metadata",
        "Some Video|Channel\n")
end

-- Restore the empty-bus state used by the later generic checks.
local function set_no_players()
    set_canned("playerctl -l", "")
    set_canned("ListNames", "")
    set_canned("PlaybackStatus", "")
    set_canned("Metadata", "")
end

do
    local mpris = loaded["mpris"]
    if mpris then
        -- Nothing playing, no players on the bus.
        set_no_players()
        check(mpris.text({}) == "Nothing playing",
              "mpris (empty): M.text == 'Nothing playing' (got: %s)",
              tostring(mpris.text({})))

        -- Two players: the default (first) player is Stopped while another
        -- is Playing — the widget must show the active one.
        set_two_players()
        local ok, s = pcall(mpris.text, {})
        check(ok and s:find("Some Video", 1, true) ~= nil,
              "mpris (two players): M.text shows the Playing player's title "
              .. "(got: %s)", ok and tostring(s) or "<error>")
        check(mpris.icon({ show_icon = true }) == "play",
              "mpris (two players): M.icon == 'play' (got: %s)",
              tostring(mpris.icon({ show_icon = true })))
        local ok2, dd = pcall(mpris.dropdown, {})
        check(ok2 and type(dd) == "table" and type(dd.title) == "string"
              and dd.title:find("firefox", 1, true) ~= nil,
              "mpris (two players): dropdown title contains 'firefox' "
              .. "(got: %s)", ok2 and tostring(dd and dd.title) or "<error>")

        -- Paused scenario: the active player is Paused -> pause icon.
        set_canned("playerctl -p 'firefox.instance_1_2599' status",
            "Paused\n")
        check(mpris.icon({ show_icon = true }) == "pause",
              "mpris (paused): M.icon == 'pause' (got: %s)",
              tostring(mpris.icon({ show_icon = true })))

        -- Yandex Music case: long Cyrillic title, empty artist.
        set_canned("playerctl -p 'firefox.instance_1_2599' metadata",
            "Яндекс Музыка — собираем музыку и подкасты для вас|\n")
        set_canned("playerctl -p 'firefox.instance_1_2599' status",
            "Playing\n")
        ok, s = pcall(mpris.text, {})
        check(ok and s:find("Яндекс Музыка", 1, true) ~= nil,
              "mpris (yandex): M.text contains the title (got: %s)",
              ok and tostring(s) or "<error>")
        check(ok and s ~= "Nothing playing",
              "mpris (yandex): M.text is not 'Nothing playing'")
        check(ok and #s <= 31,
              "mpris (yandex): M.text truncated to max_chars 28 + ellipsis "
              .. "(len: %d)", ok and #s or -1)
        check(ok and s:sub(-3) == "…",
              "mpris (yandex): truncated title ends with an ellipsis")

        -- Explicit player selection: opts.player picks that player even
        -- when it is listed first and Stopped.
        set_two_players()
        ok, s = pcall(mpris.text, { player = "firefox.instance_1_2599" })
        check(ok and s:find("Some Video", 1, true) ~= nil,
              "mpris (explicit player): opts.player honoured (got: %s)",
              ok and tostring(s) or "<error>")

        -- Dropdown switch: choosing a player makes M.text reflect it.
        set_two_players()
        ok2, dd = pcall(mpris.dropdown, {})
        local switch_cb
        if ok2 and type(dd) == "table" and type(dd.items) == "table" then
            for _, row in ipairs(dd.items) do
                if type(row) == "table" and type(row.label) == "string"
                   and row.label:find("Switch to chromium", 1, true) then
                    switch_cb = row.callback
                end
            end
        end
        check(switch_cb ~= nil,
              "mpris: dropdown lists detected player 'chromium'")
        if switch_cb then
            local ok3 = pcall(switch_cb)
            check(ok3, "mpris: switch callback runs without error")
            -- After switching to the Stopped player, refresh() falls back
            -- to the active (Playing) one instead of showing nothing.
            ok, s = pcall(mpris.text, {})
            check(ok and s:find("Some Video", 1, true) ~= nil,
                  "mpris (switch): stopped preferred player falls back to "
                  .. "the active one (got: %s)",
                  ok and tostring(s) or "<error>")
        end

        -- gdbus fallback: no playerctl, one MPRIS player, Paused.
        set_canned("playerctl -l", "")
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
        ok2, dd = pcall(mpris.dropdown, {})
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
        set_no_players()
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
        set_no_players()
    end
end

-- mpris: watch registration, click/scroll commands.
do
    local mpris = loaded["mpris"]
    if mpris then
        if type(mpris.init) == "function" then
            reset_watches()
            mpris.init({})
            local found = false
            for _, w in ipairs(watches) do
                if w.cmd:find("playerctl", 1, true)
                   and (w.cmd:find("follow", 1, true)
                        or w.cmd:find("-F", 1, true)) then
                    found = true
                end
            end
            check(found, "mpris: M.init registers a playerctl follow watch")

            -- The watch callback must not error.
            local cb_ok = true
            for _, w in ipairs(watches) do
                if w.cmd:find("playerctl", 1, true) and type(w.cb) == "function" then
                    local ok2, err2 = pcall(w.cb, "Playing")
                    if not ok2 then cb_ok = false end
                end
            end
            check(cb_ok, "mpris: watch callback('Playing') runs without error")
        end

        -- Two-player bus so click/scroll have an active player to control.
        set_two_players()

        -- Left click toggles play/pause on the active player.
        local before = #exec_calls
        mpris.click(0x110, 0, 0, {})
        local saw_toggle = false
        for i = before + 1, #exec_calls do
            if exec_calls[i]:find("playerctl %-p 'firefox.instance_1_2599' play%-pause", 1, false) then
                saw_toggle = true
                break
            end
        end
        check(saw_toggle,
              "mpris (click): left click issues "
              .. "'playerctl -p <active> play-pause'")

        -- Scroll up -> next on the active player.
        before = #exec_calls
        mpris.scroll(1, {})
        local saw_next = false
        for i = before + 1, #exec_calls do
            if exec_calls[i]:find("playerctl %-p 'firefox.instance_1_2599' next", 1, false) then
                saw_next = true
                break
            end
        end
        check(saw_next,
              "mpris (scroll): delta>0 issues 'playerctl -p <active> next'")

        -- Restore empty state for later generic checks.
        set_no_players()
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
-- hello: dropdown contract + click rotation.
-- --------------------------------------------------------------------

do
    local hello = loaded["hello"]
    if hello then
        if type(hello.dropdown) == "function" then
            local ok, dd = pcall(hello.dropdown, {})
            check(ok and type(dd) == "table"
                  and type(dd.width) == "number" and dd.width > 0
                  and type(dd.lines) == "table" and #dd.lines > 0,
                  "hello: M.dropdown({}) returns width > 0 and lines")
        else
            fail("hello: M.dropdown missing")
        end

        -- Click rotation still works.
        local before = hello.text({})
        local ret = hello.click(0x110, 0, 0, {})
        local after = hello.text({})
        check(ret == true and after ~= before,
              "hello (click): left click rotates the greeting")
        check(hello.click(0x111, 0, 0, {}) == false,
              "hello (click): right click returns false")
    end
end

-- --------------------------------------------------------------------
-- pomodoro: time-based countdown with a fake panel.now().
-- --------------------------------------------------------------------

do
    local pomo = loaded["pomodoro"]
    if pomo then
        local real_now = panel.now
        local clock = 0
        panel.now = function() return clock end

        -- Start the timer.
        pomo.click(0x110, 0, 0, {})

        -- Rendering must not drive the countdown.
        local stable = true
        for _ = 1, 20 do
            if pomo.text({}) ~= "pomodoro 25:00" then stable = false break end
        end
        check(stable,
              "pomodoro: 20 renders at t=0 keep 'pomodoro 25:00'")

        clock = 1000
        check(pomo.text({}) == "pomodoro 24:59",
              "pomodoro: +1s -> 'pomodoro 24:59' (got: %s)",
              tostring(pomo.text({})))

        clock = 5000
        check(pomo.text({}) == "pomodoro 24:55",
              "pomodoro: +4s more -> 'pomodoro 24:55' (got: %s)",
              tostring(pomo.text({})))

        -- Pause freezes the countdown.
        pomo.click(0x110, 0, 0, {})
        check(pomo.text({}) == "pomodoro paused 24:55",
              "pomodoro: paused shows 'pomodoro paused 24:55' (got: %s)",
              tostring(pomo.text({})))
        clock = 60000
        check(pomo.text({}) == "pomodoro paused 24:55",
              "pomodoro: time passing while paused does not decrement")

        panel.now = real_now
    end
end

-- --------------------------------------------------------------------
-- launcher: custom launcher options.
-- --------------------------------------------------------------------

do
    local launcher = loaded["launcher"]
    if launcher then
        local function ran(from, cmd_fragment)
            for i = from + 1, #exec_calls do
                if exec_calls[i]:find(cmd_fragment, 1, false) then
                    return true
                end
            end
            return false
        end

        -- Default click still runs rofi.
        local before = #exec_calls
        launcher.click(0x110, 0, 0, {})
        check(ran(before, "rofi %-show drun"),
              "launcher (click): default command is 'rofi -show drun'")

        -- opts.launcher.
        before = #exec_calls
        launcher.click(0x110, 0, 0, { launcher = "tablonch" })
        check(ran(before, "setsid tablonch"),
              "launcher (click): opts.launcher runs 'setsid tablonch'")

        -- opts.launcher + opts.launcher_args.
        before = #exec_calls
        launcher.click(0x110, 0, 0,
                       { launcher = "tablonch", launcher_args = "-x" })
        check(ran(before, "setsid tablonch %-x"),
              "launcher (click): launcher_args appended -> 'setsid tablonch -x'")

        -- opts.cmd wins over opts.launcher.
        before = #exec_calls
        launcher.click(0x110, 0, 0,
                       { cmd = "fuzzel", launcher = "tablonch" })
        check(ran(before, "setsid fuzzel"),
              "launcher (click): opts.cmd takes precedence over opts.launcher")

        -- Dropdown "All applications" row honours opts.launcher.
        local ok, dd = pcall(launcher.dropdown, { launcher = "tablonch" })
        local all_cb
        if ok and type(dd) == "table" and type(dd.items) == "table" then
            for _, row in ipairs(dd.items) do
                if type(row) == "table" and row.label == "All applications" then
                    all_cb = row.callback
                end
            end
        end
        check(all_cb ~= nil,
              "launcher: dropdown has an 'All applications' row")
        if all_cb then
            before = #exec_calls
            local cb_ok = pcall(all_cb)
            check(cb_ok and ran(before, "setsid tablonch"),
                  "launcher (dropdown): 'All applications' runs the "
                  .. "configured launcher")
        end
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
-- layout: per-tag MangoWM layout switcher.
-- --------------------------------------------------------------------

do
    local layout = loaded["layout"]
    if layout then
        local saved_query = panel.query
        local saved_dispatch = panel.dispatch
        local dispatches = {}

        local mon_json = '{"monitors":['
            .. '{"name":"DP-1","active":false,"layout_symbol":"DW",'
            .. '"tags":[{"index":1,"is_active":true,"layout":"DW","client_count":0},'
            .. '{"index":2,"is_active":false,"layout":"F","client_count":0}]},'
            .. '{"name":"DP-2","active":true,"layout_symbol":"F",'
            .. '"tags":[{"index":1,"is_active":false,"layout":"DW","client_count":0},'
            .. '{"index":2,"is_active":true,"layout":"F","client_count":0}]}]}'
        local layouts_json = '{"layouts":['
            .. '{"symbol":"T","name":"tile"},'
            .. '{"symbol":"S","name":"scroller"},'
            .. '{"symbol":"M","name":"monocle"},'
            .. '{"symbol":"G","name":"grid"},'
            .. '{"symbol":"K","name":"deck"},'
            .. '{"symbol":"DW","name":"dwindle"},'
            .. '{"symbol":"F","name":"fair"}]}'

        panel.query = function(cmd)
            if cmd == "get all-monitors" then return mon_json end
            if cmd == "get layouts" then return layouts_json end
            return ""
        end
        panel.dispatch = function(cmd)
            dispatches[#dispatches + 1] = cmd
            return true
        end

        -- Active monitor is DP-2, whose active tag 2 uses symbol "F".
        check(layout.text({}) == "fair",
              "layout: M.text maps symbol F to 'fair' on the active monitor (got: %s)",
              tostring(layout.text({})))
        -- Explicit monitor option picks DP-1, active tag 1 uses "DW".
        check(layout.text({ monitor = "DP-1" }) == "dwindle",
              "layout: M.text({monitor='DP-1'}) maps DW to 'dwindle' (got: %s)",
              tostring(layout.text({ monitor = "DP-1" })))

        check(layout.icon({}) == nil,
              "layout: M.icon({}) == nil (hidden by default)")
        -- The last text query was DP-1 (dwindle) -> its layout icon.
        check(layout.icon({ show_icon = true }) == "layout-dwindle",
              "layout: M.icon follows the current layout (got: %s)",
              tostring(layout.icon({ show_icon = true })))
        check(layout.icon({ show_icon = true, icon = "custom" }) == "custom",
              "layout: M.icon honours the icon option")
        layout.text({})
        check(layout.icon({ show_icon = true }) == "layout-fair",
              "layout: active-monitor fair -> layout-fair (got: %s)",
              tostring(layout.icon({ show_icon = true })))

        -- icon_only: empty text and the per-layout icon without show_icon.
        check(layout.text({ icon_only = true }) == "",
              "layout: icon_only makes M.text return '' (got: %s)",
              tostring(layout.text({ icon_only = true })))
        check(layout.icon({ icon_only = true }) == "layout-fair",
              "layout: icon_only implies the per-layout icon (got: %s)",
              tostring(layout.icon({ icon_only = true })))
        check(layout.icon({ icon_only = true, icon = "custom" }) == "custom",
              "layout: icon_only honours the icon option")
        check(layout.text({}) == "fair",
              "layout: text is back to 'fair' without icon_only")

        -- Every default layout maps to an existing distinct icon file.
        local icon_cases = {
            { sym = "T",  name = "tile" },
            { sym = "S",  name = "scroller" },
            { sym = "M",  name = "monocle" },
            { sym = "G",  name = "grid" },
            { sym = "K",  name = "deck" },
            { sym = "DW", name = "dwindle" },
            { sym = "F",  name = "fair" },
        }
        local all_icons = true
        local seen_icons = {}
        for _, c in ipairs(icon_cases) do
            local j = mon_json:gsub('"is_active":true,"layout":"F"',
                                    '"is_active":true,"layout":"' .. c.sym .. '"', 1)
            panel.query = function(cmd)
                if cmd == "get all-monitors" then return j end
                if cmd == "get layouts" then return layouts_json end
                return ""
            end
            layout.text({})
            local ic = layout.icon({ show_icon = true })
            if ic ~= ("layout-" .. c.name) then
                all_icons = false
            end
            seen_icons[ic] = true
            local f = io.open(root .. "icons/" .. tostring(ic) .. ".png", "rb")
            if not f then
                all_icons = false
            else
                f:close()
            end
        end
        check(all_icons,
              "layout: 7 layouts map to layout-<name> icons that exist")
        local unique = 0
        for _ in pairs(seen_icons) do unique = unique + 1 end
        check(unique == 7, "layout: 7 layouts use 7 distinct icons (got: %d)",
              unique)

        -- Unknown layout falls back to the generic layout.png icon.
        local j_unknown = mon_json:gsub('"is_active":true,"layout":"F"',
                                        '"is_active":true,"layout":"CT"', 1)
        panel.query = function(cmd)
            if cmd == "get all-monitors" then return j_unknown end
            if cmd == "get layouts" then return layouts_json end
            return ""
        end
        layout.text({})
        check(layout.icon({ show_icon = true }) == "layout",
              "layout: unknown layout falls back to icons/layout.png (got: %s)",
              tostring(layout.icon({ show_icon = true })))

        panel.query = function(cmd)
            if cmd == "get all-monitors" then return mon_json end
            if cmd == "get layouts" then return layouts_json end
            return ""
        end
        layout.text({})

        -- Left click cycles the current layout and uses comma-separated IPC.
        check(layout.click(0x110, 0, 0, {}) == true,
              "layout: left click is handled")
        check(dispatches[#dispatches] == "setlayout,tile",
              "layout: left click on fair cycles to 'setlayout,tile' (got: %s)",
              tostring(dispatches[#dispatches]))
        check(layout.click(0x111, 0, 0, {}) == false,
              "layout: right click returns false (opens dropdown)")

        dispatches = {}
        panel.dispatch = function(cmd)
            dispatches[#dispatches + 1] = cmd
            return true
        end
        check(layout.scroll(-1, { monitor = "DP-1" }) == true,
              "layout: scroll down is handled")
        check(dispatches[#dispatches] == "setlayout,deck",
              "layout: scroll down on dwindle goes to 'setlayout,deck' (got: %s)",
              tostring(dispatches[#dispatches]))

        local ok, dd = pcall(layout.dropdown, {})
        check(ok and type(dd) == "table" and type(dd.items) == "table",
              "layout: dropdown returns a table")
        if ok and type(dd) == "table" and type(dd.items) == "table" then
            check(dd.title == "Layout — tag 2",
                  "layout: dropdown title names the active tag (got: %s)",
                  tostring(dd.title))
            check(#dd.items == 7,
                  "layout: dropdown lists all 7 default layouts (got: %d)",
                  #dd.items)
            local marked, tile_cb = nil, nil
            local icons_ok = true
            local want_icons = {
                ["  tile"] = "layout-tile",
                ["  scroller"] = "layout-scroller",
                ["  monocle"] = "layout-monocle",
                ["  grid"] = "layout-grid",
                ["  deck"] = "layout-deck",
                ["  dwindle"] = "layout-dwindle",
                ["● fair"] = "layout-fair",
            }
            for _, row in ipairs(dd.items) do
                if type(row) == "table" and row.label == "● fair" then
                    marked = row
                end
                if type(row) == "table" and row.label == "  tile" then
                    tile_cb = row.callback
                end
                if type(row) == "table" then
                    local want = want_icons[row.label]
                    if want and row.icon ~= want then icons_ok = false end
                end
            end
            check(marked ~= nil, "layout: dropdown marks the current layout '● fair'")
            check(tile_cb ~= nil, "layout: dropdown has a '  tile' row")
            check(icons_ok,
                  "layout: dropdown rows carry their per-layout icon names")
            if tile_cb then
                dispatches = {}
                local cb_ok = pcall(tile_cb)
                check(cb_ok and dispatches[#dispatches] == "setlayout,tile",
                      "layout (dropdown): row callback runs 'setlayout,tile'")
            end
        end

        -- M.init registers the event-driven monitor watch.
        local mon_watch = nil
        for _, w in ipairs(watches) do
            if w.cmd == "mmsg watch all-monitors" then mon_watch = w end
        end
        if type(layout.init) == "function" then
            layout.init({})
            mon_watch = nil
            for _, w in ipairs(watches) do
                if w.cmd == "mmsg watch all-monitors" then mon_watch = w end
            end
        end
        check(mon_watch ~= nil,
              "layout: M.init registers an 'mmsg watch all-monitors' watch")

        -- Custom layouts list overrides the cycle set and trims entries.
        dispatches = {}
        check(layout.click(0x110, 0, 0, { layouts = "tile, fair" }) == true,
              "layout: click with custom layouts is handled")
        check(dispatches[#dispatches] == "setlayout,tile",
              "layout: custom layouts cycle works (got: %s)",
              tostring(dispatches[#dispatches]))

        panel.query = saved_query
        panel.dispatch = saved_dispatch
    end
end

-- --------------------------------------------------------------------
-- Regression tests for code-review fixes.
-- --------------------------------------------------------------------
do
    -- 1. audio / audio_mic shell-quote sink/source names containing single quotes.
    local audio = dofile(root .. "modules/audio.lua")
    set_canned("pactl list short sinks", "1\tbad'sink\tPipeWire\ts32le\tRUNNING\n")
    set_canned("get-default-sink", "bad'sink\n")
    set_canned("get-sink-volume", "Volume: front-left: 50%\n")
    set_canned("get-sink-mute", "Mute: no\n")
    exec_calls = {}
    local add = audio.dropdown({})
    local clicked_sink = false
    if type(add) == "table" and type(add.items) == "table" then
        for _, row in ipairs(add.items) do
            if type(row) == "table" and row.label and row.label:find("bad'sink", 1, true) then
                row.callback()
                clicked_sink = true
            end
        end
    end
    local got_quoted = false
    for _, cmd in ipairs(exec_calls) do
        if cmd:find("'bad'\\''sink'", 1, true) then got_quoted = true end
    end
    check(clicked_sink and got_quoted,
          "regression/audio: sink name with single quote is shell-escaped")

    local mic = dofile(root .. "modules/audio_mic.lua")
    set_canned("pactl list short sources", "2\tbad'src\tPipeWire\ts32le\tRUNNING\n")
    set_canned("get-default-source", "bad'src\n")
    set_canned("get-source-volume", "Volume: front-left: 60%\n")
    set_canned("get-source-mute", "Mute: no\n")
    exec_calls = {}
    local mdd = mic.dropdown({})
    local clicked_src = false
    if type(mdd) == "table" and type(mdd.items) == "table" then
        for _, row in ipairs(mdd.items) do
            if type(row) == "table" and row.label and row.label:find("bad'src", 1, true) then
                row.callback()
                clicked_src = true
            end
        end
    end
    local got_src_quoted = false
    for _, cmd in ipairs(exec_calls) do
        if cmd:find("'bad'\\''src'", 1, true) then got_src_quoted = true end
    end
    check(clicked_src and got_src_quoted,
          "regression/audio_mic: source name with single quote is shell-escaped")

    -- 2. String opts coercion in launcher, power, and mpris.
    local launcher = dofile(root .. "modules/launcher.lua")
    local lok, ltxt = pcall(launcher.text, { label = "applications", max_chars = "4" })
    check(lok and ltxt == "appl",
          "regression/launcher: string max_chars works (got: %s)", tostring(ltxt))
    check(launcher.icon({ show_icon = "false" }) == nil,
          "regression/launcher: show_icon='false' hides icon")

    local power = dofile(root .. "modules/power.lua")
    local pok, ptxt = pcall(power.text, { label = "battery", max_chars = "3", show_battery = "false" })
    check(pok and ptxt == "bat",
          "regression/power: string max_chars/show_battery='false' work (got: %s)", tostring(ptxt))
    check(power.icon({ show_icon = "false" }) == nil,
          "regression/power: show_icon='false' hides icon")

    -- 3. mpris string max_chars + Paused player after Playing player does not clobber status.
    local mpris = dofile(root .. "modules/mpris.lua")
    set_canned("gdbus call", "")
    set_canned("playerctl -l", "alpha\nbeta\n")
    set_canned("playerctl -p 'alpha' status", "Playing\n")
    set_canned("playerctl -p 'beta' status", "Paused\n")
    set_canned("playerctl -p 'alpha' metadata", "A Long Song Title|Artist Name\n")
    local mok, mtxt = pcall(mpris.text, { max_chars = "12" })
    check(mok and type(mtxt) == "string" and #mtxt > 0,
          "regression/mpris: string max_chars works (got: %s)", tostring(mtxt))
    local micon = mpris.icon({ show_icon = true })
    check(micon == "play",
          "regression/mpris: trailing Paused player does not overwrite Playing status (got: %s)",
          tostring(micon))
    check(mpris.icon({ show_icon = "false" }) == nil,
          "regression/mpris: show_icon='false' hides icon")

    -- 4. network.lua preserves literal backslashes from nmcli -t.
    local net = dofile(root .. "modules/network.lua")
    set_canned("device status", "wlan0:wifi:connected:Home\\\\WiFi\n")
    set_canned("device wifi list", "*:Home\\\\WiFi:80:WPA2\n")
    set_canned("connection show --active", "Home\\\\WiFi:802-11-wireless:wlan0\n")
    local nok, ntxt = pcall(net.text, {})
    check(nok and ntxt:find("Home\\WiFi", 1, true) ~= nil,
          "regression/network: literal backslash in SSID preserved (got: %s)",
          tostring(ntxt))
end

-- --------------------------------------------------------------------

print(string.format("RESULT: %d passed, %d failed", passed, failed))
os.exit(failed == 0 and 0 or 1)
