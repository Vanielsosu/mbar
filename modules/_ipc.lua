-- _ipc.lua — shared compositor-detection and command helpers for bundled
-- custom-IPC widgets (ipc_workspaces, ipc_taskbar, ipc_layout, ipc_keyboard).
-- Loaded via require("_ipc") in the global Lua environment; callers must pass
-- their widget-bound `panel` table explicitly.

local U = require("_util")

local I = {}

I.VALID_BACKENDS = {
    hyprland = true,
    ["hyprland-lua"] = true,
    sway = true,
    niri = true,
    river = true,
}

-- Shell separator and matching Lua marker for compound multi-query commands.
I.SPLIT_SHELL = "printf '\\n\\036MBAR_SPLIT\\036\\n'"
I.SPLIT_MARK = "\30MBAR_SPLIT\30"

function I.split_output(out)
    if not out or out == "" then return "", "" end
    local a, b = out:match("^(.-)\30MBAR_SPLIT\30(.*)$")
    if not a then return out, "" end
    a = a:gsub("[\r\n]+$", "")
    b = b:gsub("^[\r\n]+", "")
    return a, b
end

-- Quote a value as a Lua string literal for `hyprctl dispatch` / `hyprctl eval`.
function I.lua_quote(s)
    return string.format("%q", tostring(s))
end

-- Check whether a shell command exists on PATH.
local function has_cmd(p, name)
    local out = U.exec(p, "command -v " .. U.shq(name) .. " >/dev/null 2>&1 && echo 1")
    return out == "1"
end

-- Detect whether the running Hyprland instance uses the 0.56+ Lua config manager.
-- Legacy (.conf) Hyprland replies "eval is only supported with the lua config manager".
local function probe_hyprland_lua(p)
    local out = U.exec(p, "hyprctl eval '1' 2>/dev/null")
    if out and out:match("^%s*ok%s*$") then
        return "hyprland-lua"
    end
    return "hyprland"
end

-- Return the normalized backend name for `opts.backend`:
--   "hyprland" | "hyprland-lua" | "sway" | "niri" | "river" | nil.
-- When `opts.backend` is omitted, empty, or "auto", auto-detect from the
-- compositor environment (caching the result in `state`).
function I.resolve_backend(p, opts, state)
    local req = opts and opts.backend and U.trim(opts.backend):lower() or ""
    if req ~= "" and req ~= "auto" then
        if I.VALID_BACKENDS[req] then return req end
        return nil
    end
    if state and state.detected ~= nil then
        return state.detected ~= false and state.detected or nil
    end
    local detected = nil
    local his = os.getenv("HYPRLAND_INSTANCE_SIGNATURE")
    if his and his ~= "" then
        detected = probe_hyprland_lua(p)
    else
        local ss = os.getenv("SWAYSOCK")
        if ss and ss ~= "" then
            detected = "sway"
        else
            local ns = os.getenv("NIRI_SOCKET")
            if ns and ns ~= "" then
                detected = "niri"
            else
                local wd = os.getenv("WAYLAND_DISPLAY")
                if wd and wd ~= "" and has_cmd(p, "riverctl") then
                    detected = "river"
                end
            end
        end
    end
    if state then
        state.detected = detected or false
    end
    return detected
end

function I.is_hypr(backend)
    return backend == "hyprland" or backend == "hyprland-lua"
end

-- Exact watch commands (identical strings across widgets are deduplicated by mbar).
I.HYPR_WATCH_CMD =
    'socat -u "UNIX-CONNECT:$XDG_RUNTIME_DIR/hypr/$HYPRLAND_INSTANCE_SIGNATURE/.socket2.sock" - 2>/dev/null'
I.SWAY_WATCH_CMD =
    "swaymsg -t subscribe -m '[\"workspace\",\"window\",\"input\"]' 2>/dev/null"
I.NIRI_WATCH_CMD = "niri msg -j event-stream 2>/dev/null"
I.RIVER_WATCH_CMD = "river-bedload -watch focused -minified 2>/dev/null"
I.RIVER_TITLE_WATCH_CMD = "stdbuf -oL lswt -w 2>/dev/null"

-- Return the panel.watch() command string for a backend + widget kind.
-- mbar's watch buffer is a heap-grown ByteBuf capped at 64 KiB (LUA_WATCH_MAX),
-- so Sway, Niri, and River JSON lines arrive intact up to 64 KiB.
function I.watch_cmd(backend, kind)
    if I.is_hypr(backend) then return I.HYPR_WATCH_CMD end
    if backend == "sway" then return I.SWAY_WATCH_CMD end
    if backend == "niri" then return I.NIRI_WATCH_CMD end
    if backend == "river" then
        if kind == "taskbar" then return I.RIVER_TITLE_WATCH_CMD end
        return I.RIVER_WATCH_CMD
    end
    return nil
end

