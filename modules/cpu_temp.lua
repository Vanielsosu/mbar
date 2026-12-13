-- cpu_temp.lua — CPU package temperature from hwmon sysfs.
-- Reads /sys/class/hwmon/hwmon*/temp*_input, falls back to "n/a".
-- opts.label (default "T") prefixes the value; opts.path overrides the file.

local M = {}

local function read_file(path)
    local f = io.open(path, "r")
    if not f then return nil end
    local s = f:read("*l")
    f:close()
    return s and s:match("^%s*(.-)%s*$")
end

local function hwmon_inputs()
    local out = {}
    local p = io.popen("ls -d /sys/class/hwmon/hwmon*/temp*_input 2>/dev/null")
    if not p then return out end
    for line in p:lines() do
        local v = read_file(line)
        if v and tonumber(v) then
            out[#out + 1] = {path = line, value = tonumber(v)}
        end
    end
    p:close()
    return out
end

function M.text(opts)
    opts = opts or {}
    local label = opts.label or "T"
    if opts.path then
        local v = read_file(opts.path)
        local n = v and tonumber(v)
        if n then return string.format("%s %.0f", label, n / 1000) end
        return label .. " n/a"
    end
    local temps = hwmon_inputs()
    if #temps == 0 then return label .. " n/a" end
    local hot = temps[1]
    for _, t in ipairs(temps) do
        if t.value > hot.value then hot = t end
    end
    return string.format("%s %.0f", label, hot.value / 1000)
end

function M.tick_ms()
    return 2000
end

function M.dropdown(opts)
    local lines = {}
    for _, t in ipairs(hwmon_inputs()) do
        if #lines < 8 then
            lines[#lines + 1] = string.format("%s: %.1f C", t.path, t.value / 1000)
        end
    end
    if #lines == 0 then lines[1] = "no hwmon temps found" end
    return {width = 340, height = 24 + 18 * #lines, lines = lines}
end

return M