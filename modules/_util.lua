-- _util.lua — shared helpers for bundled mbar Lua modules.
-- Loaded via require("_util") in the global Lua environment; helpers that
-- talk to the host take the caller's per-widget `panel` table explicitly.

local U = {}

-- Prefix a shell command with LC_ALL=C so CLI parsers never break on
-- non-English locales.
function U.lc_c(cmd)
    return "LC_ALL=C " .. tostring(cmd)
end

-- POSIX single-quote shell escaping: embedded ' becomes '\''.
function U.shq(s)
    return "'" .. tostring(s):gsub("'", "'\\''") .. "'"
end

-- Trim leading and trailing whitespace.
function U.trim(s)
    if s == nil then return "" end
    return (tostring(s):match("^%s*(.-)%s*$"))
end

-- Coerce a TOML/string or Lua boolean option value.
-- nil -> default; boolean -> v; number -> v ~= 0; string -> false for
-- "", "false", "0", "no", "off" (case-insensitive), true otherwise.
function U.opt_bool(v, default)
    if v == nil then return default end
    if type(v) == "boolean" then return v end
    if type(v) == "number" then return v ~= 0 end
    local s = tostring(v):match("^%s*(.-)%s*$"):lower()
    if s == "" or s == "false" or s == "0" or s == "no" or s == "off" then
        return false
    end
    return true
end

-- Coerce a numeric option value, falling back to `default`.
function U.opt_num(v, default)
    local n = tonumber(v)
    return n ~= nil and n or default
end

-- UTF-8 codepoint-safe truncation: never splits a multibyte sequence.
-- `max_chars` may be a number or numeric string. When `ellipsis` is not
-- explicitly false (default true), appends "…" when truncated.
function U.truncate_utf8(s, max_chars, ellipsis)
    if s == nil then return nil end
    local max = tonumber(max_chars)
    if not max or max <= 0 or #s <= max then return s end
    local use_ell = (ellipsis ~= false)
    local limit = use_ell and (max - 1) or max
    if limit <= 0 then
        return use_ell and "…" or ""
    end
    local cut = limit + 1
    while cut > 1 do
        local b = s:byte(cut)
        if b == nil or b < 0x80 or b >= 0xC0 then break end
        cut = cut - 1
    end
    local head = s:sub(1, cut - 1)
    return use_ell and (head .. "…") or head
end

-- Run a shell command synchronously via the widget's `panel.exec` (falling
-- back to io.popen in a standalone Lua interpreter). Returns trimmed stdout
-- or nil on failure.
function U.exec(p, cmd)
    if p and p.exec then
        return p.exec(cmd)
    end
    local f = io.popen(cmd, "r")
    if not f then return nil end
    local out = f:read("*a")
    f:close()
    if out == nil then return nil end
    return (out:gsub("[\r\n]+$", ""))
end

-- Run a shell command asynchronously via the widget's `panel.exec_async`.
-- Falls back to synchronous U.exec when exec_async is unavailable or returns
-- nil. Returns true if dispatched asynchronously, false if synchronous.
function U.exec_async(p, cmd, cb)
    if p and p.exec_async then
        local ok = p.exec_async(cmd, cb)
        if ok then return true end
    end
    local out = U.exec(p, cmd)
    if cb then cb(out) end
    return false
end

-- Launch a shell command detached from the bar process. When `wrap_sh` is
-- true, wraps `cmd` in `sh -c <shq(cmd)>` so shell syntax is preserved.
function U.exec_detached(p, cmd, wrap_sh)
    local body = wrap_sh and ("sh -c " .. U.shq(cmd)) or tostring(cmd)
    local full = "setsid " .. body .. " >/dev/null 2>&1 < /dev/null &"
    if p and p.exec then
        return p.exec(full)
    end
    os.execute(full)
    return ""
end

-- Create a coalesced async-refresh state tracker shared by event-driven Lua
-- widgets (_pactl, mpris, network, ipc_*).
-- opts:
--   stale_ms  (number|nil)   -- staleness threshold in ms (nil = no time expiry)
--   get_panel (function|nil) -- returns the widget's `panel` table for panel.now()
--   on_rerun  (function|nil) -- invoked by finish() when pending is set
function U.make_async_state(opts)
    opts = opts or {}
    local stale_ms = opts.stale_ms
    local get_panel = opts.get_panel
    local on_rerun = opts.on_rerun
    local st = {
        initialized     = false,
        inflight        = false,
        pending         = false,
        dirty           = true,
        last_refresh_ms = nil,
    }

    function st.now_ms()
        local p = get_panel and get_panel() or nil
        return (p and p.now) and p.now() or 0
    end

    function st.is_stale()
        if not stale_ms then return false end
        if not st.last_refresh_ms then return true end
        local elapsed = st.now_ms() - st.last_refresh_ms
        return elapsed < 0 or elapsed >= stale_ms
    end

    function st.needs_refresh()
        if st.inflight then return false end
        return (not st.initialized) or st.dirty or st.is_stale()
    end

    function st.mark_dirty()
        st.dirty = true
    end

    -- Attempt to enter an inflight refresh. Returns true if the caller should
    -- launch the async command; returns false (recording pending=true) if one
    -- is already running.
    function st.try_begin()
        if st.inflight then
            st.pending = true
            return false
        end
        st.dirty = false
        st.inflight = true
        return true
    end

    -- Complete an inflight refresh. Records initialized/timestamp, clears
    -- inflight, and either invokes `rerun` (or `opts.on_rerun`) immediately or
    -- sets `dirty = true` when a trailing refresh was queued while inflight.
    function st.finish(rerun)
        st.initialized = true
        st.dirty = false
        st.last_refresh_ms = st.now_ms()
        st.inflight = false
        if st.pending then
            st.pending = false
            local fn = rerun or on_rerun
            if fn then
                fn()
            else
                st.dirty = true
            end
        end
    end

    return st
end

return U
