-- test_modules.lua — contract tests for the bundled mbar Lua modules.
--
-- Runs under lua5.3 (or plain lua). Installs stub `panel` and `mbar` tables,
-- loads every module from modules/ with loadfile(), and asserts the host contract:
--   * M.text(opts) -> string, never errors
--   * M.tick_ms is nil, 0 (event-driven), or a number in 100..60000
--   * M.dropdown(opts) -> table with width > 0 and lines/items tables;
--     every items row has sep == true or a string label; callbacks run
--     without error (panel.exec / panel.exec_async are stubbed, so nothing escapes).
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

-- Find the repo root: the test lives in tests/lua/, modules in modules/.
local script = arg and arg[0] or "tests/lua/test_modules.lua"
local root = script:match("^(.*)tests/lua/[^/]*$") or "./"
if root == "" then root = "./" end

-- Allow modules to require("_util"), require("_pactl"), etc. from modules/.
package.path = root .. "modules/?.lua;" .. package.path

-- --------------------------------------------------------------------
-- Stub panel & mbar host APIs (mirrors src/lua_widget.c / lua_children.c).
-- panel.exec and panel.exec_async return canned strings matched by
-- substring (handling `;`-separated compound commands + printf separators);
-- anything unknown returns "" so no module ever reaches a real shell.
-- --------------------------------------------------------------------

local exec_calls = {}
local sync_exec_calls = {}
local async_exec_calls = {}

-- Deferred async delivery mode for testing inflight/pending coalescing.
local async_defer = false
local async_queue = {}

-- Canned command outputs, keyed by substring of the command.
local canned = {}

local function set_canned(pattern, output)
    canned[pattern] = output
end

local function match_single_canned(segment)
    -- Longest matching pattern wins, so per-player patterns like
    -- "playerctl -p 'firefox.instance_1_2599' status" are not shadowed
    -- by a generic "playerctl status" entry.
    local best_pat, best_out
    for pat, out in pairs(canned) do
        if #pat > (best_pat and #best_pat or -1)
           and segment:find(pat, 1, true) then
            best_pat, best_out = pat, out
        end
    end
    if best_pat then return best_out end
    return ""
end