-- Split a CSV line from `lswt -c iat` ("<identifier>,<app_id>,<title>").
-- `lswt`'s write_custom() escapes ',' as '\,' and prints '<NULL>' for NULL.
function I.parse_lswt_csv_line(line)
    if not line or line == "" then return nil end
    local fields = {}
    local cur = {}
    local i, len = 1, #line
    while i <= len do
        local ch = line:sub(i, i)
        if ch == "\\" and i < len and line:sub(i + 1, i + 1) == "," then
            cur[#cur + 1] = ","
            i = i + 2
        elseif ch == "," and #fields < 2 then
            fields[#fields + 1] = table.concat(cur)
            cur = {}
            i = i + 1
        else
            cur[#cur + 1] = ch
            i = i + 1
        end
    end
    fields[#fields + 1] = table.concat(cur)
    if #fields < 3 then return nil end
    local id, app_id, title = fields[1], fields[2], fields[3]
    if id == "<NULL>" then id = "" end
    if app_id == "<NULL>" then app_id = "" end
    if title == "<NULL>" then title = "" end
    if id == "" then return nil end
    return id, app_id, title
end

-- Parse a line from `wlrctl toplevel list` ("<app_id>: <title>").
function I.parse_wlrctl_line(line)
    if not line or line == "" then return nil end
    local app_id, title = line:match("^([^:]+):%s*(.*)$")
    if not app_id then return nil end
    return app_id, title
end

-- Parse comma-separated values from an option string with a fallback list.
function I.parse_csv_list(raw, fallback)
    local list = {}
    if raw and raw ~= "" then
        for item in tostring(raw):gmatch("[^,]+") do
            local t = U.trim(item)
            if t ~= "" then list[#list + 1] = t end
        end
    end
    if #list > 0 then return list end
    return fallback
end

-- Compute the 32-bit river tag bitmask for 1-based tag id (Lua 5.1-5.5 safe).
function I.river_tag_mask(id)
    local n = math.floor(tonumber(id) or 0)
    if n < 1 or n > 32 then return nil end
    return math.floor(2 ^ (n - 1))
end

-- Normalize Sway tree layout names to the names accepted by `swaymsg layout`.
function I.normalize_sway_layout(name)
    if name == "stacked" then return "stacking" end
    return name
end

-- Lowest unused positive integer workspace number (for Sway "+ Next empty").
function I.next_free_num(workspaces)
    local used = {}
    for _, ws in ipairs(workspaces) do
        local n = tonumber(ws.id)
        if n and n >= 1 then used[math.floor(n)] = true end
    end
    local n = 1
    while used[n] do n = n + 1 end
    return n
end

-- Create shared backend-resolution, coalesced async refresh, and event-watch
-- scaffolding for custom-IPC widgets (ipc_workspaces, ipc_taskbar, ipc_layout,
-- ipc_keyboard).
-- cfg:
--   kind          : "workspaces" | "taskbar" | "layout" | "keyboard"
--   refresh_cmd   : function(backend, opts) -> cmd|nil
--   on_output     : function(backend, out, opts)
--   on_no_cmd     : function(backend, opts) (optional)
--   on_watch_line : function(backend, line, opts, poller) (optional; defaults to mark_dirty)
--   watch_skip    : function(backend) -> bool (optional)
function I.make_poller(get_panel, cfg)
    local bstate = {}
    local watching_cmd = nil
    local async = U.make_async_state({ get_panel = get_panel })
    local poller = {
        async  = async,
        bstate = bstate,
    }

    function poller.backend(opts)
        return I.resolve_backend(get_panel(), opts, bstate)
    end

    function poller.mark_dirty()
        async.mark_dirty()
    end

    function poller.is_dirty()
        return async.dirty
    end

    function poller.is_loaded()
        return async.initialized
    end

    function poller.refresh(opts)
        local backend = poller.backend(opts)
        local cmd = cfg.refresh_cmd and cfg.refresh_cmd(backend, opts) or nil
        if not cmd then
            async.dirty = false
            if cfg.on_no_cmd then cfg.on_no_cmd(backend, opts) end
            return backend
        end
        if not async.try_begin() then
            return backend
        end
        U.exec_async(get_panel(), cmd, function(out)
            if cfg.on_output then cfg.on_output(backend, out, opts) end
            async.finish()
        end)
        return backend
    end

    function poller.ensure_watch(backend, opts)
        local p = get_panel()
        if not (p and p.watch) then return end
        if cfg.watch_skip and cfg.watch_skip(backend) then return end
        local wcmd = I.watch_cmd(backend, cfg.kind)
        if not wcmd or wcmd == watching_cmd then return end
        watching_cmd = wcmd
        p.watch(wcmd, function(line)
            if cfg.on_watch_line then
                cfg.on_watch_line(backend, line, opts, poller)
            else
                async.mark_dirty()
            end
        end)
    end

    function poller.init(opts)
        local backend = poller.refresh(opts)
        poller.ensure_watch(backend, opts)
        return backend
    end

    function poller.refresh_if_dirty(opts)
        if async.dirty then
            return poller.refresh(opts)
        end
        return poller.backend(opts)
    end

    return poller
end

return I