local function eval_canned(cmd)
    if not cmd:find(";", 1, true) then
        return match_single_canned(cmd)
    end
    local parts = {}
    for seg in cmd:gmatch("[^;]+") do
        local trimmed = seg:match("^%s*(.-)%s*$")
        local pfmt = trimmed:match("^printf%s+'([^']*)'$")
        if pfmt then
            parts[#parts + 1] = pfmt:gsub("\\n", "\n"):gsub("\\t", "\t")
        else
            parts[#parts + 1] = match_single_canned(trimmed)
        end
    end
    local out = table.concat(parts)
    return (out:gsub("[\r\n]+$", ""))
end

local function flush_async()
    while #async_queue > 0 do
        local job = table.remove(async_queue, 1)
        if job.cb then job.cb(eval_canned(job.cmd)) end
    end
end

-- panel.watch() registrations (cmd + callback), filled by M.init() calls.
local watches = {}

local function reset_watches()
    for i = #watches, 1, -1 do watches[i] = nil end
end

-- mbar.subscribe() registrations (topic + callback).
local subscriptions = {}

local function reset_subscriptions()
    for i = #subscriptions, 1, -1 do subscriptions[i] = nil end
end

-- Native monitor state backing panel.monitors() / panel.active_layout().
local mock_monitors = nil

local function mock_active_layout(mon_name)
    if not mock_monitors or #mock_monitors == 0 then return nil end
    local chosen = nil
    for _, m in ipairs(mock_monitors) do
        if mon_name and mon_name ~= "" then
            if m.name == mon_name then chosen = m; break end
        elseif m.is_active then
            chosen = m; break
        end
    end
    chosen = chosen or mock_monitors[1]
    local sym, tag_idx = nil, nil
    if type(chosen.tags) == "table" then
        for _, t in ipairs(chosen.tags) do
            if t.is_active then
                sym = t.layout
                tag_idx = t.index
                break
            end
        end
    end
    if not sym or sym == "" then sym = chosen.layout_symbol end
    if not sym or sym == "" then return nil end
    return sym, tag_idx, chosen.name
end

panel = {
    exec = function(cmd)
        exec_calls[#exec_calls + 1] = cmd
        sync_exec_calls[#sync_exec_calls + 1] = cmd
        return eval_canned(cmd)
    end,
    exec_async = function(cmd, cb)
        exec_calls[#exec_calls + 1] = cmd
        async_exec_calls[#async_exec_calls + 1] = cmd
        if async_defer then
            async_queue[#async_queue + 1] = { cmd = cmd, cb = cb }
            return true
        end
        if cb then cb(eval_canned(cmd)) end
        return true
    end,
    log = function(_msg) end,
    now = function() return os.clock() * 1000 end,
    dispatch = function(_cmd) return true end,
    query = function(_cmd) return "" end,
    watch = function(cmd, cb)
        watches[#watches + 1] = { cmd = cmd, cb = cb }
        return true
    end,
    monitors = function()
        return mock_monitors
    end,
    active_layout = mock_active_layout,
    BTN_LEFT = 0x110,
    BTN_RIGHT = 0x111,
    BTN_MIDDLE = 0x112,
}

mbar = {
    subscribe = function(topic, cb)
        subscriptions[#subscriptions + 1] = { topic = topic, cb = cb }
        return true
    end,
    publish = function(topic, payload)
        for _, s in ipairs(subscriptions) do
            if s.topic == topic and type(s.cb) == "function" then
                s.cb(topic, payload)
            end
        end
        return true
    end,
}

-- --------------------------------------------------------------------
-- Module discovery + generic contract checks.
-- --------------------------------------------------------------------

local modules = {
    "hello", "clock_extra", "cpu_temp", "pomodoro",
    "quickmenu", "audio", "audio_mic", "network",
    "mpris", "launcher", "power", "layout",
    "ipc_workspaces", "ipc_taskbar", "ipc_layout", "ipc_keyboard", "ipc_tray",
}

local loaded = {}

for _, name in ipairs(modules) do
    local path = root .. "modules/" .. name .. ".lua"
    local f, err = loadfile(path)
    if not f then
        fail("load %s: %s", name, tostring(err))
    else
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
            local text_ok = ok and (type(s) == "string" or (type(s) == "table" and type(s.text) == "string"))
            check(text_ok, "%s: M.text({}) returns a string or {text=...} table", name)
        else
            pass("%s: no M.text (dropdown-only module), skipped", name)
        end

        -- tick_ms: nil, 0 (purely event-driven), or 100..60000 ms.
        local tick = M.tick_ms
        if tick == nil then
            pass("%s: tick_ms is nil (ok)", name)
        elseif type(tick) == "function" then
            local ok, v = pcall(tick)
            check(ok and type(v) == "number" and (v == 0 or (v >= 100 and v <= 60000)),
                  "%s: tick_ms() returns 0 or a number in 100..60000 (got: %s)",
                  name, ok and tostring(v) or "<error>")
        elseif type(tick) == "number" and (tick == 0 or (tick >= 100 and tick <= 60000)) then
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
                    local function validate_rows(list, path_pfx)
                        for i, row in ipairs(list) do
                            local loc = path_pfx .. "[" .. i .. "]"
                            if type(row) ~= "table" then
                                return false, loc .. " not a table"
                            end
                            local t = row.type
                            if t == "card" or t == "group" then
                                if type(row.items) ~= "table" then
                                    return false, loc .. ": card requires items table"
                                end
                                local ok_c, err_c = validate_rows(row.items, loc .. ".items")
                                if not ok_c then return false, err_c end
                            elseif t == "header" then
                                if type(row.label) ~= "string" then
                                    return false, loc .. ": header requires string label"
                                end
                            elseif t == "slider" then
                                if type(row.value) ~= "number" then
                                    return false, loc .. ": slider requires numeric value"
                                end
                            elseif t == "image" then
                                if type(row.title) ~= "string" then
                                    return false, loc .. ": image requires string title"
                                end
                            elseif t == "action_row" then
                                if type(row.buttons) ~= "table" then
                                    return false, loc .. ": action_row requires buttons table"
                                end
                            elseif row.sep == true then
                                -- separator row: fine
                            elseif type(row.label) == "string" then
                                -- labelled row: fine
                            else
                                return false,
                                    ("%s: sep==true, string label, or valid type required "
                                     .. "(type=%s sep=%s label=%s)"):format(
                                        loc, tostring(t), tostring(row.sep), tostring(row.label))
                            end
                        end
                        return true, nil
                    end
                    local rows_ok, bad = validate_rows(dd.items, "items")
                    check(rows_ok, "%s: dropdown items rows well-formed%s",
                          name, bad and (": " .. bad) or "")
                    local function run_cbs(list, path_pfx)
                        for i, row in ipairs(list) do
                            local loc = path_pfx .. "[" .. i .. "]"
                            if type(row) == "table" then
                                if (row.type == "card" or row.type == "group") and type(row.items) == "table" then
                                    local ok2, err2 = run_cbs(row.items, loc .. ".items")
                                    if not ok2 then return false, err2 end
                                elseif row.type == "action_row" and type(row.buttons) == "table" then
                                    for j, btn in ipairs(row.buttons) do
                                        if type(btn) == "table" and type(btn.callback) == "function" then
                                            local ok2, err2 = pcall(btn.callback)
                                            if not ok2 then return false, loc .. ".buttons[" .. j .. "]: " .. tostring(err2) end
                                        end
                                    end
                                else
                                    for _, fn_key in ipairs({ "callback", "on_mute", "action_callback" }) do
                                        if type(row[fn_key]) == "function" then
                                            local ok2, err2 = pcall(row[fn_key])
                                            if not ok2 then return false, loc .. "." .. fn_key .. ": " .. tostring(err2) end
                                        end
                                    end
                                    if type(row.on_change) == "function" then
                                        local ok2, err2 = pcall(row.on_change, row.value or 0)
                                        if not ok2 then return false, loc .. ".on_change: " .. tostring(err2) end
                                    end
                                    if type(row.on_commit) == "function" then
                                        local ok2, err2 = pcall(row.on_commit, row.value or 0)
                                        if not ok2 then return false, loc .. ".on_commit: " .. tostring(err2) end
                                    end
                                end
                            end
                        end
                        return true, nil
                    end
                    local cb_ok, cb_err = run_cbs(dd.items, "items")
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
-- error and record watches / subscriptions cleanly.
-- --------------------------------------------------------------------

for _, name in ipairs(modules) do
    local M = loaded[name]
    if M and type(M.init) == "function" then
        reset_watches()
        reset_subscriptions()
        local ok, err = pcall(M.init, {})
        check(ok, "%s: M.init({}) runs without error%s",
              name, ok and "" or (": " .. tostring(err)))
        if ok then
            if #watches > 0 then
                pass("%s: M.init registered %d watch(es)", name, #watches)
            elseif #subscriptions > 0 then
                pass("%s: M.init registered %d StateBus subscription(s)",
                     name, #subscriptions)
            else
                pass("%s: M.init({}) registered no watches (ok)", name)
            end
        end
    end
end

-- --------------------------------------------------------------------
-- _util.lua unit tests (shq, trim, opt_bool, truncate_utf8).
-- --------------------------------------------------------------------

do
    local U = require("_util")
    check(U.shq("simple") == "'simple'", "_util.shq: plain string")
    check(U.shq("") == "''", "_util.shq: empty string")
    check(U.shq("bad'sink'name") == "'bad'\\''sink'\\''name'",
          "_util.shq: escapes embedded single quotes")
    check(U.shq(42) == "'42'", "_util.shq: converts number")

    check(U.trim("  hello \t\r\n") == "hello", "_util.trim: strips whitespace")
    check(U.trim("") == "", "_util.trim: empty string")
    check(U.trim(nil) == "", "_util.trim: nil returns empty string")

    check(U.opt_bool(nil, false) == false, "_util.opt_bool: nil -> default false")
    check(U.opt_bool(nil, true) == true, "_util.opt_bool: nil -> default true")
    check(U.opt_bool(true, false) == true, "_util.opt_bool: boolean true")
    check(U.opt_bool(false, true) == false, "_util.opt_bool: boolean false")
    for _, fv in ipairs({ "false", "FALSE", "False", "0", "no", "NO", "off", "OFF", "", "  " }) do
        check(U.opt_bool(fv, true) == false,
              "_util.opt_bool(%q) == false", fv)
    end
    for _, tv in ipairs({ "true", "TRUE", "1", "yes", "on", "custom" }) do
        check(U.opt_bool(tv, false) == true,
              "_util.opt_bool(%q) == true", tv)
    end

    check(U.truncate_utf8(nil, 10) == nil, "_util.truncate_utf8: nil -> nil")
    check(U.truncate_utf8("short", 10) == "short", "_util.truncate_utf8: short unchanged")
    check(U.truncate_utf8("applications", "4", false) == "appl",
          "_util.truncate_utf8: string max_chars without ellipsis")
    check(U.truncate_utf8("applications", "4") == "app…",
          "_util.truncate_utf8: string max_chars with default ellipsis")
    check(U.truncate_utf8("short", 0) == "short", "_util.truncate_utf8: max<=0 unchanged")
    local cyr = U.truncate_utf8("Яндекс", 5, false)
    check(cyr == "Ян" and utf8.len(cyr) ~= nil,
          "_util.truncate_utf8: Cyrillic never split mid-codepoint (got: %s)", tostring(cyr))
    local emo = U.truncate_utf8("😀😀😀", 5, false)
    check(emo == "😀" and utf8.len(emo) ~= nil,
          "_util.truncate_utf8: 4-byte emoji never split mid-codepoint (got: %s)", tostring(emo))
end

-- --------------------------------------------------------------------
-- audio / audio_mic: canned pactl output, async caching, zero-fork icon.
-- --------------------------------------------------------------------

set_canned("get-sink-volume",
    "Volume: front-left: 39321 /  48% / -8.93 dB, front-right: 39321 /  52% / -8.93 dB\n")
set_canned("get-sink-mute", "Mute: no\n")
set_canned("pactl list sinks",
    "Sink #0\n" ..
    "\tName: alsa_output.pci-0000_00_1f.3.analog-stereo\n" ..
    "\tDescription: Built-in Speakers\n" ..
    "Sink #1\n" ..
    "\tName: alsa_output.pci-0000_01_00.1.hdmi-stereo\n" ..
    "\tDescription: HDMI Display Audio\n")
set_canned("pactl list sink-inputs",
    "Sink Input #7\n" ..
    "\tSink: 0\n" ..
    "\tMute: no\n" ..
    "\tVolume: front-left: 32768 /  60% / 0 dB, front-right: 32768 /  60% / 0 dB\n" ..
    "\t\tapplication.name = \"Firefox\"\n")
set_canned("get-default-sink",
    "alsa_output.pci-0000_00_1f.3.analog-stereo\n")

set_canned("get-source-volume",
    "Volume: front-left: 32768 /  42% / -12.00 dB, front-right: 32768 /  42% / -12.00 dB\n")
set_canned("get-source-mute", "Mute: no\n")
set_canned("pactl list sources",
    "Source #0\n" ..
    "\tName: alsa_input.pci-0000_00_1f.3.analog-stereo\n" ..
    "\tDescription: Studio Mic\n" ..
    "Source #1\n" ..
    "\tName: alsa_input.pci-0000_00_1f.3.analog-stereo.monitor\n" ..
    "\tDescription: Monitor of Built-in Speakers\n")
set_canned("pactl list source-outputs", "")
set_canned("get-default-source",
    "alsa_input.pci-0000_00_1f.3.analog-stereo\n")

do
    local audio = loaded["audio"]
    local mic = loaded["audio_mic"]

    -- Event-driven refresh uses exec_async (1 combined fork, 0 blocking exec).
    local sync_before = #sync_exec_calls
    local async_before = #async_exec_calls
    audio.on_event("Event 'change' on sink #0")
    check(#sync_exec_calls == sync_before,
          "audio: background refresh makes 0 blocking panel.exec calls")
    check(#async_exec_calls == async_before + 1,
          "audio: background refresh uses 1 combined panel.exec_async call (got: %d)",
          #async_exec_calls - async_before)

    local exec_before = #exec_calls
    local ok, s = pcall(audio.text, {})
    check(ok and type(s) == "string" and s:find("50%%", 1, false) ~= nil,
          "audio: M.text contains canned volume 50%% (got: %s)",
          ok and tostring(s) or "<error>")
    check(#exec_calls == exec_before,
          "audio: M.text reads cached state with 0 extra forks")

    -- M.icon must trigger ZERO subprocess forks.
    exec_before = #exec_calls
    local a1 = audio.icon({ show_icon = true })
    check(a1 == "volume", "audio: M.icon({show_icon=true}) == 'volume' (got: %s)",
          tostring(a1))
    check(audio.icon({}) == nil, "audio: M.icon({}) == nil (hidden by default)")
    check(audio.icon({ show_icon = "false" }) == nil,
          "audio: M.icon({show_icon='false'}) == nil (Decision Gate 5.1)")
    check(audio.icon({ show_icon = true, icon = "myvol" }) == "myvol",
          "audio: M.icon respects icon override")
    check(#exec_calls == exec_before,
          "audio: M.icon calls trigger 0 subprocess forks (got: %d)",
          #exec_calls - exec_before)

    -- Muted state updated via watch event, then read from cache.
    set_canned("get-sink-mute", "Mute: yes\n")
    audio.on_event("Event 'change' on sink #0")
    exec_before = #exec_calls
    check(audio.text({}) == "vol 50% muted",
          "audio: muted text is 'vol 50%% muted' (got: %s)", tostring(audio.text({})))
    check(audio.icon({ show_icon = true }) == "mute",
          "audio: M.icon returns 'mute' when muted (got: %s)",
          tostring(audio.icon({ show_icon = true })))
    check(audio.icon({ show_icon = true, icon = "myvol" }) == "myvol",
          "audio: single icon override covers the muted state")
    check(audio.icon({ show_icon = true, icon_mute = "my_mute" }) == "my_mute",
          "audio: icon_mute overrides the muted state")
    check(#exec_calls == exec_before,
          "audio: muted M.text + M.icon trigger 0 subprocess forks")
    set_canned("get-sink-mute", "Mute: no\n")
    audio.on_event("Event 'change' on server #0")

    -- sink-input events now refresh audio; source/client remain filtered out.
    exec_before = #exec_calls
    audio.on_event("Event 'change' on source #1")
    audio.on_event("Event 'new' on client #12")
    check(#exec_calls == exec_before,
          "audio: irrelevant pactl subscribe events trigger 0 refreshes")
    audio.on_event("Event 'change' on sink-input #5")
    check(#exec_calls == exec_before + 1,
          "audio: sink-input subscribe event triggers refresh")

    -- Coalescing test: 5 rapid events while async is in flight -> 1 inflight + 1 follow-up.
    async_defer = true
    async_queue = {}
    async_before = #async_exec_calls
    for _ = 1, 5 do
        audio.on_event("Event 'change' on sink #0")
    end
    check(#async_queue == 1,
          "audio: 5 rapid events while inflight spawn only 1 async job (got: %d)",
          #async_queue)
    -- M.text and M.icon while inflight must spawn 0 extra jobs.
    audio.text({})
    audio.icon({ show_icon = true })
    check(#async_queue == 1,
          "audio: M.text/M.icon while inflight spawn 0 extra jobs")
    flush_async()
    async_defer = false
    check(#async_exec_calls - async_before == 2,
          "audio: coalesced pending_refresh runs exactly 1 follow-up (total 2, got: %d)",
          #async_exec_calls - async_before)

    -- Dropdown uses 3 grouped cards (Master, Output Devices, Applications) with 0 sync execs.
    local sync_dd_before = #sync_exec_calls
    local ok2, dd = pcall(audio.dropdown, {})
    check(#sync_exec_calls == sync_dd_before,
          "audio: dropdown makes 0 blocking panel.exec calls")
    check(ok2 and type(dd) == "table" and type(dd.items) == "table"
          and #dd.items == 3
          and dd.items[1].type == "card" and dd.items[1].title == "Master"
          and dd.items[2].type == "card" and dd.items[2].title == "Output Devices"
          and dd.items[3].type == "card" and dd.items[3].title == "Applications",
          "audio: dropdown has Master, Output Devices, and Applications cards")
    if ok2 and dd.items[1] and dd.items[2] and dd.items[3] then
        local master_s = dd.items[1].items[1]
        check(master_s and master_s.type == "slider" and master_s.max == 150
              and master_s.mark == 100 and master_s.warn_above == true,
              "audio: master slider supports 0..150%% with 100%% mark")
        check(dd.items[2].items[1].label == "Built-in Speakers",
              "audio: devices card shows human-readable Description (got: %s)",
              tostring(dd.items[2].items[1].label))
        local stream_s = dd.items[3].items[1]
        check(stream_s and stream_s.type == "slider" and stream_s.label == "Firefox"
              and type(stream_s.action_callback) == "function",
              "audio: applications card shows Firefox stream with route toggle")
        stream_s.action_callback()
        local _, dd_exp = pcall(audio.dropdown, {})
        local saw_move = false
        for _, row in ipairs(dd_exp.items[3].items) do
            if type(row.label) == "string" and row.label:find("HDMI Display Audio", 1, true) then
                saw_move = true
                if type(row.callback) == "function" then row.callback() end
            end
        end
        check(saw_move, "audio: expanding stream route lists HDMI Display Audio")
    end

    -- audio_mic: refresh via watch event, verify text, monitor filtering, zero-fork icon.
    mic.on_event("Event 'change' on source #0")
    exec_before = #exec_calls
    local mok, ms = pcall(mic.text, {})
    check(mok and type(ms) == "string" and ms:find("42%%", 1, false) ~= nil,
          "audio_mic: M.text contains canned volume 42%% (got: %s)",
          mok and tostring(ms) or "?")
    check(mic.icon({ show_icon = true }) == "mic",
          "audio_mic: M.icon({show_icon=true}) == 'mic' (got: %s)",
          tostring(mic.icon({ show_icon = true })))
    check(mic.icon({}) == nil, "audio_mic: M.icon({}) == nil")
    check(mic.icon({ show_icon = "false" }) == nil,
          "audio_mic: M.icon({show_icon='false'}) == nil (Decision Gate 5.1)")
    check(#exec_calls == exec_before,
          "audio_mic: M.text + M.icon trigger 0 subprocess forks")

    set_canned("get-source-mute", "Mute: yes\n")
    mic.on_event("Event 'change' on source #0")
    exec_before = #exec_calls
    check(mic.icon({ show_icon = true }) == "mic_mute",
          "audio_mic: M.icon returns 'mic_mute' when muted")
    check(#exec_calls == exec_before,
          "audio_mic: muted M.icon triggers 0 subprocess forks")
    set_canned("get-source-mute", "Mute: no\n")
    mic.on_event("Event 'change' on source #0")

    -- audio_mic dropdown skips .monitor sources (checked inside Input Devices card).
    local mdd_ok, mdd = pcall(mic.dropdown, {})
    local saw_monitor = false
    if mdd_ok and type(mdd) == "table" and type(mdd.items) == "table" then
        for _, card in ipairs(mdd.items) do
            if type(card) == "table" and type(card.items) == "table" then
                for _, row in ipairs(card.items) do
                    if type(row) == "table" and type(row.label) == "string"
                       and (row.label:find("%.monitor$") or row.label:find("Monitor of", 1, true)) then
                        saw_monitor = true
                    end
                end
            end
        end
    end
    check(mdd_ok and not saw_monitor,
          "audio_mic: dropdown excludes .monitor sources")

    -- Fallback tick_ms is 30s (event-driven primary).
    check(audio.tick_ms() == 30000,
          "audio: tick_ms() == 30000 (got: %s)", tostring(audio.tick_ms()))
    check(mic.tick_ms() == 30000,
          "audio_mic: tick_ms() == 30000 (got: %s)", tostring(mic.tick_ms()))

    -- Watch registration + scroll volume steps.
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

    reset_watches()
    mic.init({})
    found = false
    for _, w in ipairs(watches) do
        if w.cmd:find("pactl subscribe", 1, true) then found = true end
    end
    check(found, "audio_mic: M.init registers a 'pactl subscribe' watch")

    before = #exec_calls
    mic.scroll(1, {})
    saw_up = false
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
    saw_down = false
    for i = before + 1, #exec_calls do
        if exec_calls[i]:find("pactl set-source-volume", 1, true)
           and exec_calls[i]:find("-5%", 1, true) then
            saw_down = true
        end
    end
    check(saw_down,
          "audio_mic: scroll(-1) (down) issues 'pactl set-source-volume -5%%'")
end

-- --------------------------------------------------------------------
-- network: canned nmcli output, async caching, zero-fork icon.
-- --------------------------------------------------------------------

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

do
    local net = loaded["network"]
    if net then
        check(net.tick_ms() == 30000,
              "network: tick_ms() == 30000 (got: %s)", tostring(net.tick_ms()))

        -- Trigger async refresh via nmcli monitor event (0 blocking exec).
        local sync_before = #sync_exec_calls
        net.on_event("enp4s0: connected")
        check(#sync_exec_calls == sync_before,
              "network: background refresh uses panel.exec_async (0 blocking exec)")

        local exec_before = #exec_calls
        local ok, s = pcall(net.text, {})
        check(ok and s == "Wired connection 1",
              "network (wired): M.text == 'Wired connection 1' (got: %s)",
              ok and tostring(s) or "<error>")
        check(net.icon({ show_icon = true }) == "ethernet",
              "network (wired): M.icon == 'ethernet' (got: %s)",
              tostring(net.icon({ show_icon = true })))
        check(net.icon({}) == nil, "network: M.icon({}) == nil (hidden by default)")
        check(net.icon({ show_icon = "false" }) == nil,
              "network: M.icon({show_icon='false'}) == nil (Decision Gate 5.1)")
        check(net.icon({ show_icon = true, icon_ethernet = "eth" }) == "eth",
              "network: icon_ethernet override honoured")
        check(#exec_calls == exec_before,
              "network (wired): M.text + M.icon trigger 0 subprocess forks (got: %d)",
              #exec_calls - exec_before)

        -- Loopback must never show up as a Disconnect/Connect row, and
        -- M.dropdown() must not make any blocking panel.exec() calls.
        local dd_sync_before = #sync_exec_calls
        local dd_ok, dd_w = pcall(net.dropdown, {})
        check(#sync_exec_calls == dd_sync_before,
              "network (wired): dropdown makes 0 blocking panel.exec calls (got: %d)",
              #sync_exec_calls - dd_sync_before)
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

        net.on_event("wlan0: connected")
        exec_before = #exec_calls
        local ok2, s2 = pcall(net.text, {})
        check(ok2 and type(s2) == "string" and s2:find("HomeWiFi", 1, true) ~= nil,
              "network (wifi): M.text contains 'HomeWiFi' (got: %s)",
              ok2 and tostring(s2) or "<error>")
        check(net.icon({ show_icon = true }) == "wifi",
              "network (wifi): M.icon == 'wifi' (got: %s)",
              tostring(net.icon({ show_icon = true })))
        check(#exec_calls == exec_before,
              "network (wifi): M.text + M.icon trigger 0 subprocess forks")

        local wifi_sync_before = #sync_exec_calls
        local ok3, dd = pcall(net.dropdown, {})
        check(#sync_exec_calls == wifi_sync_before,
              "network (wifi): dropdown makes 0 blocking panel.exec calls (got: %d)",
              #sync_exec_calls - wifi_sync_before)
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
        net.on_event("wlan0: disconnected")
        exec_before = #exec_calls
        check(net.icon({ show_icon = true }) == "offline",
              "network (offline): M.icon == 'offline' (got: %s)",
              tostring(net.icon({ show_icon = true })))
        check(net.text({}) == "offline",
              "network (offline): M.text == 'offline' (got: %s)",
              tostring(net.text({})))
        check(#exec_calls == exec_before,
              "network (offline): M.icon + M.text trigger 0 subprocess forks")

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
-- mpris: canned playerctl / gdbus output, async caching, zero-fork icon.
-- --------------------------------------------------------------------

local SEP = string.char(31)

local function set_two_players()
    set_canned("playerctl -l",
        "chromium.instance4630\nfirefox.instance_1_2599\n")
    set_canned("playerctl -p 'chromium.instance4630' status", "Stopped\n")
    set_canned("playerctl -p 'firefox.instance_1_2599' status", "Playing\n")
    set_canned("playerctl -p 'firefox.instance_1_2599' metadata",
        "Some Video" .. SEP .. "Channel" .. SEP .. "file:///tmp/art.png" .. SEP .. "180000000" .. SEP .. "45000000" .. SEP .. "/org/mpris/track/1\n")
    set_canned("CanSeek", "(<true>,)\n")
end

local function mpris_text_str(res)
    if type(res) == "table" then return res.text end
    return res
end

local function set_no_players()
    set_canned("playerctl -l", "")
    set_canned("ListNames", "")
    set_canned("PlaybackStatus", "")
    set_canned("Metadata", "")
    set_canned("CanSeek", "")
end

do
    local mpris = loaded["mpris"]
    if mpris then
        check(mpris.tick_ms() == 15000,
              "mpris: tick_ms() == 15000 (got: %s)", tostring(mpris.tick_ms()))

        -- Nothing playing, no players on the bus -> plain string (no controls).
        set_no_players()
        mpris.on_event("Stopped")
        local empty_res = mpris.text({})
        check(type(empty_res) == "string" and empty_res == "Nothing playing",
              "mpris (empty): M.text == plain 'Nothing playing' (got: %s)",
              tostring(empty_res))
        check(mpris.text({ hide_empty = true }) == "",
              "mpris (empty): M.text({hide_empty=true}) == '' (got: %s)",
              tostring(mpris.text({ hide_empty = true })))
        check(mpris.dropdown_tick({}) == 0,
              "mpris (empty): dropdown_tick returns 0")

        -- Two players: the default (first) player is Stopped while another
        -- is Playing — the widget must show the active one via exec_async.
        set_two_players()
        local sync_before = #sync_exec_calls
        mpris.on_event("Playing")
        check(#sync_exec_calls == sync_before,
              "mpris: background refresh uses panel.exec_async (0 blocking exec)")

        local exec_before = #exec_calls
        local ok, res = pcall(mpris.text, {})
        local s = mpris_text_str(res)
        check(ok and type(res) == "string" and s:find("Some Video", 1, true) ~= nil,
              "mpris (two players): M.text returns plain title by default "
              .. "(got: %s)", ok and tostring(s) or "<error>")
        local ok_ctrl, res_ctrl = pcall(mpris.text, { show_controls = true })
        local s_ctrl = mpris_text_str(res_ctrl)
        check(ok_ctrl and type(res_ctrl) == "table" and type(res_ctrl.controls) == "table"
              and #res_ctrl.controls == 2 and s_ctrl:find("Some Video", 1, true) ~= nil,
              "mpris (show_controls=true): M.text returns title + Prev/Next controls "
              .. "(got: %s)", ok_ctrl and tostring(s_ctrl) or "<error>")
        check(mpris.icon({ show_icon = true }) == "play",
              "mpris (two players): M.icon == 'play' (got: %s)",
              tostring(mpris.icon({ show_icon = true })))
        check(#exec_calls == exec_before,
              "mpris: M.text + M.icon trigger 0 subprocess forks (got: %d)",
              #exec_calls - exec_before)
        check(mpris.dropdown_tick({}) == 1000,
              "mpris (playing): dropdown_tick returns 1000")

        local sync_dd = #sync_exec_calls
        local async_dd = #exec_calls
        local ok2, dd = pcall(mpris.dropdown, {})
        check(#sync_exec_calls == sync_dd,
              "mpris: dropdown makes 0 blocking panel.exec calls")
        check(#exec_calls == async_dd,
              "mpris: fresh dropdown makes 0 extra async forks (got: %d)",
              #exec_calls - async_dd)
        check(ok2 and type(dd) == "table" and type(dd.title) == "string"
              and dd.title:find("firefox", 1, true) ~= nil
              and #dd.items == 2
              and dd.items[1].type == "card" and dd.items[1].title == "Now Playing"
              and dd.items[2].type == "card" and dd.items[2].title == "Players",
              "mpris (two players): dropdown combines Now Playing+Playback and shows Players card "
              .. "(got: %s)", ok2 and tostring(dd and dd.title) or "<error>")

        -- Paused scenario: the active player is Paused -> pause icon, controls kept, tick=0.
        set_canned("playerctl -p 'firefox.instance_1_2599' status", "Paused\n")
        mpris.on_event("Paused")
        exec_before = #exec_calls
        check(mpris.icon({ show_icon = true }) == "pause",
              "mpris (paused): M.icon == 'pause' (got: %s)",
              tostring(mpris.icon({ show_icon = true })))
        check(type(mpris.text({ show_controls = true })) == "table",
              "mpris (paused): M.text keeps Prev/Next controls while paused when show_controls=true")
        check(mpris.dropdown_tick({}) == 0,
              "mpris (paused): dropdown_tick returns 0")
        check(#exec_calls == exec_before,
              "mpris (paused): M.icon triggers 0 subprocess forks")

        -- Yandex Music case: long Cyrillic title with '|' inside, empty artist.
        set_canned("playerctl -p 'firefox.instance_1_2599' metadata",
            "Яндекс Музыка | собираем музыку и подкасты для вас" .. SEP .. SEP .. SEP .. "0" .. SEP .. "0" .. SEP .. "\n")
        set_canned("playerctl -p 'firefox.instance_1_2599' status", "Playing\n")
        mpris.on_event("Playing")
        ok, res = pcall(mpris.text, {})
        s = mpris_text_str(res)
        check(ok and s:find("Яндекс Музыка |", 1, true) ~= nil,
              "mpris (yandex): M.text preserves '|' delimiter in title (got: %s)",
              ok and tostring(s) or "<error>")
        check(ok and s ~= "Nothing playing",
              "mpris (yandex): M.text is not 'Nothing playing'")
        check(ok and #s <= 31,
              "mpris (yandex): M.text truncated to max_chars 28 + ellipsis "
              .. "(len: %d)", ok and #s or -1)
        check(ok and s:sub(-3) == "…",
              "mpris (yandex): truncated title ends with an ellipsis")

        -- Explicit player selection: opts.player picks that player.
        set_two_players()
        ok, res = pcall(mpris.text, { player = "firefox.instance_1_2599" })
        s = mpris_text_str(res)
        check(ok and s:find("Some Video", 1, true) ~= nil,
              "mpris (explicit player): opts.player honoured (got: %s)",
              ok and tostring(s) or "<error>")

        -- Dropdown switch: player list lives inside Players card (dd.items[2]).
        set_two_players()
        ok2, dd = pcall(mpris.dropdown, {})
        local switch_cb
        if ok2 and type(dd) == "table" and type(dd.items) == "table" and dd.items[2] then
            for _, row in ipairs(dd.items[2].items) do
                if type(row) == "table" and type(row.label) == "string"
                   and row.label:find("chromium", 1, true) then
                    switch_cb = row.callback
                end
            end
        end
        check(switch_cb ~= nil,
              "mpris: dropdown Players card lists detected player 'chromium'")
        if switch_cb then
            local ok3 = pcall(switch_cb)
            check(ok3, "mpris: switch callback runs without error")
            ok, res = pcall(mpris.text, {})
            s = mpris_text_str(res)
            check(ok and s:find("Some Video", 1, true) ~= nil,
                  "mpris (switch): stopped preferred player falls back to "
                  .. "the active one (got: %s)",
                  ok and tostring(s) or "<error>")
        end

        -- gdbus fallback: escaped quotes + multi-artist join.
        set_canned("playerctl -l", "")
        set_canned("ListNames",
            "(['org.freedesktop.DBus', 'org.mpris.MediaPlayer2.vlc'])\n")
        set_canned("PlaybackStatus", "('Paused',)\n")
        set_canned("Metadata",
            "{'xesam:title': <'Don\\'t Stop'>, 'xesam:artist': <['Artist One', 'Artist Two']>}\n")
        mpris.on_event("Paused")
        ok, res = pcall(mpris.text, { max_chars = 64 })
        s = mpris_text_str(res)
        check(ok and s:find("Don't Stop", 1, true) ~= nil
              and s:find("Artist One, Artist Two", 1, true) ~= nil,
              "mpris (gdbus): parses escaped quotes and joins artists (got: %s)",
              ok and tostring(s) or "<error>")
        check(mpris.icon({ show_icon = true }) == "pause",
              "mpris (gdbus): M.icon == 'pause' when Paused (got: %s)",
              tostring(mpris.icon({ show_icon = true })))

        ok2, dd = pcall(mpris.dropdown, {})
        check(ok2 and type(dd) == "table" and type(dd.items) == "table"
              and #dd.items == 1 and dd.items[1].title == "Now Playing",
              "mpris (single player): dropdown hides Players card when <= 1 player")

        -- gdbus Properties.GetAll fast path: 1 fork fetches status + metadata + pos + can_seek.
        set_canned("playerctl -l", "")
        set_canned("ListNames", "(['org.mpris.MediaPlayer2.spotify'],)\n")
        set_canned("Properties.GetAll",
            "({'PlaybackStatus': <'Playing'>, 'CanSeek': <true>, 'Position': <int64 30000000>, " ..
            "'Metadata': <{'xesam:title': <'Single Fork'>, 'xesam:artist': <['GetAll Band']>, " ..
            "'mpris:length': <int64 120000000>}>},)\n")
        local gdbus_before = #exec_calls
        mpris.on_event("Playing")
        local gdbus_calls = #exec_calls - gdbus_before
        ok, res = pcall(mpris.text, { max_chars = 64 })
        s = mpris_text_str(res)
        check(ok and s == "Single Fork — GetAll Band",
              "mpris (gdbus GetAll): parses title + artist in single call (got: %s)",
              ok and tostring(s) or "<error>")
        check(gdbus_calls <= 3,
              "mpris (gdbus GetAll): collapses 4 Properties.Get forks into 1 GetAll (total execs: %d)",
              gdbus_calls)
        local ok_ga_dd, ga_dd = pcall(mpris.dropdown, {})
        local ga_slider = ok_ga_dd and ga_dd and ga_dd.items and ga_dd.items[1]
                          and ga_dd.items[1].items and ga_dd.items[1].items[2]
        check(type(ga_slider) == "table" and ga_slider.type == "slider"
              and ga_slider.value == 30 and ga_slider.max == 120
              and ga_slider.disabled == false,
              "mpris (gdbus GetAll): parses int64 Position (30s) and CanSeek (true) (got val=%s max=%s disabled=%s)",
              tostring(ga_slider and ga_slider.value),
              tostring(ga_slider and ga_slider.max),
              tostring(ga_slider and ga_slider.disabled))
        set_canned("Properties.GetAll", "")

        -- YouTube xesam:url artwork fallback when mpris:artUrl is omitted by browser.
        set_canned("playerctl -l", "firefox\n")
        set_canned("playerctl -p 'firefox' status", "Playing\n")
        set_canned("playerctl -p 'firefox' metadata",
            "YT Video" .. SEP .. "" .. SEP .. "" .. SEP .. "120000000" .. SEP .. "1000000" .. SEP .. "/org/mpris/MediaPlayer2/firefox" .. SEP .. "https://www.youtube.com/watch?v=-M6CyIdA5vI&t=1900s\n")
        mpris.on_event("Playing")
        local ok_yt, dd_yt = pcall(mpris.dropdown, {})
        local yt_path = ok_yt and dd_yt and dd_yt.items and dd_yt.items[1]
                        and dd_yt.items[1].items and dd_yt.items[1].items[1]
                        and dd_yt.items[1].items[1].path
        check(yt_path == "https://i.ytimg.com/vi/-M6CyIdA5vI/hqdefault.jpg",
              "mpris (youtube fallback): derives i.ytimg.com thumbnail from xesam:url (got: %s)",
              tostring(yt_path))

        -- No players at all -> Now Playing card shows 'No media player running', no Players card.
        set_no_players()
        mpris.on_event("Stopped")
        ok2, dd = pcall(mpris.dropdown, {})
        local has_placeholder = false
        if ok2 and dd.items[1] and dd.items[1].items and dd.items[1].items[1] then
            has_placeholder = (dd.items[1].items[1].subtitle == "No media player running")
        end
        check(ok2 and #dd.items == 1 and has_placeholder,
              "mpris (no players): dropdown shows 'No media player running' in Now Playing card")

        set_no_players()
    end
end

-- mpris: watch registration, click/scroll commands.
do
    local mpris = loaded["mpris"]
    if mpris then
        reset_watches()
        mpris.init({})
        local found = false
        for _, w in ipairs(watches) do
            if w.cmd:find("playerctl", 1, true)
               and w.cmd:find("-F", 1, true)
               and w.cmd:find("metadata", 1, true)
               and w.cmd:find("mpris:artUrl", 1, true) then
                found = true
            end
        end
        check(found, "mpris: M.init registers a playerctl -F metadata watch (including artUrl)")

        local cb_ok = true
        for _, w in ipairs(watches) do
            if w.cmd:find("playerctl", 1, true) and type(w.cb) == "function" then
                local ok2 = pcall(w.cb, "Playing")
                if not ok2 then cb_ok = false end
            end
        end
        check(cb_ok, "mpris: watch callback('Playing') runs without error")

        -- Two-player bus so click/scroll have an active player to control.
        set_two_players()
        mpris.on_event("Playing")

        check(mpris.click(0x111, 0, 0, {}) == false,
              "mpris (click): right click returns false to open dropdown (default menu_on='right')")

        local before = #exec_calls
        local lmb_ret = mpris.click(0x110, 0, 0, {})
        local saw_toggle = false
        for i = before + 1, #exec_calls do
            if exec_calls[i]:find("playerctl %-p 'firefox.instance_1_2599' play%-pause", 1, false) then
                saw_toggle = true
                break
            end
        end
        check(lmb_ret == true and saw_toggle,
              "mpris (click): left click issues 'playerctl -p <active> play-pause'")

        before = #exec_calls
        local mmb_ret = mpris.click(0x112, 0, 0, {})
        local saw_mmb_next = false
        for i = before + 1, #exec_calls do
            if exec_calls[i]:find("playerctl %-p 'firefox.instance_1_2599' next", 1, false) then
                saw_mmb_next = true
                break
            end
        end
        check(mmb_ret == true and saw_mmb_next,
              "mpris (click): middle click issues 'playerctl -p <active> next'")

        check(mpris.click(0x110, 0, 0, { menu_on = "left" }) == false,
              "mpris (click): menu_on='left' makes left click open dropdown")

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

            before = #exec_calls
            local cb_ok = true
            for _, row in ipairs(dd.items) do
                if type(row) == "table" and type(row.callback) == "function" then
                    local ok2 = pcall(row.callback)
                    if not ok2 then cb_ok = false; break end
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

        pomo.click(0x110, 0, 0, {})

        local stable = true
        for _ = 1, 20 do
            if pomo.text({}) ~= "pomodoro 25:00" then stable = false; break end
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

        local before = #exec_calls
        launcher.click(0x110, 0, 0, {})
        check(ran(before, "rofi %-show drun"),
              "launcher (click): default command is 'rofi -show drun'")

        before = #exec_calls
        launcher.click(0x110, 0, 0, { launcher = "tablonch" })
        check(ran(before, "setsid tablonch"),
              "launcher (click): opts.launcher runs 'setsid tablonch'")

        before = #exec_calls
        launcher.click(0x110, 0, 0,
                       { launcher = "tablonch", launcher_args = "-x" })
        check(ran(before, "setsid tablonch %-x"),
              "launcher (click): launcher_args appended -> 'setsid tablonch -x'")

        before = #exec_calls
        launcher.click(0x110, 0, 0,
                       { cmd = "fuzzel", launcher = "tablonch" })
        check(ran(before, "setsid fuzzel"),
              "launcher (click): opts.cmd takes precedence over opts.launcher")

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
                  "launcher (dropdown): 'All applications' runs the configured launcher")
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

        local bat_tmp = os.tmpname()
        local bf = io.open(bat_tmp, "w")
        bf:write("82\n")
        bf:close()
        local p_exec_before = #exec_calls
        local p_sync_before = #sync_exec_calls
        check(power.text({ show_battery = true, battery_path = bat_tmp }) == "82%",
              "power (battery): M.text == '82%%' via direct sysfs read (got: %s)",
              tostring(power.text({ show_battery = true, battery_path = bat_tmp })))
        check(#exec_calls == p_exec_before and #sync_exec_calls == p_sync_before,
              "power (battery): direct sysfs read triggers 0 subprocess forks")
        os.remove(bat_tmp)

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

            local before = #exec_calls
            local cb_ok = true
            for _, row in ipairs(dd.items) do
                if type(row) == "table" and type(row.callback) == "function" then
                    local ok2 = pcall(row.callback)
                    if not ok2 then cb_ok = false; break end
                end
            end
            check(cb_ok, "power: session callbacks run without error")
            check(#exec_calls > before,
                  "power: session callbacks issue exec calls")
        end
    end
end


-- --------------------------------------------------------------------
-- cpu_temp: cached hwmon discovery + explicit opts.path override.
-- --------------------------------------------------------------------

do
    local cpu = loaded["cpu_temp"]
    if cpu then
        local t_tmp = os.tmpname()
        local tf = io.open(t_tmp, "w")
        tf:write("54300\n")
        tf:close()
        local exec_before = #exec_calls
        check(cpu.text({ path = t_tmp, label = "CPU" }) == "CPU 54",
              "cpu_temp: opts.path reads millidegrees directly (got: %s)",
              tostring(cpu.text({ path = t_tmp, label = "CPU" })))
        local dd = cpu.dropdown({ path = t_tmp })
        check(type(dd) == "table" and type(dd.lines) == "table"
              and dd.lines[1]:find("54.3 C", 1, true) ~= nil,
              "cpu_temp: dropdown formats opts.path reading")
        check(#exec_calls == exec_before,
              "cpu_temp: triggers 0 subprocess forks")
        os.remove(t_tmp)
        check(cpu.text({ path = t_tmp, label = "CPU" }) == "CPU n/a",
              "cpu_temp: missing file falls back to 'CPU n/a'")
    end
end

-- --------------------------------------------------------------------
-- layout: native panel.active_layout / panel.monitors + StateBus.
-- --------------------------------------------------------------------

do
    local layout = loaded["layout"]
    if layout then
        local saved_query = panel.query
        local saved_dispatch = panel.dispatch
        local saved_active_layout = panel.active_layout
        local dispatches = {}

        local function make_monitors(dp2_sym)
            return {
                {
                    name = "DP-1",
                    is_active = false,
                    layout_symbol = "DW",
                    tags = {
                        { index = 1, is_active = true,  is_urgent = false, layout = "DW", client_count = 0 },
                        { index = 2, is_active = false, is_urgent = false, layout = "F",  client_count = 0 },
                    },
                },
                {
                    name = "DP-2",
                    is_active = true,
                    layout_symbol = dp2_sym,
                    tags = {
                        { index = 1, is_active = false, is_urgent = false, layout = "DW",    client_count = 0 },
                        { index = 2, is_active = true,  is_urgent = false, layout = dp2_sym, client_count = 0 },
                    },
                },
            }
        end

        mock_monitors = make_monitors("F")
        panel.dispatch = function(cmd)
            dispatches[#dispatches + 1] = cmd
            return true
        end

        -- Purely event-driven: tick_ms() == 0, subscribes to "monitors", 0 watch forks.
        check(layout.tick_ms() == 0,
              "layout: tick_ms() == 0 (purely event-driven, got: %s)",
              tostring(layout.tick_ms()))
        reset_watches()
        reset_subscriptions()
        layout.init({})
        local sub_monitors = false
        for _, s in ipairs(subscriptions) do
            if s.topic == "monitors" and type(s.cb) == "function" then
                sub_monitors = true
            end
        end
        check(sub_monitors,
              "layout: M.init subscribes to StateBus 'monitors' topic")
        check(#watches == 0,
              "layout: M.init registers 0 subprocess watches (no mmsg watch; got: %d)",
              #watches)

        -- Active monitor is DP-2, whose active tag 2 uses symbol "F".
        check(layout.text({}) == "fair",
              "layout: M.text maps symbol F to 'fair' on the active monitor (got: %s)",
              tostring(layout.text({})))
        -- Explicit monitor option picks DP-1, active tag 1 uses "DW".
        check(layout.text({ monitor = "DP-1" }) == "dwindle",
              "layout: M.text({monitor='DP-1'}) maps DW to 'dwindle' (got: %s)",
              tostring(layout.text({ monitor = "DP-1" })))

        -- Fallback to panel.monitors() when panel.active_layout is nil.
        panel.active_layout = nil
        check(layout.text({}) == "fair",
              "layout: panel.monitors() fallback maps F to 'fair' (got: %s)",
              tostring(layout.text({})))
        check(layout.text({ monitor = "DP-1" }) == "dwindle",
              "layout: panel.monitors() fallback honours opts.monitor (got: %s)",
              tostring(layout.text({ monitor = "DP-1" })))
        panel.active_layout = saved_active_layout

        -- Icon options + Decision Gate 5.1 ("false" string handling).
        check(layout.icon({}) == nil,
              "layout: M.icon({}) == nil (hidden by default)")
        check(layout.icon({ show_icon = "false" }) == nil,
              "layout: M.icon({show_icon='false'}) == nil (Decision Gate 5.1)")
        check(layout.text({ icon_only = "false" }) == "fair",
              "layout: M.text({icon_only='false'}) keeps text 'fair' (Decision Gate 5.1)")
        check(layout.icon({ icon_only = "false" }) == nil,
              "layout: M.icon({icon_only='false'}) == nil (Decision Gate 5.1)")

        layout.text({ monitor = "DP-1" })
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
            mock_monitors = make_monitors(c.sym)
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
        mock_monitors = make_monitors("CT")
        layout.text({})
        check(layout.icon({ show_icon = true }) == "layout",
              "layout: unknown layout falls back to icons/layout.png (got: %s)",
              tostring(layout.icon({ show_icon = true })))

        mock_monitors = make_monitors("F")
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
                ["  tile"]     = "layout-tile",
                ["  scroller"] = "layout-scroller",
                ["  monocle"]  = "layout-monocle",
                ["  grid"]     = "layout-grid",
                ["  deck"]     = "layout-deck",
                ["  dwindle"]  = "layout-dwindle",
                ["● fair"]     = "layout-fair",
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

        -- Custom layouts list overrides the cycle set and trims entries.
        dispatches = {}
        check(layout.click(0x110, 0, 0, { layouts = "tile, fair" }) == true,
              "layout: click with custom layouts is handled")
        check(dispatches[#dispatches] == "setlayout,tile",
              "layout: custom layouts cycle works (got: %s)",
              tostring(dispatches[#dispatches]))

        mock_monitors = nil
        panel.query = saved_query
        panel.dispatch = saved_dispatch
        panel.active_layout = saved_active_layout
    end
end

-- --------------------------------------------------------------------
-- Regression tests for code-review & Wave 3 performance audit fixes.
-- --------------------------------------------------------------------
do
    -- 1. audio / audio_mic shell-quote sink/source names containing single quotes.
    local audio = dofile(root .. "modules/audio.lua")
    set_canned("pactl list sinks", "Sink #1\n\tName: bad'sink\n\tDescription: bad'sink\n")
    set_canned("get-default-sink", "bad'sink\n")
    set_canned("get-sink-volume", "Volume: front-left: 50%\n")
    set_canned("get-sink-mute", "Mute: no\n")
    exec_calls = {}
    audio.on_event("Event 'change' on sink #1")
    local add = audio.dropdown({})
    local clicked_sink = false
    if type(add) == "table" and type(add.items) == "table" and add.items[2] then
        for _, row in ipairs(add.items[2].items) do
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
    set_canned("pactl list sources", "Source #2\n\tName: bad'src\n\tDescription: bad'src\n")
    set_canned("get-default-source", "bad'src\n")
    set_canned("get-source-volume", "Volume: front-left: 60%\n")
    set_canned("get-source-mute", "Mute: no\n")
    exec_calls = {}
    mic.on_event("Event 'change' on source #2")
    local mdd = mic.dropdown({})
    local clicked_src = false
    if type(mdd) == "table" and type(mdd.items) == "table" and mdd.items[2] then
        for _, row in ipairs(mdd.items[2].items) do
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

    -- 3. mpris string max_chars + Paused player after Playing player does not clobber status
    --    + M.icon triggers zero extra subprocess forks.
    local mpris = dofile(root .. "modules/mpris.lua")
    set_canned("gdbus call", "")
    set_canned("playerctl -l", "alpha\nbeta\n")
    set_canned("playerctl -p 'alpha' status", "Playing\n")
    set_canned("playerctl -p 'beta' status", "Paused\n")
    set_canned("playerctl -p 'alpha' metadata", "A Long Song Title" .. SEP .. "Artist Name\n")
    local mok, mres = pcall(mpris.text, { max_chars = "12" })
    local mtxt = mpris_text_str(mres)
    check(mok and type(mtxt) == "string" and #mtxt > 0,
          "regression/mpris: string max_chars works (got: %s)", tostring(mtxt))
    local before_icon = #exec_calls
    local micon = mpris.icon({ show_icon = true })
    check(micon == "play",
          "regression/mpris: trailing Paused player does not overwrite Playing status (got: %s)",
          tostring(micon))
    check(mpris.icon({ show_icon = "false" }) == nil,
          "regression/mpris: show_icon='false' hides icon")
    check(#exec_calls == before_icon,
          "regression/mpris: M.icon after M.text triggers 0 extra forks")

    -- 4. network.lua preserves literal backslashes from nmcli -t and zero-fork M.icon.
    local net = dofile(root .. "modules/network.lua")
    set_canned("device status", "wlan0:wifi:connected:Home\\\\WiFi\n")
    set_canned("device wifi list", "*:Home\\\\WiFi:80:WPA2\n")
    set_canned("connection show --active", "Home\\\\WiFi:802-11-wireless:wlan0\n")
    local nok, ntxt = pcall(net.text, {})
    check(nok and ntxt:find("Home\\WiFi", 1, true) ~= nil,
          "regression/network: literal backslash in SSID preserved (got: %s)",
          tostring(ntxt))
    before_icon = #exec_calls
    check(net.icon({ show_icon = true }) == "wifi",
          "regression/network: M.icon reads cached wifi state")
    check(net.icon({ show_icon = "false" }) == nil,
          "regression/network: show_icon='false' hides icon")
    check(#exec_calls == before_icon,
          "regression/network: M.icon after M.text triggers 0 extra forks")

    -- 5. Per-widget environment isolation: _pactl uses the widget's bound `panel`,
    --    NOT the global fallback `panel` (critical for src/lua_widget.c ctx closures).
    local env_watches = 0
    local env_asyncs = 0
    local widget_env = setmetatable({
        panel = {
            watch = function(_cmd, _cb) env_watches = env_watches + 1; return true end,
            exec_async = function(_cmd, cb) env_asyncs = env_asyncs + 1; if cb then cb("Volume: 77%\n---MUTE---\nMute: no") end; return true end,
            exec = function() return "" end,
            now = function() return 1000 end,
            BTN_MIDDLE = 0x112,
        },
    }, { __index = _G })
    local chunk = assert(loadfile(root .. "modules/audio.lua", "t", widget_env))
    local isolated_audio = chunk()
    isolated_audio.init({})
    check(env_watches == 1 and env_asyncs == 1 and isolated_audio.text({}) == "vol 77%",
          "regression/_pactl: binds widget-local panel env (watches=%d asyncs=%d text=%s)",
          env_watches, env_asyncs, tostring(isolated_audio.text({})))
    local dd_res = isolated_audio.dropdown({})
    check(type(dd_res) == "table" and env_asyncs == 1,
          "regression/_pactl: fresh M.dropdown triggers 0 extra async forks (asyncs=%d)",
          env_asyncs)

    -- 6. Fallback when panel.exec_async is absent (sync exec fallback) + 30s stale refresh.
    local fake_now = 1000
    local sync_count = 0
    local sync_env = setmetatable({
        panel = {
            exec = function(_cmd)
                sync_count = sync_count + 1
                return "Volume: front-left: 64%\n---MUTE---\nMute: no"
            end,
            now = function() return fake_now end,
            BTN_MIDDLE = 0x112,
        },
    }, { __index = _G })
    local sync_audio = assert(loadfile(root .. "modules/audio.lua", "t", sync_env))()
    check(sync_audio.text({}) == "vol 64%" and sync_count == 1,
          "regression/_pactl: sync fallback populates cache on first text() (count=%d)",
          sync_count)
    check(sync_audio.icon({ show_icon = true }) == "volume" and sync_count == 1,
          "regression/_pactl: sync fallback M.icon triggers 0 extra forks (count=%d)",
          sync_count)
    fake_now = 1000 + 30000
    check(sync_audio.text({}) == "vol 64%" and sync_count == 2,
          "regression/_pactl: 30s stale fallback tick refreshes once (count=%d)",
          sync_count)
    check(sync_audio.text({}) == "vol 64%" and sync_count == 2,
          "regression/_pactl: immediate post-refresh M.text triggers 0 extra forks (count=%d)",
          sync_count)
end

-- --------------------------------------------------------------------
-- Multi-compositor custom IPC modules (_ipc + ipc_*).
-- --------------------------------------------------------------------
do
    local I = require("_ipc")
    local S = I.SPLIT_MARK

    -- _ipc helpers: CSV unescaping (lswt -c iat escapes ',' as '\,'), tag mask, lua_quote, split_output.
    local id, app, title = I.parse_lswt_csv_line("abc123,app.one,First\\, With Comma")
    check(id == "abc123" and app == "app.one" and title == "First, With Comma",
          "_ipc: parse_lswt_csv_line unescapes comma in title")
    local id2, app2, title2 = I.parse_lswt_csv_line("def456,<NULL>,Second\\, Two\\, Three")
    check(id2 == "def456" and app2 == "" and title2 == "Second, Two, Three",
          "_ipc: parse_lswt_csv_line handles <NULL> and multiple commas")
    check(I.river_tag_mask(1) == 1 and I.river_tag_mask(2) == 2
          and I.river_tag_mask(4) == 8 and I.river_tag_mask(0) == nil,
          "_ipc: river_tag_mask computes 1-based bitmasks")
    check(I.lua_quote("a'b\"c") == '"a\'b\\"c"',
          "_ipc: lua_quote escapes quotes cleanly")
    check(I.normalize_sway_layout("stacked") == "stacking"
          and I.normalize_sway_layout("tabbed") == "tabbed",
          "_ipc: normalize_sway_layout maps stacked -> stacking")
    local sp1, sp2 = I.split_output("hello\n" .. S .. "\nworld")
    local ep1, ep2 = I.split_output(S .. "\nonly2")
    check(sp1 == "hello" and sp2 == "world" and ep1 == "" and ep2 == "only2",
          "_ipc: split_output handles populated and empty segments")
    check(I.next_free_num({ { id = 1 }, { id = 2 }, { id = 4 } }) == 3,
          "_ipc: next_free_num finds lowest gap")

    local function make_ipc_env(handlers)
        local calls = {}
        local watches = {}
        local env = setmetatable({
            panel = {
                BTN_LEFT = 0x110, BTN_RIGHT = 0x111, BTN_MIDDLE = 0x112,
                exec = function(cmd)
                    calls[#calls + 1] = cmd
                    return handlers(cmd) or ""
                end,
                exec_async = function(cmd, cb)
                    calls[#calls + 1] = cmd
                    local out = handlers(cmd) or ""
                    if cb then cb(out) end
                    return true
                end,
                watch = function(cmd, cb)
                    watches[#watches + 1] = { cmd = cmd, cb = cb }
                    return true
                end,
                log = function() end,
                now = function() return 1000 end,
            },
        }, { __index = _G })
        return env, calls, watches
    end

    local function has_call(calls, needle)
        for _, c in ipairs(calls) do
            if c:find(needle, 1, true) then return true end
        end
        return false
    end

    -- 1. Hyprland legacy (.conf) vs Hyprland 0.56+ (Lua config)
    do
        local env, calls, watches = make_ipc_env(function(cmd)
            if cmd:find("activeworkspace", 1, true) then
                return "2\n" .. S .. "\n1\t1\t1\tDP-1\n2\t2\t2\tDP-1\n3\t3\t1\tHDMI-A-1"
            end
            if cmd:find("activewindow", 1, true) then
                return "0xabc\tTerm\n" .. S .. "\n0xabc\t2\tkitty\tTerm\n0xdef\t1\tapp\tEditor"
            end
            if cmd:find("getoption general:layout", 1, true) then return "dwindle" end
            if cmd:find("getoption general.layout", 1, true) then return "dwindle" end
            if cmd:find("hyprctl -j devices", 1, true) then return "wl_keyboard\tRussian\t1\tus,ru" end
            return "ok"
        end)

        -- Legacy workspaces (with monitor filtering & inline_controls)
        local ws_old = assert(loadfile(root .. "modules/ipc_workspaces.lua", "t", env))()
        ws_old.init({ backend = "hyprland", monitor = "DP-1" })
        check(ws_old.text({ backend = "hyprland", monitor = "DP-1" }) == "1 [2]",
              "ipc_workspaces/hyprland: text() filters by monitor")
        local ic = ws_old.text({ backend = "hyprland", monitor = "DP-1", inline_controls = "true" })
        check(type(ic) == "table" and #ic.controls == 2 and ic.controls[1].label == "1",
              "ipc_workspaces/hyprland: inline_controls returns clickable ws buttons")
        ic.controls[1].callback()
        check(has_call(calls, "hyprctl dispatch workspace '1'"),
              "ipc_workspaces/hyprland: inline control switches workspace")
        ws_old.click(0x110, 0, 0, { backend = "hyprland", monitor = "DP-1" })
        check(has_call(calls, "hyprctl dispatch workspace 'e+1'"),
              "ipc_workspaces/hyprland: legacy dispatch workspace")

        local tb_old = assert(loadfile(root .. "modules/ipc_taskbar.lua", "t", env))()
        tb_old.init({ backend = "hyprland" })
        check(tb_old.text({ backend = "hyprland" }) == "Term (2)", "ipc_taskbar/hyprland: text()")
        local tbic = tb_old.text({ backend = "hyprland", inline_controls = "true" })
        check(type(tbic) == "table" and #tbic.controls == 2,
              "ipc_taskbar/hyprland: inline_controls returns cycle buttons")
        tb_old.scroll(-1, { backend = "hyprland" })
        check(has_call(calls, "hyprctl dispatch focuswindow address:'0xdef'"),
              "ipc_taskbar/hyprland: unified clients-list scroll focuses prev client")

        local lo_old = assert(loadfile(root .. "modules/ipc_layout.lua", "t", env))()
        lo_old.init({ backend = "hyprland" })
        check(lo_old.text({ backend = "hyprland" }) == "dwindle", "ipc_layout/hyprland: text()")
        lo_old.click(0x110, 0, 0, { backend = "hyprland" })
        check(has_call(calls, "hyprctl keyword general:layout 'master'"),
              "ipc_layout/hyprland: legacy keyword")

        local kb_old = assert(loadfile(root .. "modules/ipc_keyboard.lua", "t", env))()
        kb_old.init({ backend = "hyprland" })
        check(kb_old.text({ backend = "hyprland" }) == "RU", "ipc_keyboard/hyprland: uppercases RU")
        check(#watches == 4 and watches[1].cmd == watches[2].cmd
              and watches[2].cmd == watches[3].cmd and watches[3].cmd == watches[4].cmd,
              "ipc_*/hyprland: all 4 widgets share identical socket2 watch cmd for dedup")

        -- Hyprland 0.56+ Lua config
        for i = #calls, 1, -1 do calls[i] = nil end
        local ws_lua = assert(loadfile(root .. "modules/ipc_workspaces.lua", "t", env))()
        ws_lua.init({ backend = "hyprland-lua" })
        ws_lua.click(0x110, 0, 0, { backend = "hyprland-lua" })
        check(has_call(calls, [[hyprctl dispatch 'hl.dsp.focus({ workspace = "e+1" })']]),
              "ipc_workspaces/hyprland-lua: uses hl.dsp.focus workspace")

        local tb_lua = assert(loadfile(root .. "modules/ipc_taskbar.lua", "t", env))()
        tb_lua.init({ backend = "hyprland-lua" })
        tb_lua.scroll(-1, { backend = "hyprland-lua" })
        local dd_lua = tb_lua.dropdown({ backend = "hyprland-lua" })
        dd_lua.items[1].callback()
        dd_lua.items[#dd_lua.items].callback()
        check(has_call(calls, 'hl.dsp.focus({ window = "address:0xdef" })')
              and has_call(calls, 'hl.dsp.focus({ window = "address:0xabc" })')
              and has_call(calls, "hl.dsp.window.close()"),
              "ipc_taskbar/hyprland-lua: unified cycling + hl.dsp.window/focus APIs")

        local lo_lua = assert(loadfile(root .. "modules/ipc_layout.lua", "t", env))()
        lo_lua.init({ backend = "hyprland-lua" })
        lo_lua.click(0x110, 0, 0, { backend = "hyprland-lua" })
        check(has_call(calls, "getoption general.layout")
              and has_call(calls, [[hyprctl eval 'hl.config({ general = { layout = "master" } })']]),
              "ipc_layout/hyprland-lua: uses general.layout and hyprctl eval")
    end

    -- 2. Sway (counts, urgent, next empty, monitor filter, stacked->stacking, unified cycle)
    do
        local env, calls = make_ipc_env(function(cmd)
            if cmd:find("get_workspaces", 1, true) then
                return "1\t1\tfalse\ttrue\tDP-1\n2\t2\ttrue\tfalse\tDP-1\n4\t4\tfalse\tfalse\tHDMI-A-1\n"
                    .. S .. "\n1\t1\n2\t3"
            end
            if cmd:find("ws_leaves", 1, true) then
                return "5\t1\tfalse\tapp.one\tOne\n7\t2\ttrue\tapp.two\tTwo"
            end
            if cmd:find("swaymsg -rt get_tree", 1, true) then return "stacked" end
            if cmd:find("get_inputs", 1, true) then return "1:kb\tEnglish (US)\t0\tEnglish (US),Russian" end
            return ""
        end)
        local ws = assert(loadfile(root .. "modules/ipc_workspaces.lua", "t", env))()
        ws.init({ backend = "sway", monitor = "DP-1" })
        check(ws.text({ backend = "sway", monitor = "DP-1" }) == "1! [2]",
              "ipc_workspaces/sway: urgent + monitor filter")
        local wdd = ws.dropdown({ backend = "sway", monitor = "DP-1" })
        check(wdd.items[1].label:find("(1) !", 1, true) ~= nil
              and wdd.items[2].label:find("(3)", 1, true) ~= nil
              and wdd.items[#wdd.items].label == "+ Next empty workspace",
              "ipc_workspaces/sway: dropdown has window counts, urgent, and + Next empty")
        wdd.items[#wdd.items].callback()
        check(has_call(calls, "swaymsg workspace '3'"),
              "ipc_workspaces/sway: + Next empty picks lowest free integer")
        ws.click(0x110, 0, 0, { backend = "sway", monitor = "DP-1" })
        check(has_call(calls, "swaymsg workspace '1'"), "ipc_workspaces/sway: wraps to workspace 1")

        local tb = assert(loadfile(root .. "modules/ipc_taskbar.lua", "t", env))()
        tb.init({ backend = "sway" })
        check(tb.text({ backend = "sway" }) == "Two (2)", "ipc_taskbar/sway: text()")
        tb.scroll(1, { backend = "sway" })
        check(has_call(calls, "swaymsg '[con_id=5] focus'"),
              "ipc_taskbar/sway: unified clients-list scroll focuses next window")

        local lo = assert(loadfile(root .. "modules/ipc_layout.lua", "t", env))()
        lo.init({ backend = "sway" })
        check(lo.text({ backend = "sway" }) == "stacking",
              "ipc_layout/sway: normalizes stacked -> stacking")
        local ldd = lo.dropdown({ backend = "sway" })
        check(ldd.items[4].label == "● stacking",
              "ipc_layout/sway: marks stacking active in dropdown")
        lo.click(0x110, 0, 0, { backend = "sway" })
        check(has_call(calls, "swaymsg layout 'splith'"),
              "ipc_layout/sway: wraps cleanly from stacking -> splith")

        local kb = assert(loadfile(root .. "modules/ipc_keyboard.lua", "t", env))()
        kb.init({ backend = "sway" })
        check(kb.text({ backend = "sway" }) == "US", "ipc_keyboard/sway: text()")
        kb.click(0x110, 0, 0, { backend = "sway" })
        check(has_call(calls, "swaymsg input 'type:keyboard' xkb_switch_layout 'next'"),
              "ipc_keyboard/sway: switches layout")
    end

    -- 3. Niri (counts, urgent, next empty, ws label map, in-place KeyboardLayoutSwitched)
    do
        local env, calls, watches = make_ipc_env(function(cmd)
            if cmd:find("is_urgent", 1, true) then
                return "10\t1\t1\ttrue\tfalse\teDP-1\n20\t2\tweb\tfalse\ttrue\teDP-1\n"
                    .. S .. "\n10\n20\n20"
            end
            if cmd:find("niri msg -j windows", 1, true) then
                return "10\t1\n20\tweb\n" .. S .. "\n2\t10\ttrue\tapp.one\tFirst\n3\t20\tfalse\tapp.two\tSecond"
            end
            if cmd:find("niri msg -j keyboard-layouts", 1, true) then return "0\tEnglish (US)\31Russian" end
            return ""
        end)
        local ws = assert(loadfile(root .. "modules/ipc_workspaces.lua", "t", env))()
        ws.init({ backend = "niri", monitor = "eDP-1" })
        check(ws.text({ backend = "niri", monitor = "eDP-1" }) == "[1] web!",
              "ipc_workspaces/niri: text() includes urgent")
        local wdd = ws.dropdown({ backend = "niri", monitor = "eDP-1" })
        check(wdd.items[1].label:find("(1)", 1, true) ~= nil
              and wdd.items[2].label:find("(2) !", 1, true) ~= nil
              and wdd.items[#wdd.items].label == "+ Next empty workspace",
              "ipc_workspaces/niri: dropdown has counts, urgent, and + Next empty")
        wdd.items[#wdd.items].callback()
        check(has_call(calls, "niri msg action focus-workspace '3'"),
              "ipc_workspaces/niri: + Next empty targets trailing workspace")

        local tb = assert(loadfile(root .. "modules/ipc_taskbar.lua", "t", env))()
        tb.init({ backend = "niri" })
        check(tb.text({ backend = "niri" }) == "First (2)", "ipc_taskbar/niri: text()")
        local tdd = tb.dropdown({ backend = "niri" })
        check(tdd.items[2].label:find("[web]", 1, true) ~= nil,
              "ipc_taskbar/niri: maps workspace_id to workspace name")
        tdd.items[2].callback()
        check(has_call(calls, "niri msg action focus-window --id '3'"), "ipc_taskbar/niri: focuses id")
        tb.scroll(1, { backend = "niri" })
        check(has_call(calls, "niri msg action focus-window --id '3'"),
              "ipc_taskbar/niri: unified clients-list scroll")

        local lo = assert(loadfile(root .. "modules/ipc_layout.lua", "t", env))()
        lo.init({ backend = "niri" })
        check(lo.text({ backend = "niri" }) == "scroll", "ipc_layout/niri: default label")
        lo.click(0x110, 0, 0, { backend = "niri" })
        check(has_call(calls, "niri msg action switch-preset-column-width"),
              "ipc_layout/niri: cycles column width")

        local kb = assert(loadfile(root .. "modules/ipc_keyboard.lua", "t", env))()
        kb.init({ backend = "niri" })
        local calls_before = #calls
        local niri_kb_watch = watches[#watches]
        niri_kb_watch.cb('{"KeyboardLayoutSwitched":{"idx":1}}')
        check(kb.text({ backend = "niri" }) == "RU" and #calls == calls_before,
              "ipc_keyboard/niri: updates KeyboardLayoutSwitched in-place with 0 forks")
    end

    -- 4. River (classic): bedload + tags fallback + last_location tracking + comma unescape
    do
        local env, calls = make_ipc_env(function(cmd)
            if cmd:find("river-bedload -print active", 1, true) then
                return "1\ttrue\ttrue\tfalse\tDP-1\n3\tfalse\ttrue\ttrue\tDP-1"
            end
            if cmd:find("lswt -c iat", 1, true) then
                return "id1,app.one,First\\, With Comma\nid2,app.two,Second\n" .. S .. "\n" .. S .. "\nSecond"
            end
            if cmd:find("river-bedload -print layout", 1, true) then return "rivertile" end
            return ""
        end)
        local ws = assert(loadfile(root .. "modules/ipc_workspaces.lua", "t", env))()
        ws.init({ backend = "river", monitor = "DP-1" })
        check(ws.text({ backend = "river", monitor = "DP-1" }) == "[1] 3!",
              "ipc_workspaces/river: text() with monitor filter + urgent")
        ws.click(0x110, 0, 0, { backend = "river", monitor = "DP-1" })
        check(has_call(calls, "riverctl set-focused-tags 4"), "ipc_workspaces/river: tag 3 bitmask = 4")

        local tb = assert(loadfile(root .. "modules/ipc_taskbar.lua", "t", env))()
        tb.init({ backend = "river" })
        check(tb.text({ backend = "river" }) == "Second (2)", "ipc_taskbar/river: highlights bedload title")
        local dd = tb.dropdown({ backend = "river" })
        dd.items[1].callback()
        check(has_call(calls, "wlrctl toplevel focus 'app_id:app.one' 'title:First, With Comma'"),
              "ipc_taskbar/river: unescapes comma for wlrctl focus")

        local lo = assert(loadfile(root .. "modules/ipc_layout.lua", "t", env))()
        lo.init({ backend = "river" })
        check(lo.text({ backend = "river" }) == "rivertile", "ipc_layout/river: displays generator name")
        lo.click(0x110, 0, 0, { backend = "river" })
        lo.text({ backend = "river" }) -- refresh re-reads "rivertile", must NOT erase river_location!
        local ldd = lo.dropdown({ backend = "river" })
        check(has_call(calls, "riverctl send-layout-cmd rivertile 'main-location left'")
              and ldd.items[1].label == "● left" and lo.text({ backend = "river" }) == "rivertile",
              "ipc_layout/river: preserves last_location separately from layout_name")
        lo.click(0x110, 0, 0, { backend = "river" })
        check(has_call(calls, "riverctl send-layout-cmd rivertile 'main-location right'"),
              "ipc_layout/river: cycles left -> right cleanly")

        local kb = assert(loadfile(root .. "modules/ipc_keyboard.lua", "t", env))()
        kb.init({ backend = "river", layouts = "us,ru" })
        check(kb.text({ backend = "river", layouts = "us,ru" }) == "--",
              "ipc_keyboard/river: reports unknown without query IPC")
        check(kb.click(0x110, 0, 0, { backend = "river", layouts = "us,ru" }) == false,
              "ipc_keyboard/river: left click is safe no-op")
        local kdd = kb.dropdown({ backend = "river", layouts = "us,ru" })
        kdd.items[2].callback()
        check(has_call(calls, "riverctl keyboard-layout 'ru'"),
              "ipc_keyboard/river: dropdown sets layout")
    end

    -- 4b. River fallback tags without river-bedload
    do
        local env, calls = make_ipc_env(function() return "" end)
        local ws = assert(loadfile(root .. "modules/ipc_workspaces.lua", "t", env))()
        ws.init({ backend = "river", tags = "1,2,4" })
        check(ws.text({ backend = "river", tags = "1,2,4" }) == "1 2 4",
              "ipc_workspaces/river: falls back to opts.tags without river-bedload")
        ws.click(0x110, 0, 0, { backend = "river", tags = "1,2,4" })
        check(has_call(calls, "riverctl set-focused-tags 1"),
              "ipc_workspaces/river: fallback tag click calls set-focused-tags")
    end

    -- 4c. Deferred exec_async coalescing
    do
        local q = {}
        local env = setmetatable({
            panel = {
                BTN_LEFT = 0x110,
                exec = function() return "" end,
                exec_async = function(cmd, cb) q[#q + 1] = { cmd = cmd, cb = cb }; return true end,
                watch = function(_cmd, cb) q.watch = cb; return true end,
            },
        }, { __index = _G })
        local ws = assert(loadfile(root .. "modules/ipc_workspaces.lua", "t", env))()
        ws.init({ backend = "sway" })
        q.watch('{"change":"focus"}')
        ws.text({ backend = "sway" })
        ws.text({ backend = "sway" })
        check(#q == 1, "ipc_workspaces: coalesces overlapping exec_async refreshes (count=%d)", #q)
        q[1].cb("1\t1\ttrue\tfalse\tDP-1\n" .. S .. "\n1\t0")
        check(ws.text({ backend = "sway" }) == "[1]" and #q == 2,
              "ipc_workspaces: trailing pending refresh runs after inflight finishes")
    end

    -- 5. ipc_tray (async D-Bus apostrophe GVariant + custom list_cmd)
    do
        local env, calls = make_ipc_env(function(cmd)
            if cmd:find("RegisteredStatusNotifierItems", 1, true) then
                return "([':1.42/StatusNotifierItem'],)"
            end
            if cmd:find("StatusNotifierItem Title", 1, true) then
                return "(<\"My's App\">,)"
            end
            if cmd:find("my-list", 1, true) then
                return "a\tAlpha\nb\tBeta"
            end
            return ""
        end)
        local tr = assert(loadfile(root .. "modules/ipc_tray.lua", "t", env))()
        tr.init({})
        check(tr.text({}) == "tray 1", "ipc_tray/dbus: counts SNI items")
        local dd = tr.dropdown({})
        check(dd.items[1].label == "My's App", "ipc_tray/dbus: parses double-quoted GVariant")
        dd.items[1].callback()
        check(has_call(calls, "org.kde.StatusNotifierItem.Activate 0 0"),
              "ipc_tray/dbus: calls Activate")

        tr.init({ list_cmd = "my-list", activate_cmd = "my-act" })
        check(tr.text({ list_cmd = "my-list", activate_cmd = "my-act" }) == "tray 2",
              "ipc_tray/custom: list_cmd counts items")
        local cdd = tr.dropdown({ list_cmd = "my-list", activate_cmd = "my-act" })
        cdd.items[2].callback()
        check(has_call(calls, "my-act 'b'"), "ipc_tray/custom: activate_cmd called")
    end
end

-- --------------------------------------------------------------------

for _, modname in ipairs({ "ipc_workspaces", "ipc_taskbar", "ipc_keyboard", "ipc_layout", "ipc_tray" }) do
    local im = loaded[modname]
    if im then
        check(im.tick_ms() == 30000,
              "%s: relaxed fallback tick_ms() == 30000 (got: %s)",
              modname, tostring(im.tick_ms()))
    end
end

print(string.format("RESULT: %d passed, %d failed", passed, failed))
os.exit(failed == 0 and 0 or 1)
